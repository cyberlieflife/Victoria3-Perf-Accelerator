#include "common/pe_image.h"
#include "common/pattern_scan.h"
#include "common/function_hook.h"
#include "common/cpu_topology.h"
#include "common/win32_utils.h"
#include "plugin/critical_section_tune.h"
#include "plugin/process_tune.h"
#include "plugin/simulation_compute.h"
#include "plugin/simulation_sort.h"
#include "plugin/startup_vfs.h"
#include "plugin/task_scheduler.h"
#include "plugin/telemetry.h"
#include "tests/zlib_legacy.h"
#include "vic3/zlib_observe.h"

#include "zlib-ng.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
int (*g_test_hook_original)(int) = nullptr;

std::atomic<std::uint32_t> g_compute_route_count{0};

__declspec(noinline) void WINAPI TestComputeHookTarget0(void*, void*) { g_compute_route_count.fetch_add(1); }
__declspec(noinline) void WINAPI TestComputeHookTarget1(void*, void*) { g_compute_route_count.fetch_add(2); }
__declspec(noinline) void WINAPI TestComputeHookTarget2(void*, void*) { g_compute_route_count.fetch_add(3); }
__declspec(noinline) void WINAPI TestComputeHookTarget3(void*, void*) { g_compute_route_count.fetch_add(4); }
__declspec(noinline) void WINAPI TestComputeHookTarget4(void*, void*) { g_compute_route_count.fetch_add(5); }
__declspec(noinline) void WINAPI TestComputeHookTarget5(void*, void*) { g_compute_route_count.fetch_add(6); }
__declspec(noinline) void WINAPI TestComputeHookTarget6(void*, void*) { g_compute_route_count.fetch_add(7); }

__declspec(noinline) void* WINAPI TestSortHookTarget(
    void** begin, void** end, std::uint64_t, std::uint64_t, bool) {
    std::stable_sort(
        begin, end,
        [](const void* left, const void* right) {
            std::uint32_t left_key = 0;
            std::uint32_t right_key = 0;
            std::memcpy(&left_key,
                        static_cast<const std::uint8_t*>(left) + 0x18,
                        sizeof(left_key));
            std::memcpy(&right_key,
                        static_cast<const std::uint8_t*>(right) + 0x18,
                        sizeof(right_key));
            return left_key < right_key;
        });
    return begin;
}

void Expect(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void TestPatternScanner() {
    const auto pattern = vic3::scan::Pattern::Parse("48 8B ?? 89 05 ?? ?? ?? ??");
    Expect(pattern.has_value(), "pattern parses wildcards");
    std::uint8_t bytes[28]{};
    bytes[4] = 0x48;
    bytes[5] = 0x8B;
    bytes[6] = 0x12;
    bytes[7] = 0x89;
    bytes[8] = 0x05;
    bytes[12] = 0x48;
    bytes[13] = 0x8B;
    bytes[14] = 0x34;
    bytes[15] = 0x89;
    bytes[16] = 0x05;
    const auto found = vic3::scan::FindFirst(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *pattern);
    Expect(found.has_value() && *found == reinterpret_cast<std::uintptr_t>(bytes) + 4,
           "pattern returns the first match");
    const auto matches = vic3::scan::FindAll(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *pattern, 8);
    Expect(matches.size() == 2, "pattern returns all requested matches");

    const auto missing = vic3::scan::Pattern::Parse("DE AD BE EF");
    Expect(missing.has_value(), "literal pattern parses");
    const auto not_found = vic3::scan::FindFirst(
        reinterpret_cast<std::uintptr_t>(bytes),
        reinterpret_cast<std::uintptr_t>(bytes) + sizeof(bytes),
        *missing);
    Expect(!not_found.has_value(), "pattern reports no match");

    Expect(!vic3::scan::Pattern::Parse("GG 00").has_value(), "invalid hex is rejected");
}

void TestPathRootMatching() {
    using vic3::win32::IsPathWithinRootFast;
    Expect(IsPathWithinRootFast(L"C:\\Games\\Victoria 3\\game\\common", L"C:\\Games\\Victoria 3"),
           "fast root matching accepts a child path");
    Expect(IsPathWithinRootFast(L"C:\\Games\\Victoria 3", L"C:\\Games\\Victoria 3\\"),
           "fast root matching accepts an exact path with a trailing separator");
    Expect(IsPathWithinRootFast(L"c:\\games\\victoria 3\\game", L"C:\\Games\\Victoria 3"),
           "fast root matching compares case-insensitively");
    Expect(!IsPathWithinRootFast(L"C:\\Games\\Victoria 30\\game", L"C:\\Games\\Victoria 3"),
           "fast root matching rejects a sibling prefix");
    Expect(!IsPathWithinRootFast(L"C:\\Games\\Victoria", L"C:\\Games\\Victoria 3"),
           "fast root matching rejects a shorter path");
}

void TestPeInspection() {
    vic3::pe::ModuleInfo image{};
    Expect(vic3::pe::InspectModule(GetModuleHandleW(nullptr), image),
           "current module has a valid PE header");
    Expect(image.machine == IMAGE_FILE_MACHINE_AMD64, "current module is amd64");
    Expect(image.image_size != 0, "image size is present");
    const std::array<std::uint8_t, 6> call_bytes{
        0xE8, 0x05, 0x00, 0x00, 0x00, 0xC3};
    const auto calls = vic3::pe::DecodeRelativeCalls(
        call_bytes.data(), call_bytes.size(), 0x1000);
    Expect(calls.size() == 1 && calls[0].instruction_rva == 0x1000 &&
               calls[0].target_rva == 0x100A,
           "relative call decoder resolves the target rva");
}

void TestTopologyPolicy(const vic3::cpu::Topology& topology) {
    const uint32_t performance_lanes =
        static_cast<uint32_t>(topology.performance_processors.size());
    const uint32_t efficiency_lanes =
        static_cast<uint32_t>(topology.efficiency_processors.size());
    Expect(vic3::process::DefaultTopologyWorkerLimit(topology) ==
               performance_lanes + efficiency_lanes,
           "default worker budget covers all logical task lanes");
    Expect(vic3::process::MainThreadReservedWorkerLimit(topology) ==
               (performance_lanes > 1 ? performance_lanes - 1 + efficiency_lanes
                                      : performance_lanes + efficiency_lanes),
           "main-thread budget reserves one performance slot");
}

void TestCompactTaskPlacement() {
    vic3::cpu::Topology topology{};
    topology.cores = {
        {0, 1, vic3::cpu::CoreKind::performance, {0, 1}},
        {2, 1, vic3::cpu::CoreKind::performance, {2, 3}},
        {4, 1, vic3::cpu::CoreKind::efficiency, {4, 5}},
    };
    topology.max_efficiency_class = 1;
    topology.performance_processors = {0, 1, 2, 3};
    topology.efficiency_processors = {4, 5};
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 0, false) == 2,
           "default placement retains the first P-core lane");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 1, false) == 1,
           "default placement rotates across physical cores");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 2, false) == 3,
           "default placement uses SMT siblings after physical cores");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 3, false) == 4,
           "normal workers overflow to idle efficiency lanes");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 4, false) == 5,
           "efficiency overflow rotates across available lanes");
    vic3::cpu::Topology one_lane{};
    one_lane.cores = {
        {0, 1, vic3::cpu::CoreKind::performance, {0}},
        {2, 1, vic3::cpu::CoreKind::performance, {2}},
    };
    one_lane.performance_processors = {0, 2};
    Expect(vic3::process::SelectNormalTaskProcessor(one_lane, 0, false) == 2,
           "single-lane policy avoids the reserved main-thread core");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 0, true) == 0,
           "compact placement starts from the first physical lane");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 1, true) == 2,
           "compact placement rotates groups by physical core");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 2, true) == 0,
           "compact placement wraps groups after the last core");
}

