#include "plugin/process_tune.h"

#include "common/cpu_topology.h"

#include <processthreadsapi.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <vector>

namespace vic3::process {

namespace {

Status g_status{};
bool g_timer_period_active = false;
bool g_execution_state_active = false;
bool g_thread_execution_state_active = false;
DWORD g_main_thread_id = 0;
std::atomic<std::uint32_t> g_worker_steer_index{0};
std::atomic<std::uint32_t> g_low_priority_steer_index{0};
vic3::cpu::Topology g_topology{};
std::vector<std::uint32_t> g_spread_performance_processors;
std::vector<std::uint32_t> g_spread_efficiency_processors;
uint32_t g_compact_normal_groups_per_core = 0;

bool SelectIdealProcessor(uint32_t& processor, uint8_t& efficiency, std::string& summary) {
    g_topology = vic3::cpu::Inspect();
    const uint32_t core_count = static_cast<uint32_t>(g_topology.cores.size());
    char text[96]{};
    std::snprintf(text, sizeof(text), "cores=%u performance=%u efficiency=%u max_class=%u",
                  core_count,
                  static_cast<unsigned>(g_topology.performance_processors.size()),
                  static_cast<unsigned>(g_topology.efficiency_processors.size()),
                  static_cast<unsigned>(g_topology.max_efficiency_class));
    summary.assign(text);
    processor = g_topology.primary_performance_processor();
    efficiency = 0;
    return !g_topology.empty();
}

bool DisablePowerThrottling() {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
}

bool DisableBackgroundTimerThrottling() {
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    return SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state)) != FALSE;
}

void ConfigureMainThread(const Config& config, DWORD main_thread_id, Status& status) {
    if (main_thread_id == 0) {
        return;
    }
    HANDLE thread = OpenThread(THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, main_thread_id);
    if (thread == nullptr) {
        return;
    }

    uint32_t ideal_processor = 0;
    uint8_t efficiency = 0;
    std::string summary;
    if (config.steer_main_thread && SelectIdealProcessor(ideal_processor, efficiency, summary)) {
        const DWORD previous = SetThreadIdealProcessor(thread, ideal_processor);
        status.main_thread_steered = previous != static_cast<DWORD>(-1);
        status.ideal_processor = ideal_processor;
        status.main_core_efficiency = efficiency;
        status.topology_summary = std::move(summary);
    }
    if (config.boost_main_thread_priority) {
        status.main_thread_priority_boosted =
            SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL) != FALSE;
    }
    CloseHandle(thread);
}

}  // namespace

uint32_t DefaultTopologyWorkerLimit(const vic3::cpu::Topology& topology) {
    // Every engine task gets a stable placement budget, while SMT siblings
    // remain available when physical lanes are exhausted.
    return std::max<uint32_t>(
        1, static_cast<uint32_t>(topology.performance_processors.size() +
                                 topology.efficiency_processors.size()));
}

uint32_t MainThreadReservedWorkerLimit(const vic3::cpu::Topology& topology) {
    // The first P-core lane stays reserved for the simulation main thread.
    const uint32_t performance_cores =
        vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::performance);
    const uint32_t performance_lanes =
        static_cast<uint32_t>(topology.performance_processors.size());
    const uint32_t efficiency_lanes =
        static_cast<uint32_t>(topology.efficiency_processors.size());
    if (performance_cores == 0 || performance_lanes == 0) {
        return DefaultTopologyWorkerLimit(topology);
    }
    return std::max<uint32_t>(1, performance_lanes - 1 + efficiency_lanes);
}

