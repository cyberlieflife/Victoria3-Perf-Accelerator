#include "plugin/simulation_compute.h"

#include "common/function_hook.h"
#include "common/pe_image.h"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstddef>
#include <cstdint>

namespace vic3::compute {

namespace {

struct TaskHook {
    Task task;
    const char* name;
    std::uint32_t rva;
    void* target = nullptr;
    void* original = nullptr;
};

struct State {
    Config config{};
    Status status{};
    std::atomic<bool> timing_enabled{false};
    std::array<TaskHook, 7> hooks{{
        {Task::recalculate_modifier_nodes, "RecalculateModifierNodes", 0x147E6E0},
        {Task::update_pop_growth, "UpdatePopGrowth", 0xE8B1F0},
        {Task::update_employment, "UpdateEmployment", 0xDDE8E0},
        {Task::process_economic_migration, "ProcessEconomicMigration", 0x1590A00},
        {Task::update_world_market, "UpdateWorldMarket", 0x1050EC0},
        {Task::prepare_navy_ai_data, "PrepareNavyAIData", 0x16B0220},
        {Task::update_ai, "UpdateAI", 0x165C4C0},
    }};
    std::array<std::atomic<std::uint64_t>, 7> calls{};
    std::array<std::atomic<std::uint64_t>, 7> total_ns{};
    std::array<std::atomic<std::uint64_t>, 7> max_ns{};
};

State g_state{};
vic3::hook::FunctionHookManager g_function_hooks;
constexpr std::size_t kTelemetrySyncCalls = 1024;

struct ThreadTelemetry {
    std::array<std::uint64_t, 7> calls{};
    std::array<std::uint64_t, 7> total_ns{};
    std::array<std::uint64_t, 7> max_ns{};
    std::uint64_t frequency = 0;
    std::uint64_t pending_calls = 0;

    ~ThreadTelemetry();
};

thread_local ThreadTelemetry g_thread_telemetry;

void FlushThreadTelemetry(ThreadTelemetry& telemetry);

constexpr std::uint32_t kBuildTimestamp = 0x6B0D428D;
constexpr std::uint32_t kBuildImageSize = 0x612F000;
constexpr std::uint32_t kBuildChecksum = 0x05FCB40A;

std::uint64_t CounterFrequency() {
    static const std::uint64_t frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return static_cast<std::uint64_t>(value.QuadPart);
    }();
    return frequency;
}

std::uint64_t ElapsedNanoseconds(std::uint64_t begin, std::uint64_t end,
                                 std::uint64_t frequency) {
    return ((end - begin) * 1000000000ull) / frequency;
}

void RecordInvocation(std::uint32_t task_id, std::uint64_t begin,
                      std::uint64_t end) {
    if (task_id == 0 || task_id > g_state.calls.size()) {
        return;
    }
    const std::size_t index = task_id - 1;
    const std::uint64_t elapsed =
        ElapsedNanoseconds(begin, end, g_thread_telemetry.frequency);
    ++g_thread_telemetry.calls[index];
    g_thread_telemetry.total_ns[index] += elapsed;
    if (elapsed > g_thread_telemetry.max_ns[index]) {
        g_thread_telemetry.max_ns[index] = elapsed;
    }
    ++g_thread_telemetry.pending_calls;
    if (g_thread_telemetry.pending_calls >= kTelemetrySyncCalls) {
        FlushThreadTelemetry(g_thread_telemetry);
    }
}

void FlushThreadTelemetry(ThreadTelemetry& telemetry) {
    if (telemetry.pending_calls == 0) {
        return;
    }
    for (std::size_t index = 0; index < g_state.calls.size(); ++index) {
        if (telemetry.calls[index] == 0) {
            continue;
        }
        g_state.calls[index].fetch_add(telemetry.calls[index],
                                       std::memory_order_relaxed);
        g_state.total_ns[index].fetch_add(telemetry.total_ns[index],
                                          std::memory_order_relaxed);
        std::uint64_t previous =
            g_state.max_ns[index].load(std::memory_order_relaxed);
        while (telemetry.max_ns[index] > previous &&
               !g_state.max_ns[index].compare_exchange_weak(
                   previous, telemetry.max_ns[index],
                   std::memory_order_relaxed)) {
        }
    }
    telemetry = {};
}

ThreadTelemetry::~ThreadTelemetry() {
    FlushThreadTelemetry(*this);
}

void RecordInvocation(Task task, LARGE_INTEGER begin, LARGE_INTEGER end) {
    RecordInvocation(static_cast<std::uint32_t>(task), begin.QuadPart,
                     end.QuadPart);
}

using TickTaskFunction = void(WINAPI*)(void*, void*);

struct alignas(64) HookRuntime {
    std::atomic<bool> timing_enabled{false};
};

std::array<HookRuntime, 7> g_hook_runtime{};

template <Task TaskValue, std::size_t Index>
void WINAPI HookTickTask(void* context, void* frame) {
    void* original = g_state.hooks[Index].original;
    if (original == nullptr) {
        return;
    }
    if (!g_hook_runtime[Index].timing_enabled.load(
            std::memory_order_relaxed)) {
        reinterpret_cast<TickTaskFunction>(original)(context, frame);
        return;
    }
    LARGE_INTEGER begin{};
    QueryPerformanceCounter(&begin);
    reinterpret_cast<TickTaskFunction>(original)(context, frame);
    LARGE_INTEGER end{};
    QueryPerformanceCounter(&end);
    if (g_thread_telemetry.frequency == 0) {
        g_thread_telemetry.frequency = CounterFrequency();
    }
    RecordInvocation(TaskValue, begin, end);
}

using TickTaskDetour = void(WINAPI*)(void*, void*);

const std::array<TickTaskDetour, 7>& Detours() {
    static const std::array<TickTaskDetour, 7> detours{{
        &HookTickTask<Task::recalculate_modifier_nodes, 0>,
        &HookTickTask<Task::update_pop_growth, 1>,
        &HookTickTask<Task::update_employment, 2>,
        &HookTickTask<Task::process_economic_migration, 3>,
        &HookTickTask<Task::update_world_market, 4>,
        &HookTickTask<Task::prepare_navy_ai_data, 5>,
        &HookTickTask<Task::update_ai, 6>,
    }};
    return detours;
}

bool IsSupportedBuild(const vic3::pe::ModuleInfo& image) {
    return image.machine == IMAGE_FILE_MACHINE_AMD64 &&
        image.timestamp == kBuildTimestamp &&
        image.image_size == kBuildImageSize &&
        image.checksum == kBuildChecksum;
}

}  // namespace

