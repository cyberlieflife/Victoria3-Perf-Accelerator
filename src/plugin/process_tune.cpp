#include "plugin/process_tune.h"

#include <processthreadsapi.h>
#include <timeapi.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <new>
#include <vector>

namespace vic3::process {

namespace {

Status g_status{};
bool g_timer_period_active = false;
bool g_execution_state_active = false;
bool g_thread_execution_state_active = false;
DWORD g_main_thread_id = 0;

bool SelectIdealProcessor(uint32_t& processor, uint8_t& efficiency, std::string& summary) {
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) {
        return false;
    }
    std::unique_ptr<std::uint8_t[]> buffer(new (std::nothrow) std::uint8_t[bytes]);
    if (buffer == nullptr ||
        GetLogicalProcessorInformationEx(RelationProcessorCore,
                                         reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.get()),
                                         &bytes) == FALSE) {
        return false;
    }

    uint8_t best_efficiency = 0;
    uint32_t best_processor = 0;
    uint32_t core_count = 0;
    const std::uint8_t* cursor = buffer.get();
    const std::uint8_t* end = cursor + bytes;
    while (cursor < end) {
        const auto* relation = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(cursor);
        if (relation->Relationship == RelationProcessorCore) {
            ++core_count;
            const PROCESSOR_RELATIONSHIP& core = relation->Processor;
            for (WORD group = 0; group < core.GroupCount; ++group) {
                KAFFINITY mask = core.GroupMask[group].Mask;
                if (mask == 0) {
                    continue;
                }
                for (uint32_t bit = 0; bit < 64; ++bit) {
                    if ((mask & (static_cast<KAFFINITY>(1) << bit)) == 0) {
                        continue;
                    }
                    const uint32_t candidate = (static_cast<uint32_t>(core.GroupMask[group].Group) << 6) | bit;
                    if (core.EfficiencyClass >= best_efficiency) {
                        best_efficiency = core.EfficiencyClass;
                        best_processor = candidate;
                    }
                    break;
                }
            }
        }
        if (relation->Size == 0) {
            break;
        }
        cursor += relation->Size;
    }

    char text[96]{};
    std::snprintf(text, sizeof(text), "cores=%u efficiency_class=%u ideal_cpu=%u",
                  core_count, static_cast<unsigned>(best_efficiency), best_processor);
    summary.assign(text);
    processor = best_processor;
    efficiency = best_efficiency;
    return core_count != 0;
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

Status Initialize(const Config& config, DWORD main_thread_id) {
    g_main_thread_id = main_thread_id;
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
    g_status = {};
}

}  // namespace vic3::process