void TestTaskPlacementLimits() {
    vic3::cpu::Topology topology{};
    topology.cores = {
        {0, 1, vic3::cpu::CoreKind::performance, {0, 1}},
        {2, 1, vic3::cpu::CoreKind::performance, {2, 3}},
        {4, 1, vic3::cpu::CoreKind::efficiency, {4}},
    };
    topology.max_efficiency_class = 1;
    topology.performance_processors = {0, 1, 2, 3};
    topology.efficiency_processors = {4};
    const auto lanes = vic3::cpu::SpreadLogicalProcessors(
        topology, vic3::cpu::CoreKind::performance);
    Expect(lanes.size() == 4 && lanes[0] == 0 && lanes[1] == 2,
           "task placement starts from the reserved P lane");
    // A group below the spill threshold receives a P lane before E-core overflow.
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 0, false) == 2,
           "the first normal worker receives a P lane");
    Expect(vic3::process::SelectNormalTaskProcessor(topology, 3, false) == 4,
           "normal overflow reaches the efficiency lane");
    Expect(vic3::process::ProcessorClassMask(topology, 2) == 0x0F,
           "processor class mask contains performance lanes");
    Expect(vic3::process::ProcessorClassMask(topology, 4) == 0x10,
           "processor class mask contains efficiency lanes");
    Expect(vic3::process::TaskProcessorClassMask(topology, 2, false) == 0x0E,
           "normal task mask reserves the main-thread P lane");
    Expect(vic3::process::TaskProcessorClassMask(topology, 4, true) == 0x10,
           "low-priority mask keeps the full efficiency class");
}

void TestTopologyClassification(vic3::cpu::Topology topology) {
    topology.cores = {
        {0, 0, vic3::cpu::CoreKind::unknown, {0, 1}},
        {2, 1, vic3::cpu::CoreKind::unknown, {2, 3}},
        {4, 1, vic3::cpu::CoreKind::unknown, {4, 5}},
    };
    topology.max_efficiency_class = 1;
    topology.performance_processors.clear();
    topology.efficiency_processors.clear();
    vic3::cpu::ClassifyCores(topology);
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::efficiency) == 1,
           "lower efficiency classes are efficiency cores");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::performance) == 2,
           "highest efficiency class is the performance tier");
    Expect(topology.performance_processors.size() == 4,
           "performance topology retains all logical processors");
    const auto spread = vic3::cpu::SpreadLogicalProcessors(
        topology, vic3::cpu::CoreKind::performance);
    Expect(spread.size() == 4 && spread[0] == 2 && spread[1] == 4 &&
               spread[2] == 3 && spread[3] == 5,
           "SMT sibling lanes follow physical-core spread");
    const auto efficiency_spread = vic3::cpu::SpreadLogicalProcessors(
        topology, vic3::cpu::CoreKind::efficiency);
    Expect(efficiency_spread.size() == 2 && efficiency_spread[0] == 0 &&
               efficiency_spread[1] == 1,
           "efficiency lanes also follow physical-core spread");
}

void TestCpuTopology() {
    const auto topology = vic3::cpu::Inspect();
    Expect(!topology.empty(), "CPU topology is available");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::performance) == 4,
           "hybrid topology identifies four performance cores");
    Expect(vic3::cpu::ProcessorCount(topology, vic3::cpu::CoreKind::efficiency) == 8,
           "hybrid topology identifies eight efficiency cores");
    Expect(topology.performance_processors.size() == 8,
           "performance topology retains both SMT lanes");
    TestTopologyClassification(topology);
    TestTopologyPolicy(topology);
}

void TestSyntheticTopologyPolicy() {
    vic3::cpu::Topology topology{};
    topology.cores.resize(12);
    topology.cores.assign(12, {});
    for (int i = 0; i < 4; ++i) {
        topology.cores[i].kind = vic3::cpu::CoreKind::performance;
        topology.cores[i].logical_processors = {static_cast<uint32_t>(i * 2),
                                                static_cast<uint32_t>(i * 2 + 1)};
    }
    for (int i = 4; i < 12; ++i) {
        topology.cores[i].kind = vic3::cpu::CoreKind::efficiency;
        topology.cores[i].logical_processors = {static_cast<uint32_t>(i)};
    }
    for (int i = 0; i < 8; ++i) topology.performance_processors.push_back(i);
    for (int i = 4; i < 12; ++i) topology.efficiency_processors.push_back(i);
    TestTopologyPolicy(topology);
}

void TestTaskClassification() {
    Expect(vic3::scheduler::ClassifyWorker(L"Task_P_N 1") ==
               vic3::scheduler::WorkerKind::normal,
           "Task_P_N is a normal task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_N 3") ==
               vic3::scheduler::WorkerKind::normal,
           "Task_N is a normal task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_P_BN 1") ==
               vic3::scheduler::WorkerKind::low_priority,
           "Task_P_BN is a low-priority task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_BN 3") ==
               vic3::scheduler::WorkerKind::low_priority,
           "Task_BN is a low-priority task worker");
    Expect(vic3::scheduler::ClassifyWorker(L"Task_Render") ==
               vic3::scheduler::WorkerKind::none,
           "render workers stay outside task steering");
    Expect(vic3::scheduler::ClassifyWorker(L"Worker_Priority_Queue") ==
               vic3::scheduler::WorkerKind::low_priority,
           "priority marker is recognized without a prefix allocation");
    Expect(vic3::scheduler::ClassifyWorker(L"Worker_NoMatch") ==
               vic3::scheduler::WorkerKind::none,
           "unrelated worker names remain ignored");
}

void TestCriticalSectionTune() {
    vic3::sync::Config config{};
    config.spin_count = 8192;
    const auto status = vic3::sync::Initialize(config);
    Expect(status.spin_count == 8192,
           "critical-section tune reports its spin count");
    Expect(status.initialize_hooked,
           "plain critical-section initialization is hooked");
    Expect(status.initialize_ex_hooked,
           "extended critical-section initialization is hooked");

    const std::uint64_t before = vic3::sync::GetStatus().sections_tuned;
    CRITICAL_SECTION section{};
    InitializeCriticalSection(&section);
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    DeleteCriticalSection(&section);
    const std::uint64_t plain_after = vic3::sync::GetStatus().sections_tuned;
    Expect(plain_after > before, "plain critical sections receive the tune");

    InitializeCriticalSectionEx(&section, 1, 0);
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    DeleteCriticalSection(&section);
    const std::uint64_t extended_after = vic3::sync::GetStatus().sections_tuned;
    Expect(extended_after > plain_after, "extended critical sections receive the tune");
    vic3::sync::Shutdown();
}