void TestResetTimingRecorder() {
    FlushThreadTelemetry(g_thread_telemetry);
    g_thread_telemetry = {};
    for (std::size_t index = 0; index < g_state.calls.size(); ++index) {
        g_state.calls[index].store(0, std::memory_order_relaxed);
        g_state.total_ns[index].store(0, std::memory_order_relaxed);
        g_state.max_ns[index].store(0, std::memory_order_relaxed);
    }
}

void SetTimingEnabled(bool enabled) {
    g_state.timing_enabled.store(enabled, std::memory_order_relaxed);
    for (auto& runtime : g_hook_runtime) {
        runtime.timing_enabled.store(enabled, std::memory_order_relaxed);
    }
}

Status Initialize(const Config& config) {
    FlushThreadTelemetry(g_thread_telemetry);
    g_thread_telemetry = {};
    g_state.config = config;
    SetTimingEnabled(false);
    g_state.status = {};
    for (std::size_t index = 0; index < g_state.calls.size(); ++index) {
        g_state.calls[index].store(0, std::memory_order_relaxed);
        g_state.total_ns[index].store(0, std::memory_order_relaxed);
        g_state.max_ns[index].store(0, std::memory_order_relaxed);
    }
    if (!config.enabled) {
        return g_state.status;
    }

    vic3::pe::ModuleInfo image{};
    if (!vic3::pe::InspectModule(GetModuleHandleW(nullptr), image) ||
        !IsSupportedBuild(image)) {
        return g_state.status;
    }
    g_state.status.supported_build = true;
    const auto* base = static_cast<const std::uint8_t*>(image.base);
    const auto& detours = Detours();
    for (std::size_t index = 0; index < g_state.hooks.size(); ++index) {
        TaskHook& hook = g_state.hooks[index];
        hook.target = const_cast<std::uint8_t*>(base) + hook.rva;
    }
    if (!g_function_hooks.Initialize()) {
        return g_state.status;
    }
    for (std::size_t index = 0; index < g_state.hooks.size(); ++index) {
        TaskHook& hook = g_state.hooks[index];
        if (!g_function_hooks.Create(hook.target, reinterpret_cast<void*>(detours[index]),
                                     &hook.original)) {
            g_function_hooks.Uninstall();
            g_state.status.installed_hooks = 0;
            return g_state.status;
        }
        ++g_state.status.installed_hooks;
    }
    if (!g_function_hooks.Enable()) {
        g_function_hooks.Uninstall();
        g_state.status.installed_hooks = 0;
        return g_state.status;
    }
    g_state.status.initialized = true;
    SetTimingEnabled(true);
    return g_state.status;
}

Status GetStatus() {
    return g_state.status;
}

const char* TaskName(Task task) {
    const std::size_t index = static_cast<std::size_t>(task) - 1;
    return index < g_state.hooks.size() ? g_state.hooks[index].name : "";
}

TaskSnapshot GetTaskSnapshot(Task task) {
    FlushThreadTelemetry(g_thread_telemetry);
    const std::size_t index = static_cast<std::size_t>(task) - 1;
    if (index >= g_state.calls.size()) {
        return {};
    }
    return TaskSnapshot{
        g_state.calls[index].load(std::memory_order_relaxed),
        g_state.total_ns[index].load(std::memory_order_relaxed),
        g_state.max_ns[index].load(std::memory_order_relaxed),
    };
}

