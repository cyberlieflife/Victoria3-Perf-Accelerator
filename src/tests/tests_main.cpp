#include "common/pe_image.h"
#include "common/pattern_scan.h"
#include "common/function_hook.h"
#include "common/cpu_topology.h"
#include "common/win32_utils.h"
#include "plugin/critical_section_tune.h"
#include "plugin/process_tune.h"
#include "plugin/simulation_lookup.h"
#include "plugin/simulation_sort.h"
#include "plugin/frame_pacer.h"
#include "plugin/startup_vfs.h"
#include "plugin/task_scheduler.h"
#include "plugin/telemetry.h"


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
    Expect(two_pass_state.descents > 0 &&
               two_pass_state.executed_passes == 2 &&
               two_pass_state.pass_calls == 1,
           "simulation sort retains descents before skipping final-pass keys");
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
    Expect(ordered_input.descents == 0 && ordered_input.pass_calls == 0 &&
               ordered_input.insertion_calls == 0,
           "simulation sort skips radix passes for ordered input");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(index * 31);
    }
    std::swap(elements[10], elements[11]);
    std::swap(elements[230], elements[231]);
    std::swap(elements[500], elements[501]);
    std::vector<void*> nearly_sorted;
    nearly_sorted.reserve(elements.size());
    for (auto& element : elements) {
        nearly_sorted.push_back(&element);
    }
    std::vector<void*> nearly_sorted_expected = nearly_sorted;
    std::stable_sort(nearly_sorted_expected.begin(), nearly_sorted_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               nearly_sorted.data(), nearly_sorted.data() + nearly_sorted.size()),
           "simulation sort accepts nearly sorted input");
    Expect(nearly_sorted == nearly_sorted_expected,
           "simulation sort orders nearly sorted input");
    const auto nearly_sorted_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(nearly_sorted_state.descents == 3 &&
               nearly_sorted_state.pass_calls == 0 &&
               nearly_sorted_state.insertion_calls == 1 &&
               nearly_sorted_state.insertion_moves == 3,
           "simulation sort finishes nearly sorted input with insertion moves");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>((index / 4) * 5);
    }
    std::swap(elements[7], elements[8]);
    std::swap(elements[255], elements[256]);
    std::vector<void*> duplicate_sorted;
    duplicate_sorted.reserve(elements.size());
    for (auto& element : elements) {
        duplicate_sorted.push_back(&element);
    }
    std::vector<void*> duplicate_expected = duplicate_sorted;
    std::stable_sort(duplicate_expected.begin(), duplicate_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               duplicate_sorted.data(), duplicate_sorted.data() + duplicate_sorted.size()),
           "simulation sort accepts nearly sorted keys with duplicates");
    Expect(duplicate_sorted == duplicate_expected,
           "simulation sort keeps equal keys stable on the insertion path");
    const auto duplicate_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(duplicate_state.descents == 2 &&
               duplicate_state.pass_calls == 0 &&
               duplicate_state.insertion_calls == 1 &&
               duplicate_state.insertion_moves == 2,
           "simulation sort uses insertion for nearly sorted duplicate keys");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(
            (elements.size() - 1 - index) * 3);
    }
    std::vector<void*> reversed;
    reversed.reserve(elements.size());
    for (auto& element : elements) {
        reversed.push_back(&element);
    }
    std::vector<void*> reversed_expected = reversed;
    std::stable_sort(reversed_expected.begin(), reversed_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               reversed.data(), reversed.data() + reversed.size()),
           "simulation sort accepts reversed input");
    Expect(reversed == reversed_expected,
           "simulation sort orders reversed input");
    const auto reversed_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(reversed_state.descents == elements.size() - 1 &&
               reversed_state.insertion_calls == 0 &&
               reversed_state.insertion_aborts == 0 &&
               reversed_state.pass_calls == 1,
           "simulation sort keeps reversed input on the radix path");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        elements[index].key = static_cast<std::uint32_t>(
            (index + elements.size() / 2) % elements.size());
    }
    std::vector<void*> rotated;
    rotated.reserve(elements.size());
    for (auto& element : elements) {
        rotated.push_back(&element);
    }
    std::vector<void*> rotated_expected = rotated;
    std::stable_sort(rotated_expected.begin(), rotated_expected.end(),
                     [](const void* left, const void* right) {
                         return static_cast<const Element*>(left)->key <
                             static_cast<const Element*>(right)->key;
                     });
    vic3::compute::TestResetSortTestRecorder();
    Expect(vic3::compute::StableSortPointersByOffset24(
               rotated.data(), rotated.data() + rotated.size()),
           "simulation sort accepts rotated input");
    Expect(rotated == rotated_expected,
           "simulation sort orders rotated input after an aborted insertion attempt");
    const auto rotated_state = vic3::compute::TestGetSortTestSnapshot();
    Expect(rotated_state.descents == 1 &&
               rotated_state.insertion_aborts == 1 &&
               rotated_state.insertion_calls == 0 &&
               rotated_state.insertion_moves == 0 &&
               rotated_state.pass_calls == 1,
           "simulation sort falls back to radix when insertion exceeds its move budget");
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