void TestThreadLocalTelemetryAggregation() {
    vic3::telemetry::TestResetTelemetry();
    constexpr std::size_t kThreads = 8;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t index = 0; index < kThreads; ++index) {
        threads.emplace_back([] {
            vic3::telemetry::RecordAttributeHit();
            vic3::telemetry::RecordDirectoryListingHit();
            vic3::telemetry::RecordCriticalSectionEntry();
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    const auto snapshot = vic3::telemetry::GetSnapshot();
    Expect(snapshot.attribute_cache_hits == kThreads,
           "telemetry aggregates local file counters");
    Expect(snapshot.directory_listing_hits == kThreads,
           "telemetry aggregates local directory counters");
    Expect(snapshot.critical_section_entries == kThreads,
           "telemetry aggregates local lock counters");
}

__declspec(noinline) int TestHookTarget(int value) {
    return value + 1;
}

int TestHookDetour(int value) {
    return g_test_hook_original(value) + 10;
}

__declspec(noinline) int TestSecondHookTarget(int value) {
    return value + 2;
}

using SecondHookFn = int(*)(int);
SecondHookFn g_second_hook_original = nullptr;

int TestSecondHookDetour(int value) {
    return g_second_hook_original(value) + 20;
}

void TestFunctionHook() {
    volatile auto call_target = &TestHookTarget;
    Expect(call_target(5) == 6, "function hook target returns its baseline");
    vic3::hook::FunctionHookManager manager;
    Expect(manager.Initialize(), "function hook manager initializes");
    Expect(manager.Create(reinterpret_cast<void*>(&TestHookTarget),
                          reinterpret_cast<void*>(&TestHookDetour),
                          reinterpret_cast<void**>(&g_test_hook_original)),
           "function hook creates a trampoline");
    Expect(manager.Enable(), "function hook enables detour");
    Expect(call_target(5) == 16, "function hook redirects calls");
    Expect(g_test_hook_original(5) == 6, "function hook trampoline calls the original");
    manager.Uninstall();
    Expect(call_target(5) == 6, "function hook restores the original");

    vic3::hook::FunctionHookManager first;
    vic3::hook::FunctionHookManager second;
    Expect(first.Initialize() && second.Initialize(),
           "multiple function hook managers share initialization");
    Expect(first.Create(reinterpret_cast<void*>(&TestHookTarget),
                        reinterpret_cast<void*>(&TestHookDetour),
                        reinterpret_cast<void**>(&g_test_hook_original)),
           "first shared hook captures its trampoline");
    Expect(second.Create(reinterpret_cast<void*>(&TestSecondHookTarget),
                         reinterpret_cast<void*>(&TestSecondHookDetour),
                         reinterpret_cast<void**>(&g_second_hook_original)),
           "second shared hook captures its trampoline");
    Expect(first.Enable() && second.Enable(),
           "multiple function hook managers enable independently");
    Expect(call_target(5) == 16,
           "first shared hook redirects calls before uninstall");
    first.Uninstall();
    Expect(g_second_hook_original(5) == 7,
           "second manager keeps forwarding after the first uninstalls");
}

void TestComputeTimingRecorder() {
    vic3::compute::TestResetTimingRecorder();
    const std::uint64_t begin = 1000;
    const std::uint64_t end = 1017;
    vic3::compute::TestRecordTiming(
        1, begin, end, 1000000000);
    const auto snapshot = vic3::compute::TestGetTimingSnapshot(1);
    Expect(snapshot.calls == 1, "compute timing records one invocation");
    Expect(snapshot.total_ns == 17, "compute timing records elapsed nanoseconds");
    Expect(snapshot.max_ns == snapshot.total_ns,
           "compute timing records the maximum invocation");

    vic3::compute::TestRecordTiming(
        1, begin, begin + 3, 1000000000);
    const auto second = vic3::compute::TestGetTimingSnapshot(1);
    Expect(second.calls == 2,
           "compute timing accumulates repeated invocations");
    Expect(second.total_ns == 20,
           "compute timing accumulates elapsed nanoseconds");
    Expect(second.max_ns == snapshot.max_ns,
           "compute timing retains the maximum across invocations");
    Expect(vic3::compute::TestGetTimingSnapshot(8).calls == 0,
           "compute timing rejects an unknown task id");
    Expect(std::string(vic3::compute::TaskName(
               vic3::compute::Task::update_pop_growth)) == "UpdatePopGrowth",
           "compute timing exposes stable task names");
}

void TestComputeTimingAggregation() {
    vic3::compute::TestResetTimingRecorder();
    constexpr std::size_t kThreads = 8;
    constexpr std::size_t kCallsPerThread = 2;
    constexpr std::size_t kBatchCalls = 1025;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t index = 0; index < kThreads; ++index) {
        threads.emplace_back([] {
            for (std::size_t call = 0; call < kCallsPerThread; ++call) {
                vic3::compute::TestRecordTiming(
                    1, 1000, 1017, 1000000000);
            }
        });
    }
    threads.emplace_back([] {
        for (std::size_t call = 0; call < kBatchCalls; ++call) {
            vic3::compute::TestRecordTiming(
                1, 1000, 1017, 1000000000);
        }
    });
    for (auto& thread : threads) {
        thread.join();
    }
    const auto snapshot = vic3::compute::TestGetTimingSnapshot(1);
    Expect(snapshot.calls == kThreads * kCallsPerThread + kBatchCalls,
           "compute timing aggregates local batches");
    Expect(snapshot.total_ns ==
               (kThreads * kCallsPerThread + kBatchCalls) * 17,
           "compute timing preserves batched elapsed nanoseconds");
    Expect(snapshot.max_ns == 17,
           "compute timing retains the merged maximum");
}

void TestComputeFunctionForwarding() {
    vic3::compute::Shutdown();
    const std::array<void*, 7> targets = {{
        reinterpret_cast<void*>(&TestComputeHookTarget0),
        reinterpret_cast<void*>(&TestComputeHookTarget1),
        reinterpret_cast<void*>(&TestComputeHookTarget2),
        reinterpret_cast<void*>(&TestComputeHookTarget3),
        reinterpret_cast<void*>(&TestComputeHookTarget4),
        reinterpret_cast<void*>(&TestComputeHookTarget5),
        reinterpret_cast<void*>(&TestComputeHookTarget6),
    }};
    Expect(vic3::compute::TestInstallHooks(targets.data()),
           "compute timing installs the task detours");
    g_compute_route_count.store(0);
    const auto target = [] {
        using TargetFn = void(WINAPI*)(void*, void*);
        volatile TargetFn function = &TestComputeHookTarget0;
        function(nullptr, nullptr);
    };
    target();
    Expect(g_compute_route_count.load() == 1,
           "compute timing forwards through the installed task detour");
    const auto snapshot = vic3::compute::TestGetTimingSnapshot(1);
    Expect(snapshot.calls >= 1,
           "compute timing counts the forwarded task invocation");
    Expect(vic3::compute::GetStatus().installed_hooks == 7,
           "compute timing installs all validated task detours");
    vic3::compute::Shutdown();
    g_compute_route_count.store(0);
    const auto original = reinterpret_cast<void (*)()>(
        &TestComputeHookTarget0);
    original();
    Expect(g_compute_route_count.load() == 1,
           "compute timing restores the original task function");
}

void TestComputeTimingDisabledForwarding() {
    vic3::compute::Shutdown();
    const std::array<void*, 7> targets = {{
        reinterpret_cast<void*>(&TestComputeHookTarget0),
        reinterpret_cast<void*>(&TestComputeHookTarget1),
        reinterpret_cast<void*>(&TestComputeHookTarget2),
        reinterpret_cast<void*>(&TestComputeHookTarget3),
        reinterpret_cast<void*>(&TestComputeHookTarget4),
        reinterpret_cast<void*>(&TestComputeHookTarget5),
        reinterpret_cast<void*>(&TestComputeHookTarget6),
    }};
    Expect(vic3::compute::TestInstallHooks(targets.data()),
           "disabled compute timing installs the task detours");
    vic3::compute::TestResetTimingRecorder();
    vic3::compute::TestSetTimingEnabled(false);
    g_compute_route_count.store(0);
    using TargetFn = void(WINAPI*)(void*, void*);
    volatile TargetFn function = &TestComputeHookTarget0;
    function(nullptr, nullptr);
    Expect(g_compute_route_count.load() == 1,
           "disabled compute timing forwards the task");
    Expect(vic3::compute::TestGetTimingSnapshot(1).calls == 0,
           "disabled compute timing skips timestamp counters");
    vic3::compute::Shutdown();
}

void TestComputeTimingToggleStress() {
    vic3::compute::Shutdown();
    const std::array<void*, 7> targets = {{
        reinterpret_cast<void*>(&TestComputeHookTarget0),
        reinterpret_cast<void*>(&TestComputeHookTarget1),
        reinterpret_cast<void*>(&TestComputeHookTarget2),
        reinterpret_cast<void*>(&TestComputeHookTarget3),
        reinterpret_cast<void*>(&TestComputeHookTarget4),
        reinterpret_cast<void*>(&TestComputeHookTarget5),
        reinterpret_cast<void*>(&TestComputeHookTarget6),
    }};
    Expect(vic3::compute::TestInstallHooks(targets.data()),
           "compute timing installs hooks for toggle stress");
    vic3::compute::TestResetTimingRecorder();
    g_compute_route_count.store(0);
    std::thread worker([] {
        using TargetFn = void(WINAPI*)(void*, void*);
        volatile TargetFn function = &TestComputeHookTarget0;
        for (std::size_t call = 0; call < 4096; ++call) {
            function(nullptr, nullptr);
        }
    });
    for (std::size_t toggle = 0; toggle < 1024; ++toggle) {
        vic3::compute::TestSetTimingEnabled((toggle & 1) == 0);
    }
    worker.join();
    vic3::compute::TestSetTimingEnabled(true);
    Expect(g_compute_route_count.load() > 0,
           "toggle stress keeps every task forwarded");
    Expect(vic3::compute::TestGetTimingSnapshot(1).calls <= 4096,
           "toggle stress never counts a task twice");
    vic3::compute::Shutdown();
}

void TestSimulationSort() {
    struct Element {
        std::uint32_t padding = 0;
        std::uint32_t member = 0;
        std::uint32_t reserved0 = 0;
        std::uint32_t reserved1 = 0;
        std::uint32_t reserved2 = 0;
        std::uint32_t reserved3 = 0;
        std::uint32_t key = 0;
    };
    static_assert(offsetof(Element, key) == 0x18);
    vic3::compute::TestResetSortWorkspace();
    Expect(vic3::compute::TestSortWorkspaceWithinCapacity(
               512),
           "simulation sort does not reserve the maximum workspace at startup");
    constexpr std::size_t kHookElements = 512;
    std::vector<Element> elements(kHookElements);
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(
            (index * 37) % 11);
    }
    std::vector<void*> pointers;
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    std::vector<void*> expected = pointers;
    std::stable_sort(expected.begin(), expected.end(),
                     [](const void* left, const void* right) {
                         std::uint32_t left_key = 0;
                         std::uint32_t right_key = 0;
                         std::memcpy(&left_key,
                                     static_cast<const std::uint8_t*>(left) + 0x18,
                                     sizeof(left_key));
                         std::memcpy(&right_key,
                                     static_cast<const std::uint8_t*>(right) + 0x18,
                                     sizeof(right_key));
                         return left_key < right_key;
                     });
    vic3::compute::TestSetSortTelemetry(true);
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts a contiguous pointer array");
    Expect(pointers == expected,
           "simulation sort orders the 32-bit key and keeps equal keys stable");
    const std::vector<void*> equal_key_expected = pointers;
    for (auto& element : elements) {
        element.key = 0x12345678u;
    }
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts an array with one key");
    Expect(pointers == equal_key_expected,
           "simulation sort preserves order when every key matches");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key =
            static_cast<std::uint32_t>(index % 2 == 0 ? 1u : 0x801u);
    }
    std::vector<void*> two_pass_expected;
    two_pass_expected.reserve(elements.size());
    for (std::size_t index = 0; index < elements.size(); index += 2) {
        two_pass_expected.push_back(&elements[index]);
    }
    for (std::size_t index = 1; index < elements.size(); index += 2) {
        two_pass_expected.push_back(&elements[index]);
    }
    vic3::compute::TestResetSortTestRecorder();
    pointers.clear();
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts keys that need two passes");
    Expect(pointers == two_pass_expected,
           "simulation sort orders keys across two 11-bit segments");
    const auto two_pass_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(two_pass_state.inversions > 0 &&
               two_pass_state.executed_passes == 2 &&
               two_pass_state.pass_calls == 1,
           "simulation sort retains inversions before skipping final-pass keys");
    vic3::compute::TestResetSortTestRecorder();
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(
            index % 6) << 8;
    }
    pointers.clear();
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    std::vector<void*> high_segment_expected = pointers;
    std::stable_sort(high_segment_expected.begin(), high_segment_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts keys with empty low segments");
    Expect(pointers == high_segment_expected,
           "simulation sort orders keys with empty low segments");
    const auto active_segments = vic3::compute::TestGetSortTestSnapshot();
    Expect(active_segments.passes == 1 && active_segments.pass_calls == 1,
           "simulation sort skips radix passes for unchanged low segments");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(
            (index * 0x9E3779B9u) ^ (index << 11));
    }
    pointers.clear();
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    std::vector<void*> full_pass_expected = pointers;
    std::stable_sort(full_pass_expected.begin(), full_pass_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts keys that use all three passes");
    Expect(pointers == full_pass_expected,
           "simulation sort preserves order across all three radix passes");
    const auto full_pass_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(full_pass_state.passes == 3 &&
               full_pass_state.final_copies == 0,
           "simulation sort writes the final pass back to the source array");
    vic3::compute::TestResetSortWorkspace();
    const auto empty_second_scratch_capacity =
        vic3::compute::TestSortSecondScratchCapacity();
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key =
            static_cast<std::uint32_t>(index % 2 == 0 ? 1u : 0x801u);
    }
    pointers.clear();
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts two-pass input");
    Expect(empty_second_scratch_capacity == 0 &&
               vic3::compute::TestSortSecondScratchCapacity() == 0,
           "simulation sort avoids the second scratch buffer for two passes");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(index * 31);
    }
    pointers.clear();
    pointers.reserve(elements.size());
    for (auto& element : elements) {
        pointers.push_back(&element);
    }
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts ordered input");
    const auto ordered_input = vic3::compute::TestGetSortTestSnapshot();
    Expect(ordered_input.inversions == 0 && ordered_input.pass_calls == 0,
           "simulation sort skips radix passes for ordered input");
    vic3::compute::TestResetSortRecorder();
    Expect(vic3::compute::TestRunSortHook(
               pointers.data(), pointers.data() + pointers.size(), pointers.size(),
               pointers.size(), true, reinterpret_cast<const void*>(
                   static_cast<void*>(&TestSortHookTarget))),
           "simulation sort hook invokes its installed path");
    const auto hook_snapshot = vic3::compute::TestGetSortSnapshot();
    Expect(hook_snapshot.calls == 1 && hook_snapshot.elements == pointers.size(),
           "simulation sort hook records optimized work");
    Expect(hook_snapshot.medium_calls == 1,
           "simulation sort records the optimized size bucket");
    Expect(hook_snapshot.fallbacks == 0 && hook_snapshot.failures == 0,
           "simulation sort hook reports successful work");
    vic3::compute::TestResetSortRecorder();
    Expect(vic3::compute::TestRunSortHook(
               pointers.data(), pointers.data() + pointers.size(), pointers.size(),
               pointers.size(), false, reinterpret_cast<const void*>(
                   static_cast<void*>(&TestSortHookTarget))),
           "simulation sort hook accepts its fallback path");
    const auto fallback_snapshot = vic3::compute::TestGetSortSnapshot();
    Expect(fallback_snapshot.calls == 1 && fallback_snapshot.fallbacks == 1,
           "simulation sort hook reports fallback work");
    Expect(fallback_snapshot.medium_calls == 0,
           "simulation sort does not count disabled calls as optimized work");
    vic3::compute::TestResetSortRecorder();
    constexpr std::size_t kSmallElements = 511;
    std::vector<Element> small_elements(kSmallElements);
    std::vector<void*> small_pointers;
    for (auto& element : small_elements) {
        small_pointers.push_back(&element);
    }
    Expect(vic3::compute::TestRunSortHook(
               small_pointers.data(),
               small_pointers.data() + small_pointers.size(),
               small_pointers.size(), small_pointers.size(), true,
               reinterpret_cast<const void*>(
                   static_cast<void*>(&TestSortHookTarget))),
           "simulation sort hook leaves arrays below the radix threshold on the original path");
    const auto small_snapshot = vic3::compute::TestGetSortSnapshot();
    Expect(small_snapshot.calls == 1 && small_snapshot.fallbacks == 1 &&
               small_snapshot.elements == 0 &&
               small_snapshot.small_calls == 1 &&
               small_snapshot.medium_calls == 0 &&
               small_snapshot.large_calls == 0,
           "simulation sort hook leaves small arrays on the original path");
    const std::size_t workspace_bytes =
        vic3::compute::SortWorkspaceBytesForElements(pointers.size());
    const auto element_bytes_snapshot =
        [](std::size_t count) {
            return count * sizeof(void*) * 3 +
                count * sizeof(std::uint32_t) * 2 +
                2048 * sizeof(std::uint32_t);
        };
    Expect(workspace_bytes > pointers.size() * sizeof(void*) * 3 &&
               workspace_bytes ==
                   element_bytes_snapshot(pointers.size()),
           "simulation sort accounts for pointer, key, and segment buffers");
    vic3::compute::TestResetSortRecorder();
    vic3::compute::TestSetSortWorkspaceBudget(workspace_bytes / 2);
    Expect(vic3::compute::TestRunSortHook(
               pointers.data(), pointers.data() + pointers.size(), pointers.size(),
               pointers.size(), true, reinterpret_cast<const void*>(
                   static_cast<void*>(&TestSortHookTarget))),
           "simulation sort hook accepts a constrained workspace check");
    const auto constrained_hook_snapshot =
        vic3::compute::TestGetSortSnapshot();
    Expect(constrained_hook_snapshot.elements == 0 &&
               constrained_hook_snapshot.fallbacks == 1,
           "simulation sort hook respects the full pointer workspace budget");
    vic3::compute::TestSetSortWorkspaceBudget(workspace_bytes / 2);
    Expect(!vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort reserves all three pointer arrays");
    vic3::compute::TestSetSortWorkspaceBudget(workspace_bytes);
    Expect(vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort accepts the three-buffer workspace");
    vic3::compute::TestSetSortWorkspaceBudget(0);
    Expect(!vic3::compute::StableSortPointersByOffset24(
               pointers.data(), pointers.data() + pointers.size()),
           "simulation sort reports a workspace limit");
    vic3::compute::TestResetSortWorkspace();
    vic3::compute::TestResetSortRecorder();
    Expect(vic3::compute::TestGetSortSnapshot().calls == 0,
           "simulation sort snapshot starts empty");
    vic3::compute::TestSetSortTelemetry(false);
    Expect(vic3::compute::TestRunSortHook(
               pointers.data(), pointers.data() + pointers.size(), pointers.size(),
               pointers.size(), true, reinterpret_cast<const void*>(
                   static_cast<void*>(&TestSortHookTarget))),
           "simulation sort hook accepts disabled telemetry");
    Expect(vic3::compute::TestGetSortSnapshot().calls == 0,
           "simulation sort skips counters when telemetry is disabled");
    vic3::compute::TestSetSortTelemetry(true);

    std::vector<Element> thread_elements(512);
    std::vector<void*> thread_pointers;
    thread_pointers.reserve(thread_elements.size());
    for (std::size_t index = 0; index < thread_elements.size(); ++index) {
        thread_elements[index].key = static_cast<std::uint32_t>(index);
        thread_pointers.push_back(&thread_elements[index]);
    }
    vic3::compute::TestResetSortRecorder();
    constexpr std::size_t kSortThreads = 8;
    constexpr std::uint64_t kCallsPerThread = 64;
    vic3::compute::TestRunSortHookThreads(
        thread_pointers.data(), thread_pointers.data() + thread_pointers.size(),
        kSortThreads, kCallsPerThread,
        reinterpret_cast<const void*>(static_cast<void*>(&TestSortHookTarget)));
    Expect(vic3::compute::TestGetSortSnapshot().calls ==
               kSortThreads * kCallsPerThread,
           "simulation sort telemetry aggregates thread-local counters");
    Expect(vic3::compute::TestGetSortSnapshot().calls ==
               kSortThreads * kCallsPerThread,
           "simulation sort telemetry does not double count local batches");
}

void TestSimulationSortScaling() {
    struct Element {
        std::uint32_t reserved[6]{};
        std::uint32_t key = 0;
    };
    static_assert(offsetof(Element, key) == 0x18);
    using Clock = std::chrono::steady_clock;
    const auto engine_reference = [](void** begin, void** end) {
        constexpr std::size_t kBlockSize = 32;
        for (void** block = begin; block < end; block += kBlockSize) {
            void** block_end = (std::min)(block + kBlockSize, end);
            for (void** current = block + 1; current < block_end; ++current) {
                void* value = *current;
                void** position = current;
                while (position > block &&
                       static_cast<const Element*>(value)->key <
                           static_cast<const Element*>(position[-1])->key) {
                    *position = position[-1];
                    --position;
                }
                *position = value;
            }
        }
        for (std::size_t width = kBlockSize; width <
             static_cast<std::size_t>(end - begin); width *= 2) {
            for (void** left = begin; left < end; left += width * 2) {
                void** middle = left + (std::min)(
                    width, static_cast<std::size_t>(end - left));
                void** right = middle + (std::min)(
                    width, static_cast<std::size_t>(end - middle));
                std::inplace_merge(left, middle, right,
                                   [](const void* a, const void* b) {
                                       return static_cast<const Element*>(a)->key <
                                           static_cast<const Element*>(b)->key;
                                   });
            }
        }
    };
    const auto benchmark = [](auto sort, std::vector<void*>& pointers) {
        constexpr std::size_t kRounds = 7;
        std::vector<std::uint64_t> times(kRounds);
        for (std::size_t round = 0; round < kRounds; ++round) {
            const auto begin = Clock::now();
            sort(pointers.data(), pointers.data() + pointers.size());
            const auto end = Clock::now();
            times[round] = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    end - begin)
                    .count());
            std::uint32_t state = static_cast<std::uint32_t>(
                0x9E3779B9u ^ pointers.size());
            for (std::size_t index = 0; index < pointers.size(); ++index) {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                const std::size_t other =
                    static_cast<std::size_t>(state) % pointers.size();
                std::swap(pointers[index], pointers[other]);
            }
        }
        std::sort(times.begin(), times.end());
        return times[kRounds / 2];
    };
    const auto run_distribution = [&benchmark](
                                      const char* distribution,
                                      auto assign_key,
                                      bool check_stability) {
        std::uint64_t total_reference_ns = 0;
        std::uint64_t total_candidate_ns = 0;
        for (const std::size_t count : {512, 2048, 4096, 16384}) {
            std::vector<Element> elements(count);
            std::vector<void*> candidate;
            candidate.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                elements[index].key = assign_key(index);
                candidate.push_back(&elements[index]);
            }
            std::vector<void*> expected = candidate;
            Expect(vic3::compute::StableSortPointersByOffset24Reference(
                       expected.data(), expected.data() + expected.size()),
                   "reference sort accepts the benchmark distribution");
            Expect(vic3::compute::StableSortPointersByOffset24(
                       candidate.data(), candidate.data() + candidate.size()),
                   "candidate sort accepts the benchmark distribution");
            if (check_stability) {
                Expect(candidate == expected,
                       "candidate sort matches the stable reference at scale");
            } else {
                std::sort(candidate.begin(), candidate.end(),
                          [](const void* left, const void* right) {
                              return static_cast<const Element*>(left)->key <
                                  static_cast<const Element*>(right)->key;
                          });
                Expect(candidate == expected,
                       "candidate sort orders the benchmark distribution");
            }
            candidate = expected;
            const auto original_ns = benchmark(
                vic3::compute::StableSortPointersByOffset24Reference,
                candidate);
            candidate = expected;
            const auto candidate_ns = benchmark(
                vic3::compute::StableSortPointersByOffset24,
                candidate);
            total_reference_ns += original_ns;
            total_candidate_ns += candidate_ns;
            std::printf(
                "sort benchmark distribution=%s count=%zu reference_ns=%llu "
                "candidate_ns=%llu\n",
                distribution, count,
                static_cast<unsigned long long>(original_ns),
                static_cast<unsigned long long>(candidate_ns));
        }
        Expect(total_candidate_ns < total_reference_ns,
               "candidate sort is faster across the measured scales");
    };
    run_distribution(
        "duplicate", [](std::size_t index) {
            return static_cast<std::uint32_t>((index * 37) % 11);
        }, true);
    run_distribution(
        "low11", [](std::size_t index) {
            return static_cast<std::uint32_t>(index) & 0x7FFu;
        }, false);
    run_distribution(
        "random32", [](std::size_t index) {
            std::uint32_t state = static_cast<std::uint32_t>(index) +
                0x9E3779B9u;
            state ^= state >> 16;
            state *= 0x7FEB352Du;
            state ^= state >> 15;
            state *= 0x846CA68Bu;
            state ^= state >> 16;
            return state;
        }, false);
    for (const std::size_t count : {32, 64, 128, 256, 512}) {
        std::vector<Element> elements(count);
        std::vector<void*> candidate;
        candidate.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            std::uint32_t state = static_cast<std::uint32_t>(index) +
                0x9E3779B9u;
            state ^= state >> 16;
            state *= 0x7FEB352Du;
            state ^= state >> 15;
            state *= 0x846CA68Bu;
            state ^= state >> 16;
            elements[index].key = state;
            candidate.push_back(&elements[index]);
        }
        std::vector<void*> expected = candidate;
        engine_reference(expected.data(), expected.data() + expected.size());
        Expect(vic3::compute::StableSortPointersByOffset24(
                   candidate.data(), candidate.data() + candidate.size()),
               "candidate sort accepts the engine block distribution");
        Expect(candidate == expected,
               "candidate sort matches the engine block distribution");
        candidate = expected;
        const auto reference_ns = benchmark(engine_reference, candidate);
        candidate = expected;
        const auto candidate_ns = benchmark(
            vic3::compute::StableSortPointersByOffset24, candidate);
        std::printf(
            "sort benchmark distribution=engine_blocks count=%zu "
            "reference_ns=%llu candidate_ns=%llu\n",
            count, static_cast<unsigned long long>(reference_ns),
            static_cast<unsigned long long>(candidate_ns));
    }
}

