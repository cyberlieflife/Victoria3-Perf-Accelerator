#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace vic3::process {

struct Config {
    bool enable_timer_resolution = true;
    bool disable_power_throttling = true;
    bool steer_main_thread = true;
    bool boost_main_thread_priority = false;
};

struct Status {
    bool timer_resolution_set = false;
    bool power_throttling_disabled = false;
    bool main_thread_steered = false;
    bool main_thread_priority_boosted = false;
    DWORD main_thread_id = 0;
    uint32_t ideal_processor = 0;
    uint8_t main_core_efficiency = 0;
    std::string topology_summary;
};

Status Initialize(const Config& config, DWORD main_thread_id);

void Shutdown();

}  // namespace vic3::process
