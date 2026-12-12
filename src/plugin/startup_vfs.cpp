#include "plugin/startup_vfs.h"

#include "common/iat_hook.h"
#include "common/logger.h"
#include "common/win32_utils.h"
#include "plugin/telemetry.h"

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
using FindFirstFileWFn = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileExWFn = HANDLE(WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID,
                                           FINDEX_SEARCH_OPS, LPVOID, DWORD);

struct AttributeEntry {
    BOOL result = FALSE;
    DWORD last_error = ERROR_SUCCESS;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    uint64_t expires_at = 0;
};

struct DirectoryMissEntry {
    DWORD last_error = ERROR_SUCCESS;
    uint64_t expires_at = 0;
};

GetFileAttributesExWFn g_original_get_attributes = nullptr;
CreateFileWFn g_original_create_file = nullptr;
FindFirstFileWFn g_original_find_first_file = nullptr;
FindFirstFileExWFn g_original_find_first_file_ex = nullptr;
hook::IatHookManager g_hooks;
std::shared_mutex g_cache_lock;
std::unordered_map<std::wstring, AttributeEntry> g_attribute_cache;
std::unordered_map<std::wstring, DirectoryMissEntry> g_directory_miss_entries;
std::vector<std::wstring> g_roots;
std::uint64_t g_active_until = 0;
std::uint64_t g_cache_ttl_ms = 5000;
size_t g_max_entries = 100000;
bool g_file_attribute_cache = true;
bool g_sequential_read_hint = true;
bool g_directory_miss_cache = true;
bool g_large_fetch_hint = true;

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

template <typename EntryMap>
void RemoveExpiredEntries(EntryMap& entries, uint64_t now) {
    for (auto iterator = entries.begin(); iterator != entries.end();) {
        if (iterator->second.expires_at <= now) {
            iterator = entries.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

bool ShouldCacheError(DWORD error) {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
           error == ERROR_INVALID_NAME;
}

std::wstring MakeDirectoryKey(wchar_t kind, LPCWSTR path, int info_level, int search_ops) {
    std::wstring key;
    key.reserve(std::wstring(path).size() + 32);
    key.push_back(kind);
    key.push_back(L'|');
    key.append(std::to_wstring(info_level));
    key.push_back(L'|');
    key.append(std::to_wstring(search_ops));
    key.push_back(L'|');
    key.append(path);
    return key;
}

bool LookupDirectoryMiss(const std::wstring& key, uint64_t now, DWORD& last_error) {
    std::shared_lock lock(g_cache_lock);
    const auto iterator = g_directory_miss_entries.find(key);
    if (iterator == g_directory_miss_entries.end() || iterator->second.expires_at <= now) {
        return false;
    }
    last_error = iterator->second.last_error;
    telemetry::RecordDirectoryMissHit();
    return true;
}

void StoreDirectoryMiss(const std::wstring& key, DWORD last_error, uint64_t now) {
    if (g_directory_miss_entries.size() >= g_max_entries) {
        RemoveExpiredEntries(g_directory_miss_entries, now);
        if (g_directory_miss_entries.size() >= g_max_entries) {
            g_directory_miss_entries.clear();
        }
    }
    g_directory_miss_entries[key] = DirectoryMissEntry{last_error, now + g_cache_ttl_ms};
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
                telemetry::RecordAttributeHit();
                return iterator->second.result;
            }
        }
    }

    telemetry::RecordAttributeMiss();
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
        RemoveExpiredEntries(g_attribute_cache, now);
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
        telemetry::RecordSequentialReadHint();
    }
    return g_original_create_file(file_name, desired_access, share_mode, security_attributes,
                                  creation_disposition, effective_flags, template_file);
}