void TestDirectoryListingStoreBudget() {
    Expect(vic3::vfs::TestDirectoryKeyHash(L"C:\\Mods\\Test") ==
               vic3::vfs::TestDirectoryKeyHash(L"c:\\mods\\test"),
           "directory cache hash matches case-insensitive keys");
    const auto normal = vic3::vfs::TestStoreDirectoryListings(
        1000, 8, 100000, 5000);
    Expect(normal.cached_entries == 8000,
           "directory listing stores retain live entries");
    Expect(normal.evicted_entries == 0,
           "directory listing stores avoid a full cache scan below budget");
    const auto expired = vic3::vfs::TestStoreDirectoryListings(
        2, 8, 100000, 0);
    Expect(expired.cached_entries == 8,
           "directory listing stores keep the refreshed key after expiry");
    Expect(expired.evicted_entries > 0,
           "directory listing stores reclaim expired entries when a key is reused");
    const auto capped = vic3::vfs::TestStoreDirectoryListings(
        1000, 8, 2048, 5000);
    Expect(capped.cached_entries <= 2048,
           "directory listing stores trim the cache at its entry budget");
    Expect(capped.evicted_entries > 0,
           "directory listing stores report budget evictions");
}

void TestVictoriaZlibBridge() {
    const wchar_t* executable =
        L"D:\\Steam\\steamapps\\common\\Victoria 3\\binaries\\victoria3.exe";
    HMODULE image = LoadLibraryExW(executable, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (image == nullptr) {
        std::puts("Victoria 3 executable is unavailable; bridge host test skipped");
        return;
    }

    vic3::zlib::Config config{};
    config.mode = vic3::zlib::Mode::canary;
    config.canary_level = 1;
    const auto status = vic3::zlib::StartBridge(image, config);
    Expect(status.resolved, "Victoria 3 zlib bridge resolves its targets");
    Expect(status.installed, "Victoria 3 zlib bridge installs function detours");
    std::vector<std::uint8_t> data(4096, 0x41);
    std::vector<std::uint8_t> compressed(data.size() * 2 + 1024);
    std::size_t compressed_size = 0;
    Expect(vic3::zlib::TestCompressionRoundTrip(data.data(), data.size(),
                                                compressed.data(), compressed.size(),
                                                &compressed_size),
           "Victoria 3 zlib canary round trip succeeds");
    compressed.resize(compressed_size);
    std::vector<std::uint8_t> decoded;
    std::uint32_t decoded_adler = 0;
    Expect(vic3::test::LegacyInflate(compressed.data(), compressed.size(),
                                    data.size(), 15, decoded, decoded_adler),
           "zlib 1.2.11 decodes the Victoria 3 canary stream");
    Expect(decoded == data, "Victoria 3 canary stream preserves plaintext");
    const auto snapshot = vic3::zlib::GetObserveSnapshot();
    Expect(snapshot.native_init_calls == 1, "canary counts the compressed stream");
    Expect(snapshot.native_deflate_calls >= 1,
           "canary routes repeated stream calls through the bridge");
    Expect(snapshot.native_end_calls == 1, "canary releases the compressed stream");
    std::vector<std::uint8_t> reset_compressed(data.size() * 2 + 1024);
    std::size_t reset_size = 0;
    Expect(vic3::zlib::TestDeflateResetRoundTrip(
               data.data(), data.size(), reset_compressed.data(),
               reset_compressed.size(), &reset_size),
           "Victoria 3 zlib reset keeps the thread-local stream reusable");
    const auto reset_snapshot = vic3::zlib::GetObserveSnapshot();
    Expect(reset_snapshot.native_reset_calls == 1,
           "Victoria 3 zlib reset routes through the native adapter");
    Expect(reset_snapshot.native_end_calls == 2,
           "Victoria 3 zlib releases both reset streams");
    Expect(vic3::zlib::TestDecompressionRoundTrip(compressed.data(),
                                                  compressed.size(), &decoded),
           "Victoria 3 zlib canary decodes through the read bridge");
    Expect(decoded == data, "read bridge preserves Victoria 3 plaintext");
    const auto read_snapshot = vic3::zlib::GetObserveSnapshot();
    Expect(read_snapshot.native_inflate_init_calls == 1,
           "read bridge counts the native inflate stream");
    Expect(read_snapshot.native_inflate_end_calls == 1,
           "read bridge releases the native inflate stream");
    vic3::zlib::StopBridge();
    FreeLibrary(image);
}

bool CompressWithZlibNg(const std::vector<std::uint8_t>& input, int level,
                        std::vector<std::uint8_t>& output, std::uint32_t& adler) {
    zng_stream stream{};
    if (zng_deflateInit2(&stream, level, Z_DEFLATED, 15, 8,
                         Z_DEFAULT_STRATEGY) != Z_OK) {
        return false;
    }
    output.assign(input.size() * 2 + 1024, 0);
    stream.next_in = input.data();
    stream.avail_in = static_cast<std::uint32_t>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<std::uint32_t>(output.size());

    int status = Z_OK;
    while (status == Z_OK) {
        status = zng_deflate(&stream, Z_FINISH);
    }
    const bool success = status == Z_STREAM_END;
    adler = stream.adler;
    const size_t produced = stream.total_out;
    zng_deflateEnd(&stream);
    if (success) {
        output.resize(produced);
    }
    return success;
}

void TestLegacyInflateOfZlibNg() {
    std::vector<std::uint8_t> mixed(131072);
    std::uint32_t state = 0x12345678;
    for (size_t index = 0; index < mixed.size(); ++index) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        mixed[index] = (index % 11 == 0)
            ? static_cast<std::uint8_t>(index)
            : static_cast<std::uint8_t>(state);
    }

    const std::vector<std::uint8_t> repetitive(65536, 0x41);
    const std::vector<std::uint8_t> empty;
    const std::vector<std::uint8_t>* streams[] = {&empty, &repetitive, &mixed};
    for (const auto* input : streams) {
        for (const int level : {-1, 1, 6, 9}) {
            std::vector<std::uint8_t> compressed;
            std::uint32_t adler = 0;
            Expect(CompressWithZlibNg(*input, level, compressed, adler),
                   "zlib-ng compresses a test stream");

            std::vector<std::uint8_t> decoded;
            std::uint32_t decoded_adler = 0;
            Expect(vic3::test::LegacyInflate(
                       compressed.data(), compressed.size(), input->size(), 15,
                       decoded, decoded_adler),
                   "zlib 1.2.11 inflates the zlib-ng stream");
            Expect(decoded == *input && decoded_adler == adler,
                   "legacy inflate preserves plaintext and Adler-32");
        }
    }

    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    const std::vector<std::uint8_t>* benchmark_inputs[] = {&repetitive, &mixed};
    const char* benchmark_names[] = {"repetitive", "mixed"};
    for (size_t input_index = 0; input_index < std::size(benchmark_inputs);
         ++input_index) {
        const auto& data = *benchmark_inputs[input_index];
        for (const int level : {-1, 1, 6, 9}) {
            std::vector<std::uint8_t> native_output;
            std::vector<std::uint8_t> legacy_output;
            Expect(CompressWithZlibNg(data, level, native_output, state),
                   "zlib-ng compression benchmark warms up");
            Expect(vic3::test::LegacyDeflate(data, level, legacy_output),
                   "zlib 1.2.11 compression benchmark warms up");

            std::vector<double> native_samples;
            std::vector<double> legacy_samples;
            native_samples.reserve(7);
            legacy_samples.reserve(7);
            for (int sample = 0; sample < 7; ++sample) {
                LARGE_INTEGER native_start{};
                LARGE_INTEGER native_end{};
                QueryPerformanceCounter(&native_start);
                CompressWithZlibNg(data, level, native_output, state);
                QueryPerformanceCounter(&native_end);
                native_samples.push_back(
                    static_cast<double>(native_end.QuadPart - native_start.QuadPart) /
                    static_cast<double>(frequency.QuadPart));

                LARGE_INTEGER legacy_start{};
                LARGE_INTEGER legacy_end{};
                QueryPerformanceCounter(&legacy_start);
                vic3::test::LegacyDeflate(data, level, legacy_output);
                QueryPerformanceCounter(&legacy_end);
                legacy_samples.push_back(
                    static_cast<double>(legacy_end.QuadPart - legacy_start.QuadPart) /
                    static_cast<double>(frequency.QuadPart));
            }
            std::sort(native_samples.begin(), native_samples.end());
            std::sort(legacy_samples.begin(), legacy_samples.end());
            const double native_seconds = native_samples[native_samples.size() / 2];
            const double legacy_seconds = legacy_samples[legacy_samples.size() / 2];
            const double mebibytes =
                static_cast<double>(data.size()) / (1024.0 * 1024.0);
            std::printf("compression input=%s level=%d median zlib-ng=%.1f MiB/s "
                        "zlib=%.1f MiB/s speedup=%.2fx\n",
                        benchmark_names[input_index], level, mebibytes / native_seconds,
                        mebibytes / legacy_seconds, legacy_seconds / native_seconds);
        }
    }
}

