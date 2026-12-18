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
    uint32_t normal_spill_threshold = 0;
    uint32_t compact_thread_groups_per_core = 0;
    bool steer_workers = true;
    bool lower_background_priority = true;
    bool boost_normal_priority = false;
    bool hard_affinity = false;
    bool core_class_affinity = true;
    bool tune_task_execution = true;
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
    uint32_t normal_task_spill_threshold = 0;
    uint64_t normal_priority_raised = 0;
    uint64_t hard_affinity_applied = 0;
    uint64_t hard_affinity_failures = 0;
    uint64_t core_class_affinity_applied = 0;
    uint64_t core_class_affinity_failures = 0;
    uint64_t task_execution_tuned = 0;
    uint64_t task_execution_failures = 0;
    bool background_priority_lowered = false;
};

struct TaskCpuSnapshot {
    uint64_t tracked_threads = 0;
    uint64_t kernel_ms = 0;
    uint64_t user_ms = 0;
    uint64_t total_ms = 0;
    uint64_t average_ms = 0;
};

Status Initialize(const Config& config);

Status GetStatus();

TaskCpuSnapshot GetTaskCpuSnapshot();

void Shutdown();

}  // namespace vic3::scheduler

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSchedulerCap();

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSchedulerFlags();

extern "C" __declspec(dllexport) uint64_t WINAPI
Vic3PerfGetSchedulerCounter(uint32_t index);
