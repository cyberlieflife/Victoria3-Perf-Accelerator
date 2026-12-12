#include "plugin/task_scheduler.h"

#include "common/iat_hook.h"
#include "plugin/process_tune.h"

#include <windows.h>

#include <atomic>
#include <cwchar>

namespace vic3::scheduler {

namespace {

struct State {
    Config config{};
    Status status{};
    std::atomic<std::uint64_t> created{0};
    std::atomic<std::uint64_t> task_threads{0};
    std::atomic<std::uint64_t> named_workers{0};
    std::atomic<std::uint64_t> steered{0};
    std::atomic<std::uint32_t> normal_named{0};
    std::atomic<std::uint32_t> low_priority_named{0};
    std::atomic<std::uint32_t> normal_steered{0};
    std::atomic<std::uint32_t> low_priority_steered{0};
    std::atomic<std::uint32_t> normal_group_landings{0};
};

State g_state{};
vic3::hook::IatHookManager g_hooks;

using CreateThreadFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, SIZE_T,
                                       LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);
using SetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PCWSTR);
CreateThreadFn g_original_create_thread = nullptr;
SetThreadDescriptionFn g_original_set_thread_description = nullptr;

WorkerKind ClassifyWorkerImpl(PCWSTR description) {
    if (description == nullptr) {
        return WorkerKind::none;
    }
    if (std::wcsncmp(description, L"Task_P_BN", 9) == 0 ||
        std::wcsncmp(description, L"Task_BN", 7) == 0) {
        return WorkerKind::low_priority;
    }
    if (std::wcsncmp(description, L"Task_P_N", 8) == 0 ||
        std::wcsncmp(description, L"Task_N", 6) == 0) {
        return WorkerKind::normal;
    }
    for (const wchar_t* cursor = description; *cursor != L'\0'; ++cursor) {
        if (*cursor != L'_') {
            continue;
        }
        if (std::wcsncmp(cursor, L"_Priority_", 10) == 0) {
            return WorkerKind::low_priority;
        }
        if (std::wcsncmp(cursor, L"_P_", 3) == 0) {
            return WorkerKind::normal;
        }
    }
    return WorkerKind::none;
}

HANDLE WINAPI HookCreateThread(LPSECURITY_ATTRIBUTES attributes, SIZE_T stack_size,
                               LPTHREAD_START_ROUTINE start_routine, LPVOID parameter,
                               DWORD flags, LPDWORD thread_id) {
    HANDLE thread = g_original_create_thread(
        attributes, stack_size, start_routine, parameter, flags, thread_id);
    if (thread != nullptr) {
        g_state.created.fetch_add(1, std::memory_order_relaxed);
    }
    return thread;
}

HRESULT WINAPI HookSetThreadDescription(HANDLE thread, PCWSTR description) {
    const HRESULT result = g_original_set_thread_description(thread, description);
    const WorkerKind kind = ClassifyWorkerImpl(description);
    if (FAILED(result) || thread == nullptr || kind == WorkerKind::none) {
        return result;
    }

    const bool low_priority = kind == WorkerKind::low_priority;
    auto& by_kind = low_priority ? g_state.low_priority_named
                                 : g_state.normal_named;
    const std::uint32_t named_index =
        by_kind.fetch_add(1, std::memory_order_relaxed);
    const std::uint32_t assigned = named_index + 1;
    g_state.task_threads.fetch_add(1, std::memory_order_relaxed);
    if (!g_state.config.steer_workers) {
        return result;
    }

    const std::uint32_t limit = low_priority
        ? g_state.config.low_priority_threads
        : g_state.config.normal_threads;
    if (limit == 0 || assigned > limit) {
        return result;
    }

    std::uint32_t processor = 0;
    const uint32_t group = low_priority ? 0 : named_index;
    if (vic3::process::SteerTaskThread(thread, low_priority, group, &processor)) {
        if (low_priority && g_state.config.lower_background_priority) {
            // Keep background work behind latency-sensitive task lanes.
            const int previous_priority = GetThreadPriority(thread);
            if (previous_priority == THREAD_PRIORITY_NORMAL &&
                SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL)) {
                g_state.status.background_priority_lowered = true;
            }
        }
        auto& steered_by_kind = low_priority ? g_state.low_priority_steered
                                             : g_state.normal_steered;
        steered_by_kind.fetch_add(1, std::memory_order_relaxed);
        g_state.status.last_processor = processor;
        g_state.steered.fetch_add(1, std::memory_order_relaxed);
        g_state.named_workers.fetch_add(1, std::memory_order_relaxed);
        if (!low_priority && g_state.config.compact_thread_groups_per_core != 0) {
            g_state.normal_group_landings.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return result;
}

}  // namespace

