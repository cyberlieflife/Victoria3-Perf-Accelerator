#pragma once

#include <windows.h>

#include "common/cpu_topology.h"

#include <cstdint>
#include <string>

namespace vic3::process {

struct Config {
    bool enable_timer_resolution = true;
    bool disable_power_throttling = true;
    bool steer_main_thread = false;
    bool boost_main_thread_priority = false;
    uint32_t worker_thread_limit = 0;
    uint32_t worker_thread_limit_derived = 0;
    uint32_t normal_task_thread_limit = 0;
    uint32_t low_priority_task_thread_limit = 0;
    uint32_t compact_normal_groups_per_core = 0;
};

struct Status {
    bool timer_resolution_set = false;
    bool power_throttling_disabled = false;
    bool main_thread_steered = false;
    bool main_thread_priority_boosted = false;
    uint32_t worker_thread_limit = 0;
    uint32_t worker_thread_limit_derived = 0;
    uint32_t performance_cores = 0;
    uint32_t efficiency_cores = 0;
    uint32_t normal_task_thread_limit = 0;
    uint32_t low_priority_task_thread_limit = 0;
    DWORD main_thread_id = 0;
    uint32_t ideal_processor = 0;
    uint8_t main_core_efficiency = 0;
    std::string topology_summary;
};

Status Initialize(const Config& config, DWORD main_thread_id);

uint32_t DefaultTopologyWorkerLimit(const vic3::cpu::Topology& topology);

uint32_t MainThreadReservedWorkerLimit(const vic3::cpu::Topology& topology);

uint32_t SelectNormalTaskProcessor(const vic3::cpu::Topology& performance_topology,
                                   uint32_t group, bool compact_groups);

bool SteerTaskThread(HANDLE thread, bool low_priority, uint32_t group,
                     uint32_t* processor = nullptr);

void Shutdown();

}  // namespace vic3::process