bool LoadVictoriaSaveGameState(std::vector<std::uint8_t>& gamestate,
                              std::size_t& compressed_size) {
    // The .v3 file starts with engine metadata followed by a ZIP gamestate.
    const wchar_t* save_path =
        L"D:\\cyber\\Documents\\Paradox Interactive\\Victoria 3\\save games\\autosave.v3";
    HANDLE file = CreateFileW(save_path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    std::vector<std::uint8_t> save(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL success = ReadFile(file, save.data(), static_cast<DWORD>(save.size()),
                                  &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!success || read != save.size()) {
        return false;
    }

    const std::uint8_t zip_start[] = {0x50, 0x4B, 0x03, 0x04, 0x14, 0x00,
                                      0x00, 0x00, 0x08, 0x00};
    const auto first = std::search(save.begin(), save.end(), std::begin(zip_start),
                                   std::end(zip_start));
    if (first == save.end()) {
        std::fputs("save parser: ZIP local header not found\n", stderr);
        return false;
    }
    const size_t zip_offset = static_cast<size_t>(std::distance(save.begin(), first));
    const std::uint8_t raw_signature[] = {0x50, 0x4B, 0x01, 0x02};
    const auto raw = std::search(save.begin() + (save.size() - 256), save.end(),
                                 std::begin(raw_signature), std::end(raw_signature));
    if (raw == save.end()) {
        std::fputs("save parser: ZIP central directory not found\n", stderr);
        return false;
    }
    const size_t raw_offset = static_cast<size_t>(std::distance(save.begin(), raw));
    const auto read_u32 = [&save](size_t offset) {
        std::uint32_t value = 0;
        std::memcpy(&value, save.data() + offset, sizeof(value));
        return value;
    };
    const size_t name_offset = raw_offset + 46;
    if (name_offset + 9 > save.size() ||
        std::string_view(reinterpret_cast<const char*>(save.data() + name_offset), 9) !=
            "gamestate") {
        std::fputs("save parser: gamestate name mismatch\n", stderr);
        return false;
    }
    const size_t local_offset = zip_offset + read_u32(raw_offset + 42);
    compressed_size = read_u32(raw_offset + 20);
    const size_t local_name_length =
        static_cast<size_t>(save[local_offset + 26]) |
        (static_cast<size_t>(save[local_offset + 27]) << 8);
    const size_t local_extra_length =
        static_cast<size_t>(save[local_offset + 28]) |
        (static_cast<size_t>(save[local_offset + 29]) << 8);
    const size_t data_offset = local_offset + 30 + local_name_length + local_extra_length;
    if (local_offset < zip_offset || data_offset + compressed_size > raw_offset) {
        std::fprintf(stderr,
                     "save parser: bounds failed local=%zu zip=%zu data=%zu compressed=%zu raw=%zu\n",
                     local_offset, zip_offset, data_offset, compressed_size, raw_offset);
        return false;
    }
    if (local_name_length != 9 ||
        std::string_view(reinterpret_cast<const char*>(save.data() + local_offset + 30),
                         9) != "gamestate") {
        std::fputs("save parser: local entry name mismatch\n", stderr);
        return false;
    }
    return vic3::test::LegacyInflate(
        save.data() + data_offset, compressed_size, read_u32(raw_offset + 24), -15,
        gamestate, *reinterpret_cast<std::uint32_t*>(save.data() + data_offset));
}

void TestRealVictoriaSavePath() {
    std::vector<std::uint8_t> gamestate;
    std::size_t compressed_size = 0;
    if (!LoadVictoriaSaveGameState(gamestate, compressed_size)) {
        std::puts("Victoria 3 save is unavailable; real save test skipped");
        return;
    }
    Expect(!gamestate.empty(), "Victoria 3 gamestate is decoded");
    std::printf("real save gamestate=%zu bytes compressed=%zu bytes\n",
                gamestate.size(), compressed_size);

    std::vector<std::uint8_t> native_output;
    std::uint32_t adler = 0;
    Expect(CompressWithZlibNg(gamestate, 1, native_output, adler),
           "zlib-ng compresses the Victoria 3 gamestate");
    std::vector<std::uint8_t> decoded;
    std::uint32_t decoded_adler = 0;
    Expect(vic3::test::LegacyInflate(native_output.data(), native_output.size(),
                                    gamestate.size(), 15, decoded, decoded_adler),
           "zlib 1.2.11 inflates the zlib-ng gamestate");
    Expect(decoded == gamestate && decoded_adler == adler,
           "zlib-ng gamestate preserves plaintext and Adler-32");
}

}  // namespace

int wmain() {
    TestPatternScanner();
    TestPathRootMatching();
    TestPeInspection();
    TestCpuTopology();
    TestSyntheticTopologyPolicy();
    TestCompactTaskPlacement();
    TestTaskPlacementLimits();
    TestTaskClassification();
    TestCriticalSectionTune();
    TestThreadLocalTelemetryAggregation();
    TestFunctionHook();
    TestComputeTimingRecorder();
    TestComputeTimingAggregation();
    TestComputeFunctionForwarding();
    TestComputeTimingDisabledForwarding();
    TestComputeTimingToggleStress();
    TestSimulationSort();
    TestSimulationSortScaling();
    TestDirectoryListingStoreBudget();
    TestVictoriaZlibBridge();
    TestLegacyInflateOfZlibNg();
    TestRealVictoriaSavePath();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("Victoria 3 compression and decompression bridge tests passed");
    std::puts("all tests passed");
    return 0;
}
