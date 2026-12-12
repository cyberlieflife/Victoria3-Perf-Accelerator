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
    bool large_fetch_hint = true;
    uint32_t cache_ttl_ms = 5000;
    uint32_t active_window_ms = 180000;
    size_t max_cache_entries = 100000;
    std::vector<std::wstring> roots;
};

struct Status {
    bool file_attribute_hook = false;
    bool create_file_hook = false;
    bool find_first_file_hook = false;
    bool find_first_file_ex_hook = false;
    uint32_t active_window_ms = 0;
    size_t roots = 0;
};

Status Initialize(const Config& config);

void Shutdown();

}  // namespace vic3::vfs
