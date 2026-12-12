#include "plugin/startup_vfs.h"

#include "common/iat_hook.h"
#include "common/logger.h"
#include "common/win32_utils.h"

#include <algorithm>
#include <cwctype>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

namespace vic3::vfs {

namespace {

using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

struct AttributeEntry {
    BOOL result = FALSE;
    DWORD last_error = ERROR_SUCCESS;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    uint64_t expires_at = 0;
};

GetFileAttributesExWFn g_original_get_attributes = nullptr;
CreateFileWFn g_original_create_file = nullptr;
hook::IatHookManager g_hooks;
std::shared_mutex g_cache_lock;
std::unordered_map<std::wstring, AttributeEntry> g_attribute_cache;
std::vector<std::wstring> g_roots;
std::uint64_t g_active_until = 0;
std::uint64_t g_cache_ttl_ms = 5000;
size_t g_max_entries = 100000;
bool g_file_attribute_cache = true;
bool g_sequential_read_hint = true;

bool IsActive() {
    return GetTickCount64() < g_active_until;
}

bool IsAllowedPath(LPCWSTR path) {
    if (path == nullptr || path[0] == L'\0') {
        return false;
    }
    for (const auto& root : g_roots) {
        if (win32::IsPathWithinRoot(path, root)) {
            return true;
        }
    }
    return false;
}

void RemoveExpiredEntries(uint64_t now) {
    for (auto iterator = g_attribute_cache.begin(); iterator != g_attribute_cache.end();) {
        if (iterator->second.expires_at <= now) {
            iterator = g_attribute_cache.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

bool ShouldCacheError(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
           error == ERROR_INVALID_NAME;
}

BOOL WINAPI HookGetFileAttributesExW(LPCWSTR file_name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    if (!g_file_attribute_cache || !IsActive() || level != GetFileExInfoStandard ||
        !IsAllowedPath(file_name)) {
        return g_original_get_attributes(file_name, level, info);
    }

    const std::uint64_t now = GetTickCount64();
    const std::wstring key(file_name);
    {
        std::shared_lock lock(g_cache_lock);
        const auto iterator = g_attribute_cache.find(key);
        if (iterator != g_attribute_cache.end()) {
            if (iterator->second.expires_at > now) {
                auto* destination = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
                if (iterator->second.result) {
                    *destination = iterator->second.data;
                }
                SetLastError(iterator->second.last_error);
                return iterator->second.result;
            }
        }
    }

    AttributeEntry entry{};
    entry.result = g_original_get_attributes(file_name, level, info);
    entry.last_error = entry.result ? ERROR_SUCCESS : GetLastError();
    if (entry.result) {
        entry.data = *static_cast<const WIN32_FILE_ATTRIBUTE_DATA*>(info);
    } else if (!ShouldCacheError(entry.last_error)) {
        return entry.result;
    }
    entry.expires_at = now + g_cache_ttl_ms;

    std::unique_lock lock(g_cache_lock);
    if (g_attribute_cache.size() >= g_max_entries) {
        RemoveExpiredEntries(now);
        if (g_attribute_cache.size() >= g_max_entries) {
            g_attribute_cache.clear();
        }
    }
    g_attribute_cache.emplace(key, entry);

    SetLastError(entry.last_error);
    return entry.result;
}

HANDLE WINAPI HookCreateFileW(LPCWSTR file_name, DWORD desired_access, DWORD share_mode,
                              LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
                              DWORD flags_and_attributes, HANDLE template_file) {
    DWORD effective_flags = flags_and_attributes;
    if (g_sequential_read_hint && IsActive() &&
        (desired_access & GENERIC_WRITE) == 0 &&
        (flags_and_attributes & (FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_DELETE_ON_CLOSE |
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_SEQUENTIAL_SCAN)) == 0 &&
        IsAllowedPath(file_name)) {
        effective_flags |= FILE_FLAG_SEQUENTIAL_SCAN;
    }
    return g_original_create_file(file_name, desired_access, share_mode, security_attributes,
                                  creation_disposition, effective_flags, template_file);
}

}  // namespace

Status Initialize(const Config& config) {
    Status status{};
    status.active_window_ms = config.active_window_ms;
    status.roots = config.roots.size();
    if (config.roots.empty()) {
        return status;
    }

    g_roots = config.roots;
    g_cache_ttl_ms = config.cache_ttl_ms;
    g_max_entries = config.max_cache_entries;
    g_file_attribute_cache = config.file_attribute_cache;
    g_sequential_read_hint = config.sequential_read_hint;
    g_active_until = GetTickCount64() + config.active_window_ms;

    HMODULE host = GetModuleHandleW(nullptr);
    if (config.file_attribute_cache) {
        status.file_attribute_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "GetFileAttributesExW",
                            reinterpret_cast<void*>(&HookGetFileAttributesExW),
                            reinterpret_cast<void**>(&g_original_get_attributes));
    }
    if (config.sequential_read_hint) {
        status.create_file_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "CreateFileW",
                            reinterpret_cast<void*>(&HookCreateFileW),
                            reinterpret_cast<void**>(&g_original_create_file));
    }
    return status;
}

void Shutdown() {
    g_hooks.Uninstall();
    {
        std::unique_lock lock(g_cache_lock);
        g_attribute_cache.clear();
    }
    g_roots.clear();
    g_active_until = 0;
    g_original_get_attributes = nullptr;
    g_original_create_file = nullptr;
}

}  // namespace vic3::vfs