HANDLE WINAPI HookFindFirstFileW(LPCWSTR file_name, LPWIN32_FIND_DATAW find_data) {
    if (!g_directory_miss_cache || !IsActive() || !IsAllowedPath(file_name)) {
        return g_original_find_first_file(file_name, find_data);
    }

    const uint64_t now = GetTickCount64();
    const std::wstring key = MakeDirectoryKey(L'W', file_name, -1, -1);
    DWORD cached_error = ERROR_SUCCESS;
    if (LookupDirectoryMiss(key, now, cached_error)) {
        SetLastError(cached_error);
        return INVALID_HANDLE_VALUE;
    }

    HANDLE result = g_original_find_first_file(file_name, find_data);
    if (result != INVALID_HANDLE_VALUE) {
        return result;
    }
    const DWORD last_error = GetLastError();
    telemetry::RecordDirectoryMissMiss();
    if (ShouldCacheError(last_error)) {
        std::unique_lock lock(g_cache_lock);
        StoreDirectoryMiss(key, last_error, now);
    }
    SetLastError(last_error);
    return INVALID_HANDLE_VALUE;
}

HANDLE WINAPI HookFindFirstFileExW(LPCWSTR file_name, FINDEX_INFO_LEVELS info_level,
                                   LPVOID find_data, FINDEX_SEARCH_OPS search_ops,
                                   LPVOID search_filter, DWORD additional_flags) {
    const bool active = IsActive() && IsAllowedPath(file_name);
    DWORD cached_error = ERROR_SUCCESS;
    std::wstring cache_key;
    if (g_directory_miss_cache && active) {
        const uint64_t now = GetTickCount64();
        cache_key = MakeDirectoryKey(L'X', file_name, static_cast<int>(info_level),
                                    static_cast<int>(search_ops));
        if (LookupDirectoryMiss(cache_key, now, cached_error)) {
            SetLastError(cached_error);
            return INVALID_HANDLE_VALUE;
        }
    }

    DWORD effective_flags = additional_flags;
    if (g_large_fetch_hint && active && info_level == FindExInfoBasic &&
        (additional_flags & FIND_FIRST_EX_LARGE_FETCH) == 0) {
        effective_flags |= FIND_FIRST_EX_LARGE_FETCH;
        telemetry::RecordLargeFetchHint();
    }

    HANDLE result = g_original_find_first_file_ex(
        file_name, info_level, find_data, search_ops, search_filter, effective_flags);
    if (result != INVALID_HANDLE_VALUE || !g_directory_miss_cache || !active) {
        return result;
    }
    const uint64_t now = GetTickCount64();
    const DWORD last_error = GetLastError();
    telemetry::RecordDirectoryMissMiss();
    if (ShouldCacheError(last_error)) {
        std::unique_lock lock(g_cache_lock);
        StoreDirectoryMiss(cache_key, last_error, now);
    }
    SetLastError(last_error);
    return INVALID_HANDLE_VALUE;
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
    g_directory_miss_cache = config.directory_miss_cache;
    g_large_fetch_hint = config.large_fetch_hint;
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
    if (config.directory_miss_cache) {
        status.find_first_file_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindFirstFileW",
                            reinterpret_cast<void*>(&HookFindFirstFileW),
                            reinterpret_cast<void**>(&g_original_find_first_file));
    }
    if (config.directory_miss_cache || config.large_fetch_hint) {
        status.find_first_file_ex_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindFirstFileExW",
                            reinterpret_cast<void*>(&HookFindFirstFileExW),
                            reinterpret_cast<void**>(&g_original_find_first_file_ex));
    }
    return status;
}

void Shutdown() {
    g_hooks.Uninstall();
    {
        std::unique_lock lock(g_cache_lock);
        g_attribute_cache.clear();
        g_directory_miss_entries.clear();
    }
    g_roots.clear();
    g_active_until = 0;
    g_original_get_attributes = nullptr;
    g_original_create_file = nullptr;
    g_original_find_first_file = nullptr;
    g_original_find_first_file_ex = nullptr;
}

}  // namespace vic3::vfs