void TestLookupHashRewrite() {
    const wchar_t* executable =
        L"D:\\Steam\\steamapps\\common\\Victoria 3\\binaries\\victoria3.exe";
    HMODULE image = LoadLibraryExW(executable, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (image == nullptr) {
        std::puts("Victoria 3 executable is unavailable; hash lookup rewrite test skipped");
        return;
    }
    using LookupFn = void*(WINAPI*)(void*, std::uint64_t*, std::uint16_t);
    auto* function = reinterpret_cast<LookupFn>(
        reinterpret_cast<std::uint8_t*>(image) + 0x850830);
    struct Table {
        std::vector<std::uint8_t> entries;
        alignas(16) std::uint8_t object[0x20]{};
    };
    const auto make_table = [](std::uint32_t buckets,
                               const std::vector<std::uint16_t>& keys) {
        Table table;
        table.entries.assign(static_cast<std::size_t>(buckets) * 24, 0);
        const std::uint32_t mask = buckets - 1;
        *reinterpret_cast<const std::uint8_t**>(table.object + 8) = table.entries.data();
        *reinterpret_cast<std::int32_t*>(table.object + 0x14) =
            static_cast<std::int32_t>(mask);
        table.object[0x18] = 0;
        for (const std::uint16_t key : keys) {
            std::uint32_t hash = (0x811c9dc5u ^ (key & 0xFFu)) * 0x01000193u;
            hash = (hash ^ (key >> 8)) * 0x01000193u;
            std::uint32_t slot = hash & mask;
            std::uint32_t probe = 1;
            while (table.entries[static_cast<std::size_t>(slot) * 24 + 4] != 0) {
                slot = (slot + 1) & mask;
                ++probe;
            }
            std::uint8_t* entry = table.entries.data() + static_cast<std::size_t>(slot) * 24;
            entry[4] = static_cast<std::uint8_t>(probe);
            *reinterpret_cast<std::uint16_t*>(entry + 8) = key;
            *reinterpret_cast<std::uint64_t*>(entry + 0x10) =
                0xA500000000000000ull | (static_cast<std::uint64_t>(key) << 16) | probe;
        }
        return table;
    };
    std::vector<std::uint16_t> keys_512;
    std::uint32_t state = 0x12345678u;
    for (int index = 0; index < 400; ++index) {
        state = state * 1664525u + 1013904223u;
        keys_512.push_back(static_cast<std::uint16_t>(state >> 16));
    }
    std::sort(keys_512.begin(), keys_512.end());
    keys_512.erase(std::unique(keys_512.begin(), keys_512.end()), keys_512.end());
    std::vector<Table> tables;
    tables.push_back(make_table(512, keys_512));
    tables.push_back(make_table(
        64, std::vector<std::uint16_t>{0, 1, 2, 3, 0x1234, 0xFFFF, 0x8000, 0x7FFF}));
    tables.push_back(make_table(8, std::vector<std::uint16_t>{7, 9, 11, 13}));
    const auto run_all = [&](std::vector<std::uint64_t>& values) {
        bool all_returned = true;
        for (const Table& table : tables) {
            for (const std::uint16_t key : keys_512) {
                std::uint64_t out = 0xDEADBEEFCAFEBABEull;
                void* returned = function(const_cast<std::uint8_t*>(table.object), &out, key);
                all_returned = returned == &out && all_returned;
                values.push_back(out);
            }
            for (std::uint32_t probe = 0; probe < 512; ++probe) {
                const std::uint16_t key = static_cast<std::uint16_t>(probe * 131 + 17);
                std::uint64_t out = 0xDEADBEEFCAFEBABEull;
                void* returned = function(const_cast<std::uint8_t*>(table.object), &out, key);
                all_returned = returned == &out && all_returned;
                values.push_back(out);
            }
        }
        return all_returned;
    };
    std::vector<std::uint64_t> original_values;
    Expect(run_all(original_values), "hash lookup original returns the output pointer");
    bool saw_hit = false;
    for (const std::uint64_t value : original_values) {
        if (value != 0) {
            saw_hit = true;
        }
    }
    Expect(saw_hit, "hash lookup test tables contain reachable keys");
    Expect(vic3::lookup::TestInstallLookupHook(image),
           "hash lookup hook installs on the validated prefix");
    std::vector<std::uint64_t> rewritten_values;
    Expect(run_all(rewritten_values), "hash lookup hook returns the output pointer");
    Expect(rewritten_values == original_values,
           "hash lookup hook matches the original on every query");
    vic3::lookup::TestUninstallLookupHook();
    std::vector<std::uint64_t> restored_values;
    Expect(run_all(restored_values), "hash lookup original works after unhook");
    Expect(restored_values == original_values,
           "hash lookup uninstall restores the original function");

    const Table& bench = tables.front();
    std::vector<std::uint16_t> queries;
    for (int round = 0; round < 16; ++round) {
        for (const std::uint16_t key : keys_512) {
            queries.push_back(key);
        }
        for (std::uint32_t index = 0; index < 200; ++index) {
            queries.push_back(static_cast<std::uint16_t>(index * 7919 + 3));
        }
    }
    volatile std::uint64_t sink = 0;
    const auto measure = [&]() {
        std::vector<std::uint64_t> samples;
        for (int round = 0; round < 5; ++round) {
            const auto begin = std::chrono::steady_clock::now();
            for (int repeat = 0; repeat < 8; ++repeat) {
                for (const std::uint16_t key : queries) {
                    std::uint64_t out = 0;
                    function(const_cast<std::uint8_t*>(bench.object), &out, key);
                    sink = sink ^ out;
                }
            }
            const auto end = std::chrono::steady_clock::now();
            samples.push_back(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count()));
        }
        std::sort(samples.begin(), samples.end());
        return samples[samples.size() / 2];
    };
    const auto original_ns = measure();
    Expect(vic3::lookup::TestInstallLookupHook(image),
           "hash lookup hook reinstalls for the benchmark");
    const auto rewritten_ns = measure();
    vic3::lookup::TestUninstallLookupHook();
    std::printf("hash lookup benchmark calls=%zu original_ns=%llu rewritten_ns=%llu\n",
                queries.size() * 8, static_cast<unsigned long long>(original_ns),
                static_cast<unsigned long long>(rewritten_ns));
}