uint32_t SelectNormalTaskProcessor(const vic3::cpu::Topology& performance_topology,
                                   uint32_t group, bool compact_groups) {
    const auto lanes = vic3::cpu::SpreadLogicalProcessors(
        performance_topology, vic3::cpu::CoreKind::performance);
    if (lanes.empty()) {
        return 0;
    }
    std::vector<const vic3::cpu::Core*> performance_cores;
    performance_cores.reserve(performance_topology.cores.size());
    for (const auto& core : performance_topology.cores) {
        if (core.kind == vic3::cpu::CoreKind::performance) {
            performance_cores.push_back(&core);
        }
    }
    if (compact_groups && !performance_cores.empty()) {
        const auto& core = *performance_cores[group % performance_cores.size()];
        return core.logical_processors.front();
    }
    const size_t performance_task_lanes = lanes.size() > 1 ? lanes.size() - 1 : 0;
    if (group < performance_task_lanes) {
        return lanes[1 + group];
    }
    // Normal workers that exceed the reserved P-core lanes use idle E-core
    // lanes before sharing a P-core sibling.
    const auto efficiency_lanes = vic3::cpu::SpreadLogicalProcessors(
        performance_topology, vic3::cpu::CoreKind::efficiency);
    if (!efficiency_lanes.empty()) {
        return efficiency_lanes[(group - performance_task_lanes) %
                                efficiency_lanes.size()];
    }
    return performance_cores.empty()
        ? 0
        : performance_cores[group % performance_cores.size()]->logical_processors.front();
}

bool ApplyHardAffinity(HANDLE thread, uint32_t processor) {
    if (thread == nullptr || g_topology.empty()) {
        return false;
    }
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const uint32_t processor_count = std::min<std::uint32_t>(
        info.dwNumberOfProcessors, static_cast<std::uint32_t>(sizeof(KAFFINITY) * 8));
    if (processor >= processor_count) {
        return false;
    }
    return SetThreadAffinityMask(
               thread, static_cast<KAFFINITY>(1) << processor) != 0;
}

uint64_t ProcessorClassMask(const vic3::cpu::Topology& topology,
                            uint32_t processor) {
    const auto found = std::find_if(
        topology.cores.begin(), topology.cores.end(),
        [processor](const vic3::cpu::Core& core) {
            return std::find(core.logical_processors.begin(),
                             core.logical_processors.end(),
                             processor) != core.logical_processors.end();
        });
    if (found == topology.cores.end()) {
        return 0;
    }
    uint64_t mask = 0;
    for (const auto& core : topology.cores) {
        if (core.kind != found->kind) {
            continue;
        }
        for (const uint32_t lane : core.logical_processors) {
            if (lane < 64) {
                mask |= static_cast<uint64_t>(1) << lane;
            }
        }
    }
    return mask;
}

uint64_t TaskProcessorClassMask(const vic3::cpu::Topology& topology,
                                uint32_t processor, bool low_priority) {
    uint64_t mask = ProcessorClassMask(topology, processor);
    if (!low_priority && topology.performance_processors.size() > 1) {
        const uint32_t reserved = topology.primary_performance_processor();
        if (reserved < 64) {
            mask &= ~(static_cast<uint64_t>(1) << reserved);
        }
    }
    return mask;
}

bool ApplyCoreClassAffinity(HANDLE thread, uint32_t processor,
                            bool low_priority) {
    if (thread == nullptr || GetActiveProcessorGroupCount() != 1) {
        return false;
    }
    const uint64_t mask = TaskProcessorClassMask(g_topology, processor,
                                                 low_priority);
    if (mask == 0) {
        return false;
    }
    return SetThreadAffinityMask(thread, static_cast<KAFFINITY>(mask)) != 0;
}

bool TuneTaskThreadExecution(HANDLE thread) {
    if (thread == nullptr) {
        return false;
    }
    THREAD_POWER_THROTTLING_STATE state{};
    state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    const bool throttling_disabled =
        SetThreadInformation(thread, ThreadPowerThrottling, &state,
                             sizeof(state)) != FALSE;
    return throttling_disabled;
}

