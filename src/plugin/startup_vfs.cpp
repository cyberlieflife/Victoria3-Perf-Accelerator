#include "plugin/startup_vfs.h"

#include "common/iat_hook.h"
#include "common/logger.h"
#include "common/win32_utils.h"
#include "plugin/telemetry.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace vic3::vfs {

namespace {

using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FindFirstFileWFn = HANDLE(WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using FindFirstFileExWFn = HANDLE(WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID,
                                           FINDEX_SEARCH_OPS, LPVOID, DWORD);
using FindNextFileWFn = BOOL(WINAPI*)(HANDLE, LPWIN32_FIND_DATAW);
using FindCloseFn = BOOL(WINAPI*)(HANDLE);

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

struct DirectoryListing {
    std::vector<WIN32_FIND_DATAW> entries;
};

struct DirectoryCacheEntry {
    std::shared_ptr<const DirectoryListing> listing;
    uint64_t expires_at = 0;
};

struct DirectoryHandle {
    enum class Mode {
        PassThrough,
        Replay,
    };

    Mode mode = Mode::PassThrough;
    HANDLE original = INVALID_HANDLE_VALUE;
    std::shared_ptr<const DirectoryListing> listing;
    size_t next_index = 0;
    std::wstring cache_key;
    std::vector<WIN32_FIND_DATAW> captured;
    bool cacheable = true;
    bool complete = false;
};

GetFileAttributesExWFn g_original_get_attributes = nullptr;
CreateFileWFn g_original_create_file = nullptr;
FindFirstFileWFn g_original_find_first_file = nullptr;
FindFirstFileExWFn g_original_find_first_file_ex = nullptr;
FindNextFileWFn g_original_find_next_file = nullptr;
FindCloseFn g_original_find_close = nullptr;
hook::IatHookManager g_hooks;

// Separate caches so a directory scan does not serialize metadata lookups.
std::shared_mutex g_attribute_lock;
std::shared_mutex g_directory_lock;
std::shared_mutex g_handle_lock;
std::unordered_map<std::wstring, AttributeEntry> g_attribute_cache;
std::unordered_map<std::wstring, DirectoryMissEntry> g_directory_miss_entries;
std::unordered_map<std::wstring, DirectoryCacheEntry> g_directory_listings;
std::unordered_map<HANDLE, std::shared_ptr<DirectoryHandle>> g_directory_handles;
// Outstanding enumerations can outlive the startup window.
std::atomic<bool> g_has_directory_handles{false};
std::vector<std::wstring> g_roots;
size_t g_cached_directory_entry_count = 0;
uint64_t g_active_until = 0;
uint64_t g_cache_ttl_ms = 5000;
size_t g_max_entries = 100000;
size_t g_max_directory_entries_per_listing = 8192;
size_t g_max_cached_directory_entries = 32768;
bool g_file_attribute_cache = true;
bool g_sequential_read_hint = true;
bool g_directory_miss_cache = true;
bool g_directory_listing_w_enabled = false;
bool g_directory_listing_ex_enabled = false;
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
    std::wstring value(path);
    std::wstring key;
    key.reserve(value.size() + 32);
    key.push_back(kind);
    key.push_back(L'|');
    key.append(std::to_wstring(info_level));
    key.push_back(L'|');
    key.append(std::to_wstring(search_ops));
    key.push_back(L'|');
    key.append(value);
    return key;
}

bool LookupDirectoryMiss(const std::wstring& key, uint64_t now, DWORD& last_error) {
    std::shared_lock lock(g_directory_lock);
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

bool LookupDirectoryListing(const std::wstring& key, uint64_t now,
                            std::shared_ptr<const DirectoryListing>& listing) {
    std::shared_lock lock(g_directory_lock);
    const auto iterator = g_directory_listings.find(key);
    if (iterator == g_directory_listings.end() || iterator->second.expires_at <= now) {
        return false;
    }
    listing = iterator->second.listing;
    telemetry::RecordDirectoryListingHit();
    return true;
}

void RemoveExpiredDirectoryListings(uint64_t now) {
    for (auto iterator = g_directory_listings.begin(); iterator != g_directory_listings.end();) {
        if (iterator->second.expires_at <= now) {
            g_cached_directory_entry_count -= iterator->second.listing->entries.size();
            iterator = g_directory_listings.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

void StoreDirectoryListing(const std::wstring& key,
                           std::shared_ptr<const DirectoryListing> listing,
                           uint64_t now) {
    if (listing == nullptr || listing->entries.empty() ||
        listing->entries.size() > g_max_directory_entries_per_listing) {
        telemetry::RecordDirectoryListingFallback();
        return;
    }

    std::unique_lock lock(g_directory_lock);
    RemoveExpiredDirectoryListings(now);
    const auto existing = g_directory_listings.find(key);
    if (existing != g_directory_listings.end()) {
        g_cached_directory_entry_count -= existing->second.listing->entries.size();
        g_directory_listings.erase(existing);
    }
    if (g_cached_directory_entry_count + listing->entries.size() >
        g_max_cached_directory_entries) {
        g_directory_listings.clear();
        g_cached_directory_entry_count = 0;
    }
    if (listing->entries.size() > g_max_cached_directory_entries) {
        telemetry::RecordDirectoryListingFallback();
        return;
    }
    g_cached_directory_entry_count += listing->entries.size();
    g_directory_listings[key] = DirectoryCacheEntry{std::move(listing), now + g_cache_ttl_ms};
    telemetry::RecordDirectoryListingStore();
}

uintptr_t ToHandleValue(const std::shared_ptr<DirectoryHandle>& handle) {
    return reinterpret_cast<uintptr_t>(handle.get());
}

std::shared_ptr<DirectoryHandle> AcquireDirectoryHandle(HANDLE handle) {
    if (!g_has_directory_handles.load(std::memory_order_acquire)) return nullptr;
    std::shared_lock lock(g_handle_lock);
    const auto iterator = g_directory_handles.find(handle);
    return iterator == g_directory_handles.end() ? nullptr : iterator->second;
}

void RegisterDirectoryHandle(std::shared_ptr<DirectoryHandle> handle) {
    std::unique_lock lock(g_handle_lock);
    g_directory_handles.emplace(
        reinterpret_cast<HANDLE>(ToHandleValue(handle)), std::move(handle));
    if (g_directory_handles.size() == 1) {
        g_has_directory_handles.store(true, std::memory_order_release);
    }
}

std::shared_ptr<DirectoryHandle> RemoveDirectoryHandle(HANDLE handle) {
    if (!g_has_directory_handles.load(std::memory_order_acquire)) return nullptr;
    std::unique_lock lock(g_handle_lock);
    const auto iterator = g_directory_handles.find(handle);
    if (iterator == g_directory_handles.end()) {
        return nullptr;
    }
    auto result = std::move(iterator->second);
    g_directory_handles.erase(iterator);
    if (g_directory_handles.empty()) {
        g_has_directory_handles.store(false, std::memory_order_release);
    }
    return result;
}

HANDLE CreateReplayHandle(const std::wstring& key,
                          std::shared_ptr<const DirectoryListing> listing,
                          LPWIN32_FIND_DATAW find_data) {
    if (find_data == nullptr || listing == nullptr || listing->entries.empty()) {
        return INVALID_HANDLE_VALUE;
    }
    auto handle = std::make_shared<DirectoryHandle>();
    handle->mode = DirectoryHandle::Mode::Replay;
    handle->listing = std::move(listing);
    handle->next_index = 1;
    handle->cache_key = key;
    *find_data = handle->listing->entries.front();
    const HANDLE value = reinterpret_cast<HANDLE>(ToHandleValue(handle));
    RegisterDirectoryHandle(std::move(handle));
    return value;
}

HANDLE WrapOriginalHandle(HANDLE original, const std::wstring& key,
                          const WIN32_FIND_DATAW& first_entry) {
    if (original == INVALID_HANDLE_VALUE) {
        return original;
    }
    auto handle = std::make_shared<DirectoryHandle>();
    handle->mode = DirectoryHandle::Mode::PassThrough;
    handle->original = original;
    handle->cache_key = key;
    handle->captured.push_back(first_entry);
    const HANDLE value = reinterpret_cast<HANDLE>(ToHandleValue(handle));
    RegisterDirectoryHandle(std::move(handle));
    return value;
}

BOOL WINAPI HookGetFileAttributesExW(LPCWSTR file_name, GET_FILEEX_INFO_LEVELS level, LPVOID info) {
    if (!g_file_attribute_cache || !IsActive() || level != GetFileExInfoStandard ||
        !IsAllowedPath(file_name)) {
        return g_original_get_attributes(file_name, level, info);
    }

    const std::uint64_t now = GetTickCount64();
    const std::wstring key(file_name);
    {
        std::shared_lock lock(g_attribute_lock);
        const auto iterator = g_attribute_cache.find(key);
        if (iterator != g_attribute_cache.end() && iterator->second.expires_at > now) {
            auto* destination = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(info);
            if (iterator->second.result) {
                *destination = iterator->second.data;
            }
            SetLastError(iterator->second.last_error);
            telemetry::RecordAttributeHit();
            return iterator->second.result;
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

    std::unique_lock lock(g_attribute_lock);
    if (g_attribute_cache.size() >= g_max_entries) {
        RemoveExpiredEntries(g_attribute_cache, now);
        if (g_attribute_cache.size() >= g_max_entries) {
            g_attribute_cache.clear();
        }
    }
    g_attribute_cache[key] = entry;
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
    const bool active = IsActive() && IsAllowedPath(file_name);
    if (!active || (!g_directory_miss_cache && !g_directory_listing_w_enabled)) {
        return g_original_find_first_file(file_name, find_data);
    }

    const uint64_t now = GetTickCount64();
    const std::wstring key = MakeDirectoryKey(L'W', file_name, -1, -1);
    if (g_directory_miss_cache) {
        DWORD cached_error = ERROR_SUCCESS;
        if (LookupDirectoryMiss(key, now, cached_error)) {
            SetLastError(cached_error);
            return INVALID_HANDLE_VALUE;
        }
    }
    if (g_directory_listing_w_enabled) {
        std::shared_ptr<const DirectoryListing> listing;
        if (LookupDirectoryListing(key, now, listing)) {
            return CreateReplayHandle(key, std::move(listing), find_data);
        }
    }

    HANDLE result = g_original_find_first_file(file_name, find_data);
    if (result != INVALID_HANDLE_VALUE) {
        if (g_directory_listing_w_enabled && find_data != nullptr) {
            return WrapOriginalHandle(result, key, *find_data);
        }
        return result;
    }
    if (!g_directory_miss_cache) {
        return result;
    }
    const DWORD last_error = GetLastError();
    telemetry::RecordDirectoryMissMiss();
    if (ShouldCacheError(last_error)) {
        std::unique_lock lock(g_directory_lock);
        StoreDirectoryMiss(key, last_error, now);
    }
    SetLastError(last_error);
    return INVALID_HANDLE_VALUE;
}

HANDLE WINAPI HookFindFirstFileExW(LPCWSTR file_name, FINDEX_INFO_LEVELS info_level,
                                   LPVOID find_data, FINDEX_SEARCH_OPS search_ops,
                                   LPVOID search_filter, DWORD additional_flags) {
    const bool active = IsActive() && IsAllowedPath(file_name);
    DWORD effective_flags = additional_flags;
    if (g_large_fetch_hint && active && info_level == FindExInfoBasic &&
        (additional_flags & FIND_FIRST_EX_LARGE_FETCH) == 0) {
        effective_flags |= FIND_FIRST_EX_LARGE_FETCH;
        telemetry::RecordLargeFetchHint();
    }

    const uint64_t now = GetTickCount64();
    std::wstring key;
    if (active && (g_directory_miss_cache || g_directory_listing_ex_enabled)) {
        key = MakeDirectoryKey(L'X', file_name, static_cast<int>(info_level),
                              static_cast<int>(search_ops));
    }
    if (g_directory_miss_cache && active) {
        DWORD cached_error = ERROR_SUCCESS;
        if (LookupDirectoryMiss(key, now, cached_error)) {
            SetLastError(cached_error);
            return INVALID_HANDLE_VALUE;
        }
    }
    if (g_directory_listing_ex_enabled && active) {
        std::shared_ptr<const DirectoryListing> listing;
        if (LookupDirectoryListing(key, now, listing)) {
            return CreateReplayHandle(key, std::move(listing),
                                      static_cast<LPWIN32_FIND_DATAW>(find_data));
        }
    }

    HANDLE result = g_original_find_first_file_ex(
        file_name, info_level, find_data, search_ops, search_filter, effective_flags);
    if (result != INVALID_HANDLE_VALUE) {
        if (g_directory_listing_ex_enabled && active && find_data != nullptr) {
            return WrapOriginalHandle(
                result, key, *static_cast<const WIN32_FIND_DATAW*>(find_data));
        }
        return result;
    }
    if (!g_directory_miss_cache || !active) {
        return result;
    }
    const DWORD last_error = GetLastError();
    telemetry::RecordDirectoryMissMiss();
    if (ShouldCacheError(last_error)) {
        std::unique_lock lock(g_directory_lock);
        StoreDirectoryMiss(key, last_error, now);
    }
    SetLastError(last_error);
    return INVALID_HANDLE_VALUE;
}

BOOL WINAPI HookFindNextFileW(HANDLE handle, LPWIN32_FIND_DATAW find_data) {
    const auto tracked = AcquireDirectoryHandle(handle);
    if (tracked == nullptr) {
        return g_original_find_next_file(handle, find_data);
    }
    if (find_data == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (tracked->mode == DirectoryHandle::Mode::Replay) {
        if (tracked->next_index >= tracked->listing->entries.size()) {
            SetLastError(ERROR_NO_MORE_FILES);
            return FALSE;
        }
        *find_data = tracked->listing->entries[tracked->next_index++];
        return TRUE;
    }

    const BOOL result = g_original_find_next_file(tracked->original, find_data);
    if (result) {
        if (tracked->cacheable) {
            tracked->captured.push_back(*find_data);
            if (tracked->captured.size() > g_max_directory_entries_per_listing) {
                tracked->cacheable = false;
                tracked->captured.clear();
            }
        }
        return TRUE;
    }
    if (tracked->cacheable && GetLastError() == ERROR_NO_MORE_FILES) {
        tracked->complete = true;
    }
    return FALSE;
}

BOOL WINAPI HookFindClose(HANDLE handle) {
    auto tracked = RemoveDirectoryHandle(handle);
    if (tracked == nullptr) {
        return g_original_find_close(handle);
    }

    BOOL result = TRUE;
    if (tracked->mode == DirectoryHandle::Mode::PassThrough) {
        result = g_original_find_close(tracked->original);
    }
    if (tracked->mode == DirectoryHandle::Mode::PassThrough && result &&
        tracked->cacheable && tracked->complete && IsActive() &&
        !tracked->captured.empty()) {
        auto listing = std::make_shared<DirectoryListing>();
        listing->entries = std::move(tracked->captured);
        StoreDirectoryListing(tracked->cache_key, std::move(listing), GetTickCount64());
    } else if (tracked->mode == DirectoryHandle::Mode::PassThrough &&
               (!tracked->cacheable || !tracked->complete)) {
        telemetry::RecordDirectoryListingFallback();
    }
    return result;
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
    g_max_directory_entries_per_listing = config.max_directory_entries_per_listing;
    g_max_cached_directory_entries = config.max_cached_directory_entries;
    g_file_attribute_cache = config.file_attribute_cache;
    g_sequential_read_hint = config.sequential_read_hint;
    g_directory_miss_cache = config.directory_miss_cache;
    g_directory_listing_w_enabled = false;
    g_directory_listing_ex_enabled = false;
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
    if (config.directory_miss_cache || config.directory_listing_cache) {
        status.find_first_file_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindFirstFileW",
                            reinterpret_cast<void*>(&HookFindFirstFileW),
                            reinterpret_cast<void**>(&g_original_find_first_file));
    }
    if (config.directory_miss_cache || config.directory_listing_cache ||
        config.large_fetch_hint) {
        status.find_first_file_ex_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindFirstFileExW",
                            reinterpret_cast<void*>(&HookFindFirstFileExW),
                            reinterpret_cast<void**>(&g_original_find_first_file_ex));
    }
    if (config.directory_listing_cache) {
        status.find_next_file_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindNextFileW",
                            reinterpret_cast<void*>(&HookFindNextFileW),
                            reinterpret_cast<void**>(&g_original_find_next_file));
        status.find_close_hook =
            g_hooks.Install(host, L"KERNEL32.dll", "FindClose",
                            reinterpret_cast<void*>(&HookFindClose),
                            reinterpret_cast<void**>(&g_original_find_close));
    }
    g_directory_listing_w_enabled =
        config.directory_listing_cache && status.find_first_file_hook &&
        status.find_next_file_hook && status.find_close_hook;
    g_directory_listing_ex_enabled =
        config.directory_listing_cache && status.find_first_file_ex_hook &&
        status.find_next_file_hook && status.find_close_hook;
    return status;
}

void Shutdown() {
    g_hooks.Uninstall();
    {
        std::unique_lock lock(g_attribute_lock);
        g_attribute_cache.clear();
    }
    {
        std::unique_lock lock(g_directory_lock);
        g_directory_miss_entries.clear();
        g_directory_listings.clear();
        g_cached_directory_entry_count = 0;
    }
    {
        std::lock_guard lock(g_handle_lock);
        g_directory_handles.clear();
        g_has_directory_handles.store(false, std::memory_order_release);
    }
    g_roots.clear();
    g_active_until = 0;
    g_original_get_attributes = nullptr;
    g_original_create_file = nullptr;
    g_original_find_first_file = nullptr;
    g_original_find_first_file_ex = nullptr;
    g_original_find_next_file = nullptr;
    g_original_find_close = nullptr;
}

}  // namespace vic3::vfs