void TestFramePacerYield() {
    using namespace vic3::pacer;
    TestPacerReset();
    bool early = true;
    for (int call = 0; call < 3; ++call) {
        early = !TestPacerObserve(0x37C0BEC, 4) && early;
    }
    Expect(early, "frame pacer waits for the configured clock-read interval");
    Expect(TestPacerObserve(0x37C0BEC, 4),
           "frame pacer yields on the fourth spin-loop clock read");
    Expect(!TestPacerObserve(0x37C0BEC, 4) && !TestPacerObserve(0x37C0BEC, 4) &&
               !TestPacerObserve(0x37C0BEC, 4) && TestPacerObserve(0x37C0BEC, 4),
           "frame pacer repeats the interval after a yield");
    TestPacerReset();
    bool ignored = true;
    for (int call = 0; call < 8; ++call) {
        ignored = !TestPacerObserve(0x37C0BEC + 8, 4) && ignored;
    }
    Expect(ignored, "frame pacer ignores clock reads from other call sites");
    Expect(!TestPacerObserve(0x37C0BEC, 0), "frame pacer does not yield with interval zero");
    TestPacerReset();
    std::uint64_t nanoseconds = 0;
    Expect(TestPacerConvert(123456789ull, 10000000ull, nanoseconds) &&
               nanoseconds == 12345678900ull,
           "frame pacer caches the 10 MHz counter scale as ticks times 100 ns");
    Expect(!TestPacerConvert(0x1234ull, 24000000ull, nanoseconds),
           "frame pacer leaves non-10 MHz frequencies on the original clock");
    const wchar_t* executable =
        L"D:\\Steam\\steamapps\\common\\Victoria 3\\binaries\\victoria3.exe";
    HMODULE image = LoadLibraryExW(executable, nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (image == nullptr) {
        std::puts("Victoria 3 executable is unavailable; frame pacer hook test skipped");
        return;
    }
    Expect(vic3::pacer::TestInstallPacerHook(image),
           "frame pacer hook installs on the validated clock prefix");
    vic3::pacer::TestUninstallPacerHook();
    Expect(!vic3::pacer::GetPacerStatus().installed,
           "frame pacer uninstall clears the installed state");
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
    TestSimulationSort();
    TestSimulationSortScaling();
    TestDirectoryListingStoreBudget();
    TestLookupHashRewrite();
    TestFramePacerYield();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d test(s) failed\n", g_failures);
        return 1;
    }
    std::puts("Victoria 3 compression and decompression bridge tests passed");
    std::puts("all tests passed");
    return 0;
}