WorkerKind ClassifyWorker(const wchar_t* description) {
    return ClassifyWorkerImpl(description);
}

Status Initialize(const Config& config) {
    g_state.config = config;
    g_state.status.initialized = false;
    g_state.status.create_thread_hooked = false;
    g_state.status.set_description_hooked = false;
    g_state.status.background_priority_lowered = false;
    g_state.status.worker_cap = config.worker_cap;
    g_state.status.last_processor = 0;
    g_state.status.created_threads = 0;
    g_state.status.engine_task_threads = 0;
    g_state.status.named_worker_threads = 0;
    g_state.status.worker_threads_steered = 0;
    if (!config.enabled) {
        return g_state.status;
    }

    g_state.status.worker_cap = config.worker_cap;
    if (!g_hooks.Install(
            GetModuleHandleW(nullptr), L"kernel32.dll", "CreateThread",
            reinterpret_cast<void*>(&HookCreateThread),
            reinterpret_cast<void**>(&g_original_create_thread))) {
        return g_state.status;
    }
    g_state.status.create_thread_hooked = true;
    g_state.status.set_description_hooked = g_hooks.Install(
        GetModuleHandleW(nullptr), L"kernel32.dll", "SetThreadDescription",
        reinterpret_cast<void*>(&HookSetThreadDescription),
        reinterpret_cast<void**>(&g_original_set_thread_description));
    g_state.status.initialized = g_state.status.create_thread_hooked &&
        g_state.status.set_description_hooked;
    return g_state.status;
}

Status GetStatus() {
    Status status = g_state.status;
    status.created_threads = g_state.created.load(std::memory_order_relaxed);
    status.engine_task_threads = g_state.task_threads.load(std::memory_order_relaxed);
    status.named_worker_threads =
        g_state.named_workers.load(std::memory_order_relaxed);
    status.worker_threads_steered = g_state.steered.load(std::memory_order_relaxed);
    status.normal_task_threads =
        g_state.normal_named.load(std::memory_order_relaxed);
    status.low_priority_task_threads =
        g_state.low_priority_named.load(std::memory_order_relaxed);
    status.normal_task_steered =
        g_state.normal_steered.load(std::memory_order_relaxed);
    status.low_priority_task_steered =
        g_state.low_priority_steered.load(std::memory_order_relaxed);
    status.normal_task_group_landings = g_state.normal_group_landings.load(
        std::memory_order_relaxed);
    return status;
}

void Shutdown() {
    g_hooks.Uninstall();
    g_original_create_thread = nullptr;
    g_original_set_thread_description = nullptr;
    g_state.config = {};
    g_state.status = {};
    g_state.created.store(0, std::memory_order_relaxed);
    g_state.task_threads.store(0, std::memory_order_relaxed);
    g_state.named_workers.store(0, std::memory_order_relaxed);
    g_state.steered.store(0, std::memory_order_relaxed);
    g_state.normal_named.store(0, std::memory_order_relaxed);
    g_state.low_priority_named.store(0, std::memory_order_relaxed);
    g_state.normal_steered.store(0, std::memory_order_relaxed);
    g_state.low_priority_steered.store(0, std::memory_order_relaxed);
    g_state.normal_group_landings.store(0, std::memory_order_relaxed);
}

}  // namespace vic3::scheduler

extern "C" uint32_t WINAPI Vic3PerfGetSchedulerCap() {
    return vic3::scheduler::GetStatus().worker_cap;
}

extern "C" uint32_t WINAPI Vic3PerfGetSchedulerFlags() {
    const auto status = vic3::scheduler::GetStatus();
    return (status.initialized ? 1u : 0u) |
        (status.create_thread_hooked ? 2u : 0u) |
        (status.set_description_hooked ? 4u : 0u);
}

extern "C" uint64_t WINAPI Vic3PerfGetSchedulerCounter(uint32_t index) {
    const auto status = vic3::scheduler::GetStatus();
    switch (index) {
        case 0:
            return status.created_threads;
        case 1:
            return status.engine_task_threads;
        case 2:
            return status.named_worker_threads;
        case 3:
            return status.worker_threads_steered;
        case 4:
            return status.last_processor;
        case 5:
            return status.normal_task_threads;
        case 6:
            return status.low_priority_task_threads;
        case 7:
            return status.normal_task_steered;
        case 8:
            return status.low_priority_task_steered;
        case 9:
            return status.background_priority_lowered ? 1 : 0;
        case 10:
            return status.normal_task_group_landings;
        default:
            return 0;
    }
}
