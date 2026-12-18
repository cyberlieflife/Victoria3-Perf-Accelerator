#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vic3::vfs {

struct Config {
    bool file_attribute_cache = true;
    bool sequential_read_hint = true;
    bool directory_miss_cache = true;
    bool directory_listing_cache = true;
    bool large_fetch_hint = true;
    uint32_t cache_ttl_ms = 5000;
    uint32_t active_window_ms = 180000;
    size_t max_cache_entries = 100000;
    size_t max_directory_entries_per_listing = 8192;
    size_t max_cached_directory_entries = 32768;
    std::vector<std::wstring> roots;
};

struct Status {
    bool file_attribute_hook = false;
    bool file_attribute_a_hook = false;
    bool create_file_hook = false;
    bool create_file_a_hook = false;
    bool find_first_file_hook = false;
    bool find_first_file_ex_hook = false;
    bool find_next_file_hook = false;
    bool find_close_hook = false;
    uint32_t active_window_ms = 0;
    size_t roots = 0;
};

struct ListingStoreSnapshot {
    size_t cached_entries = 0;
    size_t evicted_entries = 0;
};

ListingStoreSnapshot TestStoreDirectoryListings(
    size_t listing_count, size_t entries_per_listing,
    size_t max_cached_entries, uint32_t ttl_ms);

std::size_t TestDirectoryKeyHash(const std::wstring& path);

Status Initialize(const Config& config);

void Shutdown();

}  // namespace vic3::vfs