Status Initialize(const Config& config, DWORD main_thread_id) {
    g_main_thread_id = main_thread_id;
    SelectIdealProcessor(g_status.ideal_processor, g_status.main_core_efficiency,
                         g_status.topology_summary);
    g_status.performance_cores = static_cast<uint32_t>(
        vic3::cpu::ProcessorCount(g_topology, vic3::cpu::CoreKind::performance));
    g_status.efficiency_cores = static_cast<uint32_t>(
        vic3::cpu::ProcessorCount(g_topology, vic3::cpu::CoreKind::efficiency));
    g_spread_performance_processors = vic3::cpu::SpreadLogicalProcessors(
        g_topology, vic3::cpu::CoreKind::performance);
    g_spread_efficiency_processors = vic3::cpu::SpreadLogicalProcessors(
        g_topology, vic3::cpu::CoreKind::efficiency);
    g_compact_normal_groups_per_core = config.compact_normal_groups_per_core;
    const uint32_t isolated_limit = MainThreadReservedWorkerLimit(g_topology);
    const uint32_t topology_limit = isolated_limit;
    g_status.worker_thread_limit_derived = topology_limit;
    g_status.worker_thread_limit =
        config.worker_thread_limit != 0
            ? std::min<uint32_t>(config.worker_thread_limit, topology_limit)
            : topology_limit;
    g_status.normal_task_thread_limit = config.normal_task_thread_limit != 0
        ? std::min<uint32_t>(config.normal_task_thread_limit, g_status.worker_thread_limit)
        : g_status.worker_thread_limit;
    g_status.low_priority_task_thread_limit =
        config.low_priority_task_thread_limit != 0
            ? config.low_priority_task_thread_limit
            : g_status.efficiency_cores;
    g_status.normal_task_spill_threshold = config.normal_task_spill_threshold;
    g_status.hard_affinity = config.hard_affinity;
    g_status.core_class_affinity = config.core_class_affinity;
    g_status.normal_task_priority_boosted = config.boost_normal_task_priority;
    g_status.task_execution_tuned = config.tune_task_execution;
    if (config.enable_timer_resolution) {
        g_timer_period_active = timeBeginPeriod(1) == TIMERR_NOERROR;
        g_status.timer_resolution_set = g_timer_period_active;
    }
    if (config.disable_power_throttling) {
        g_execution_state_active = DisablePowerThrottling();
        g_thread_execution_state_active = DisableBackgroundTimerThrottling();
        g_status.power_throttling_disabled = g_execution_state_active || g_thread_execution_state_active;
    }
    g_status.main_thread_id = main_thread_id;
    ConfigureMainThread(config, main_thread_id, g_status);
    return g_status;
}

void Shutdown() {
    if (g_timer_period_active) {
        timeEndPeriod(1);
        g_timer_period_active = false;
    }
    g_execution_state_active = false;
    g_thread_execution_state_active = false;
    g_main_thread_id = 0;
    g_worker_steer_index.store(0, std::memory_order_relaxed);
    g_low_priority_steer_index.store(0, std::memory_order_relaxed);
    g_spread_performance_processors.clear();
    g_spread_efficiency_processors.clear();
    g_compact_normal_groups_per_core = 0;
    g_topology = {};
    g_status = {};
}

bool SteerTaskThread(HANDLE thread, bool low_priority, uint32_t group,
                     uint32_t* processor) {
    if (!g_topology.empty() && thread != nullptr) {
        const uint32_t candidate = low_priority
            ? ([&]() {
                const uint32_t index =
                    g_low_priority_steer_index.fetch_add(1, std::memory_order_relaxed);
                return g_spread_efficiency_processors.empty()
                    ? g_topology.cores[index % g_topology.cores.size()].processor
                    : g_spread_efficiency_processors[
                        index % g_spread_efficiency_processors.size()];
              })()
            : SelectNormalTaskProcessor(
                g_topology, group / std::max<uint32_t>(
                    1, g_compact_normal_groups_per_core),
                g_compact_normal_groups_per_core != 0);
        const DWORD previous = SetThreadIdealProcessor(thread, candidate);
        if (previous != static_cast<DWORD>(-1)) {
            if (processor != nullptr) {
                *processor = candidate;
            }
            return true;
        }
    }
    return false;
}

}  // namespace vic3::process