bool TestInstallHooks(void* const* targets) {
    if (targets == nullptr || g_state.status.initialized) {
        return false;
    }
    g_state.status.installed_hooks = 0;
    if (!g_function_hooks.Initialize()) {
        return false;
    }
    const auto& detours = Detours();
    for (std::size_t index = 0; index < g_state.hooks.size(); ++index) {
        TaskHook& hook = g_state.hooks[index];
        if (targets[index] == nullptr ||
            !g_function_hooks.Create(targets[index],
                                     reinterpret_cast<void*>(detours[index]),
                                     &hook.original)) {
            g_function_hooks.Uninstall();
            g_state.status.installed_hooks = 0;
            return false;
        }
        hook.target = targets[index];
        ++g_state.status.installed_hooks;
    }
    if (!g_function_hooks.Enable()) {
        g_function_hooks.Uninstall();
        g_state.status.installed_hooks = 0;
        return false;
    }
    g_state.status.initialized = true;
    SetTimingEnabled(true);
    return true;
}

void TestSetTimingEnabled(bool enabled) {
    SetTimingEnabled(enabled);
}

std::uint64_t GetTotalCalls() {
    FlushThreadTelemetry(g_thread_telemetry);
    std::uint64_t total = 0;
    for (const auto& calls : g_state.calls) {
        total += calls.load(std::memory_order_relaxed);
    }
    return total;
}

std::uint64_t GetTotalNanoseconds() {
    FlushThreadTelemetry(g_thread_telemetry);
    std::uint64_t total = 0;
    for (const auto& task : g_state.total_ns) {
        total += task.load(std::memory_order_relaxed);
    }
    return total;
}

bool WriteSnapshot(const wchar_t* path) {
    if (path == nullptr) {
        return false;
    }
    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"wb") != 0 || file == nullptr) {
        return false;
    }
    std::fputs("task,calls,total_ns,max_ns\n", file);
    for (std::size_t index = 0; index < g_state.hooks.size(); ++index) {
        const TaskSnapshot snapshot = GetTaskSnapshot(
            static_cast<Task>(index + 1));
        std::fprintf(file, "%s,%llu,%llu,%llu\n",
                     g_state.hooks[index].name,
                     static_cast<unsigned long long>(snapshot.calls),
                     static_cast<unsigned long long>(snapshot.total_ns),
                     static_cast<unsigned long long>(snapshot.max_ns));
    }
    const bool written = std::ferror(file) == 0;
    std::fclose(file);
    return written;
}

void TestRecordTiming(std::uint32_t task_id, std::uint64_t begin,
                      std::uint64_t end, std::uint64_t frequency) {
    g_thread_telemetry.frequency = frequency;
    RecordInvocation(task_id, begin, end);
}

TaskSnapshot TestGetTimingSnapshot(std::uint32_t task_id) {
    FlushThreadTelemetry(g_thread_telemetry);
    if (task_id == 0 || task_id > g_state.calls.size()) {
        return {};
    }
    const std::size_t index = task_id - 1;
    return TaskSnapshot{
        g_state.calls[index].load(std::memory_order_relaxed),
        g_state.total_ns[index].load(std::memory_order_relaxed),
        g_state.max_ns[index].load(std::memory_order_relaxed),
    };
}

void Shutdown() {
    g_function_hooks.Uninstall();
    SetTimingEnabled(false);
    for (auto& hook : g_state.hooks) {
        hook.target = nullptr;
        hook.original = nullptr;
    }
    g_state.status = {};
    g_state.config = {};
    FlushThreadTelemetry(g_thread_telemetry);
    g_thread_telemetry = {};
    for (std::size_t index = 0; index < g_state.calls.size(); ++index) {
        g_state.calls[index].store(0, std::memory_order_relaxed);
        g_state.total_ns[index].store(0, std::memory_order_relaxed);
        g_state.max_ns[index].store(0, std::memory_order_relaxed);
    }
}

}  // namespace vic3::compute

extern "C" __declspec(dllexport) uint32_t WINAPI Vic3PerfGetComputeFlags() {
    const auto status = vic3::compute::GetStatus();
    return (status.supported_build ? 1u : 0u) |
        (status.initialized ? 2u : 0u);
}

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetComputeInstalledHooks() {
    return vic3::compute::GetStatus().installed_hooks;
}

extern "C" __declspec(dllexport) void WINAPI Vic3PerfGetComputeTaskSnapshot(
    uint32_t task, vic3::compute::TaskSnapshot* snapshot) {
    if (snapshot == nullptr) {
        return;
    }
    *snapshot = vic3::compute::GetTaskSnapshot(
        static_cast<vic3::compute::Task>(task));
}
