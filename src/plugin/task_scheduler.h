#pragma once

#include <windows.h>

#include <cstdint>

namespace vic3::scheduler {

enum class WorkerKind : std::uint32_t {
    none = 0,
    normal = 1,
    low_priority = 2,
};

WorkerKind ClassifyWorker(const wchar_t* description);

struct Config {
    bool enabled = true;
    uint32_t worker_cap = 0;
    uint32_t normal_threads = 0;
    uint32_t low_priority_threads = 0;
    uint32_t compact_thread_groups_per_core = 0;
    bool steer_workers = true;
    bool lower_background_priority = true;
};

struct Status {
    bool initialized = false;
    bool create_thread_hooked = false;
    bool set_description_hooked = false;
    uint32_t worker_cap = 0;
    uint32_t last_processor = 0;
    uint64_t created_threads = 0;
    uint64_t engine_task_threads = 0;
    uint64_t named_worker_threads = 0;
    uint64_t worker_threads_steered = 0;
    uint32_t normal_task_threads = 0;
    uint32_t low_priority_task_threads = 0;
    uint32_t normal_task_steered = 0;
    uint32_t low_priority_task_steered = 0;
    uint32_t normal_task_group_landings = 0;
    bool background_priority_lowered = false;
};

Status Initialize(const Config& config);

Status GetStatus();

void Shutdown();

}  // namespace vic3::scheduler

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSchedulerCap();

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSchedulerFlags();

extern "C" __declspec(dllexport) uint64_t WINAPI
Vic3PerfGetSchedulerCounter(uint32_t index);
