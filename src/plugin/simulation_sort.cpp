#include "plugin/simulation_sort.h"

#include "common/function_hook.h"
#include "common/pe_image.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace vic3::compute {

namespace {

constexpr std::uint32_t kSortTargetRva = 0x1079DC0;
constexpr std::uint32_t kBuildTimestamp = 0x6B0D428D;
constexpr std::uint32_t kBuildImageSize = 0x612F000;
constexpr std::uint32_t kBuildChecksum = 0x05FCB40A;
constexpr std::size_t kSegmentBits = 11;
constexpr std::size_t kSegmentCount = std::size_t{1} << kSegmentBits;
constexpr std::size_t kSegmentMask = kSegmentCount - 1;
constexpr std::uint32_t kMaxSortedElements = 1u << 20;
constexpr std::size_t kRadixMinimumElements = 512;
// Bounded insertion sort handles cheap near-sorted inputs without radix passes.
constexpr std::size_t kInsertionSortMaxElements = 65536;
constexpr std::size_t kInsertionSortDescentsDivisor = 32;
constexpr std::size_t kInsertionSortMoveBudgetPerElement = 2;
constexpr std::size_t kLargeSortedElements = 65536;
constexpr std::size_t kDefaultWorkspaceBudget = 64u << 20;
constexpr std::size_t kPointerBuffersPerSort = 3;
constexpr std::size_t kKeyBuffersPerSort = 2;
constexpr std::size_t kSegmentOffsetBytes =
    kSegmentCount * sizeof(std::uint32_t);
constexpr std::size_t kMaximumRadixPasses = 3;
constexpr std::size_t kTelemetrySyncCalls = 1024;
constexpr std::array<std::uint8_t, 16> kSortFunctionPrefix{{
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x4C, 0x89, 0x4C,
    0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48,
}};

using SortPointersFn = void*(WINAPI*)(void**, void**, std::uint64_t,
                                      std::uint64_t, bool);

struct State {
    SortConfig config{};
    SortStatus status{};
    void* target = nullptr;
    SortPointersFn original = nullptr;
    std::uint64_t radix_passes = 0;
    std::uint64_t radix_calls = 0;
    std::uint64_t executed_passes = 0;
    std::uint64_t changed_bits = 0;
    std::uint64_t descents = 0;
    std::uint64_t final_copies = 0;
    std::uint64_t insertion_calls = 0;
    std::uint64_t insertion_moves = 0;
    std::uint64_t insertion_aborts = 0;
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> elements{0};
    std::atomic<std::uint64_t> fallbacks{0};
    std::atomic<std::uint64_t> failures{0};
    std::atomic<std::uint64_t> small_calls{0};
    std::atomic<std::uint64_t> medium_calls{0};
    std::atomic<std::uint64_t> large_calls{0};
};

struct ThreadTelemetry {
    std::uint64_t calls = 0;
    std::uint64_t elements = 0;
    std::uint64_t small_calls = 0;
    std::uint64_t medium_calls = 0;
    std::uint64_t large_calls = 0;

    ~ThreadTelemetry();
};

State g_state{};
vic3::hook::FunctionHookManager g_hook;

void FlushThreadTelemetry(ThreadTelemetry& telemetry) {
    if (telemetry.calls == 0) {
        return;
    }
    g_state.calls.fetch_add(telemetry.calls, std::memory_order_relaxed);
    g_state.elements.fetch_add(telemetry.elements, std::memory_order_relaxed);
    g_state.small_calls.fetch_add(telemetry.small_calls,
                                  std::memory_order_relaxed);
    g_state.medium_calls.fetch_add(telemetry.medium_calls,
                                   std::memory_order_relaxed);
    g_state.large_calls.fetch_add(telemetry.large_calls,
                                  std::memory_order_relaxed);
    telemetry = {};
}

ThreadTelemetry::~ThreadTelemetry() {
    FlushThreadTelemetry(*this);
}

thread_local ThreadTelemetry g_thread_telemetry;
thread_local std::vector<void*> g_temporary;
// The second scratch buffer lets multi-pass radix writes finish in the caller array.
thread_local std::vector<void*> g_temporary_result;
thread_local std::vector<std::uint32_t> g_temporary_keys;
thread_local std::vector<std::uint32_t> g_sorted_keys;
thread_local std::array<std::uint32_t, kSegmentCount> g_segment_offsets{};
std::atomic<std::size_t> g_workspace_budget{kDefaultWorkspaceBudget};

bool IsSupportedBuild(const vic3::pe::ModuleInfo& image) {
    return image.machine == IMAGE_FILE_MACHINE_AMD64 &&
        image.timestamp == kBuildTimestamp &&
        image.image_size == kBuildImageSize &&
        image.checksum == kBuildChecksum;
}

bool ValidateSortTarget(const std::uint8_t* target) {
    return target != nullptr &&
        std::memcmp(target, kSortFunctionPrefix.data(),
                    kSortFunctionPrefix.size()) == 0;
}

std::uint32_t SortKey(const void* value) {
    std::uint32_t key = 0;
    std::memcpy(&key, static_cast<const std::uint8_t*>(value) + 0x18,
                sizeof(key));
    return key;
}

void SortPointers(void** begin, void** end) {
    const std::size_t count = static_cast<std::size_t>(end - begin);
    if (count < 2) {
        return;
    }
    if (count > g_sorted_keys.size()) {
        g_sorted_keys.resize(count);
        g_temporary_keys.resize(count);
    }
    std::uint32_t changed_bits = 0;
    std::uint64_t descents = 0;
    const std::uint32_t reference_key = SortKey(begin[0]);
    std::uint32_t previous_key = reference_key;
    g_sorted_keys[0] = reference_key;
    for (std::size_t index = 1; index < count; ++index) {
        const std::uint32_t key = SortKey(begin[index]);
        g_sorted_keys[index] = key;
        changed_bits |= reference_key ^ key;
        if (previous_key > key) {
            ++descents;
        }
        previous_key = key;
    }
#ifdef VIC3_PERF_TESTING
    g_state.descents += descents;
#endif
    // Non-decreasing keys are already in the stable result order.
    if (descents == 0) {
        return;
    }
    // A few descents may still hide many moves, so the insertion attempt is budgeted.
    if (count <= kInsertionSortMaxElements &&
        descents <= count / kInsertionSortDescentsDivisor + 1) {
        const std::size_t move_budget =
            count * kInsertionSortMoveBudgetPerElement;
        std::size_t moves = 0;
        bool completed = true;
        for (std::size_t index = 1; index < count; ++index) {
            const std::uint32_t key = g_sorted_keys[index];
            void* value = begin[index];
            std::size_t position = index;
            while (position > 0 && g_sorted_keys[position - 1] > key) {
                if (moves >= move_budget) {
                    completed = false;
                    break;
                }
                g_sorted_keys[position] = g_sorted_keys[position - 1];
                begin[position] = begin[position - 1];
                ++moves;
                --position;
            }
            g_sorted_keys[position] = key;
            begin[position] = value;
            if (!completed) {
                break;
            }
        }
        if (completed) {
#ifdef VIC3_PERF_TESTING
            ++g_state.insertion_calls;
            g_state.insertion_moves += moves;
#endif
            return;
        }
        // The abandoned prefix remains a stable permutation; rebuild keys for radix.
#ifdef VIC3_PERF_TESTING
        ++g_state.insertion_aborts;
#endif
        for (std::size_t index = 0; index < count; ++index) {
            g_sorted_keys[index] = SortKey(begin[index]);
        }
    }
    std::array<std::size_t, kMaximumRadixPasses> active_segments{};
    std::size_t passes = 0;
    for (std::size_t segment = 0; segment < kMaximumRadixPasses; ++segment) {
        if ((changed_bits >> (segment * kSegmentBits)) != 0) {
            active_segments[passes++] = segment;
        }
    }
    // The final pass has no later reader, so only prefix passes carry keys.
    const std::size_t keyed_passes = passes - 1;
#ifdef VIC3_PERF_TESTING
    g_state.radix_passes = passes;
    ++g_state.radix_calls;
    g_state.executed_passes += passes;
    g_state.changed_bits = changed_bits;
#endif
    if (count > g_temporary.size()) {
        g_temporary.resize(count);
    }
    if (passes == kMaximumRadixPasses &&
        count > g_temporary_result.size()) {
        g_temporary_result.resize(count);
    }
    void** source = begin;
    std::array<void**, 2> scratch{
        g_temporary.data(), g_temporary_result.data()};
    void** destination = scratch[0];
    std::uint32_t* source_keys = g_sorted_keys.data();
    std::uint32_t* destination_keys = g_temporary_keys.data();
    for (std::size_t pass = 0; pass < passes; ++pass) {
        if (pass + 1 == passes && pass != 0) {
            destination = begin;
        } else {
            destination = scratch[pass % scratch.size()];
        }
        g_segment_offsets.fill(0);
        const std::size_t shift = active_segments[pass] * kSegmentBits;
        for (std::size_t index = 0; index < count; ++index) {
            const std::size_t segment =
                (source_keys[index] >> shift) & kSegmentMask;
            ++g_segment_offsets[segment];
        }
        std::size_t offset = 0;
        for (std::uint32_t& segment : g_segment_offsets) {
            const std::uint32_t segment_count = segment;
            segment = static_cast<std::uint32_t>(offset);
            offset += segment_count;
        }
        for (std::size_t index = 0; index < count; ++index) {
            void* value = source[index];
            const std::size_t segment =
                (source_keys[index] >> shift) & kSegmentMask;
            const std::size_t destination_index =
                g_segment_offsets[segment]++;
            destination[destination_index] = value;
            if (pass < keyed_passes) {
                destination_keys[destination_index] = source_keys[index];
            }
        }
        std::swap(source, destination);
        if (pass < keyed_passes) {
            std::swap(source_keys, destination_keys);
        }
    }
    if (source != begin) {
        std::copy(source, source + count, begin);
#ifdef VIC3_PERF_TESTING
        ++g_state.final_copies;
#endif
    }
}

void* WINAPI HookSort(void** begin, void** end, std::uint64_t count,
                      std::uint64_t capacity, bool flag) {
    const std::size_t span =
        begin != nullptr && end != nullptr && begin <= end
            ? static_cast<std::size_t>(end - begin)
            : 0;
    const bool contiguous = begin != nullptr && end != nullptr &&
        begin <= end && count == span;
    const auto count_value = static_cast<std::uint64_t>(count);
    const bool valid_layout =
        contiguous && capacity >= count_value && count <= kMaxSortedElements;
    const bool eligible =
        flag && valid_layout && count >= kRadixMinimumElements;
    const std::size_t required_bytes =
        eligible
            ? SortWorkspaceBytesForElements(static_cast<std::size_t>(count))
            : SIZE_MAX;
    const std::size_t workspace_budget =
        g_workspace_budget.load(std::memory_order_relaxed);
    const bool can_optimize =
        eligible && required_bytes <= workspace_budget;
    if (g_state.config.telemetry_enabled) {
        if (g_thread_telemetry.calls >= kTelemetrySyncCalls) {
            FlushThreadTelemetry(g_thread_telemetry);
        }
        ++g_thread_telemetry.calls;
        if (flag && valid_layout) {
            auto& bucket = count < kRadixMinimumElements
                ? g_thread_telemetry.small_calls
                : (count < kLargeSortedElements
                       ? g_thread_telemetry.medium_calls
                       : g_thread_telemetry.large_calls);
            ++bucket;
            if (can_optimize) {
                g_thread_telemetry.elements += count;
            }
        }
        if (!can_optimize) {
            g_state.fallbacks.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!can_optimize) {
        if (g_state.original == nullptr) {
            if (g_state.config.telemetry_enabled) {
                g_state.failures.fetch_add(1, std::memory_order_relaxed);
            }
            return end;
        }
        return g_state.original(begin, end, count, capacity, flag);
    }
    SortPointers(begin, end);
    return end;
}

}  // namespace

bool StableSortPointersByOffset24(void* const* begin, void* const* end) {
    if (begin == nullptr || end == nullptr || begin > end) {
        return false;
    }
    const std::size_t count = static_cast<std::size_t>(end - begin);
    if (count < 2) {
        return true;
    }
    const std::size_t workspace_budget =
        g_workspace_budget.load(std::memory_order_relaxed);
    if (count > kMaxSortedElements ||
        SortWorkspaceBytesForElements(count) > workspace_budget) {
        return false;
    }
    if (count > g_temporary.size()) {
        g_temporary.resize(count);
    }
    SortPointers(const_cast<void**>(begin), const_cast<void**>(end));
    return true;
}

bool StableSortPointersByOffset24Reference(void** begin, void** end) {
    if (begin == nullptr || end == nullptr || begin > end) {
        return false;
    }
    std::stable_sort(begin, end,
                     [](const void* left, const void* right) {
                         return SortKey(left) < SortKey(right);
                     });
    return true;
}

std::size_t SortWorkspaceBytesForElements(std::size_t count) {
    return count * sizeof(void*) * kPointerBuffersPerSort +
        count * sizeof(std::uint32_t) * kKeyBuffersPerSort +
        kSegmentOffsetBytes;
}

bool TestRunSortHook(void** begin, void** end, std::uint64_t count,
                     std::uint64_t capacity, bool use_optimized,
                     const void* original) {
    if (original == nullptr) {
        return false;
    }
    g_state.original = reinterpret_cast<SortPointersFn>(original);
    HookSort(begin, end, count, capacity, use_optimized);
    g_state.original = nullptr;
    return true;
}

void TestSetSortOriginal(void* original) {
    g_state.original = reinterpret_cast<SortPointersFn>(original);
}

SortStatus InitializeSort(const SortConfig& config) {
    ShutdownSort();
    g_state.config = config;
    if (!config.enabled) {
        return g_state.status;
    }
    vic3::pe::ModuleInfo image{};
    if (!vic3::pe::InspectModule(GetModuleHandleW(nullptr), image) ||
        !IsSupportedBuild(image)) {
        g_state.status.supported_build = false;
        return g_state.status;
    }
    g_state.status.supported_build = true;
    const auto* target_bytes =
        static_cast<const std::uint8_t*>(image.base) + kSortTargetRva;
    if (!ValidateSortTarget(target_bytes)) {
        return g_state.status;
    }
    g_state.target = const_cast<std::uint8_t*>(target_bytes);
    if (!g_hook.Initialize() ||
        !g_hook.Create(g_state.target, reinterpret_cast<void*>(&HookSort),
                       reinterpret_cast<void**>(&g_state.original)) ||
        !g_hook.Enable()) {
        ShutdownSort();
        return g_state.status;
    }
    g_state.status.installed = true;
    g_state.status.initialized = true;
    return g_state.status;
}

SortStatus GetSortStatus() {
    return g_state.status;
}

SortSnapshot GetSortSnapshot() {
    TestFlushSortThreadTelemetry();
    return SortSnapshot{
        g_state.calls.load(std::memory_order_relaxed),
        g_state.elements.load(std::memory_order_relaxed),
        g_state.fallbacks.load(std::memory_order_relaxed),
        g_state.failures.load(std::memory_order_relaxed),
        g_state.small_calls.load(std::memory_order_relaxed),
        g_state.medium_calls.load(std::memory_order_relaxed),
        g_state.large_calls.load(std::memory_order_relaxed),
    };
}

void ShutdownSort() {
    g_hook.Uninstall();
    g_state.target = nullptr;
    g_state.original = nullptr;
    g_state.status = {};
    g_state.config = {};
}

void TestSetSortWorkspaceBudget(std::size_t bytes) {
    g_workspace_budget.store(bytes, std::memory_order_relaxed);
}

void TestSetSortTelemetry(bool enabled) {
    g_state.config.telemetry_enabled = enabled;
}

bool TestSortWorkspaceWithinCapacity(std::size_t elements) {
    return g_temporary.capacity() <= elements &&
        g_temporary_result.capacity() <= elements &&
        g_temporary_keys.capacity() <= elements &&
        g_sorted_keys.capacity() <= elements;
}

std::size_t TestSortSecondScratchCapacity() {
    return g_temporary_result.capacity();
}

void TestResetSortRecorder() {
    g_thread_telemetry = {};
    g_state.calls.store(0, std::memory_order_relaxed);
    g_state.elements.store(0, std::memory_order_relaxed);
    g_state.fallbacks.store(0, std::memory_order_relaxed);
    g_state.failures.store(0, std::memory_order_relaxed);
    g_state.small_calls.store(0, std::memory_order_relaxed);
    g_state.medium_calls.store(0, std::memory_order_relaxed);
    g_state.large_calls.store(0, std::memory_order_relaxed);
}

void TestRunSortHookThreads(void** begin, void** end, std::size_t thread_count,
                            std::uint64_t calls_per_thread,
                            const void* original) {
    g_state.original = reinterpret_cast<SortPointersFn>(
        const_cast<void*>(original));
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (std::size_t index = 0; index < thread_count; ++index) {
        threads.emplace_back([begin, end, calls_per_thread, original] {
            const auto count = static_cast<std::uint64_t>(end - begin);
            for (std::uint64_t call = 0; call < calls_per_thread; ++call) {
                HookSort(begin, end, count, count, true);
            }
            TestFlushSortThreadTelemetry();
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    g_state.original = nullptr;
}

void TestFlushSortThreadTelemetry() {
    FlushThreadTelemetry(g_thread_telemetry);
}

void TestResetSortWorkspace() {
    g_temporary.clear();
    g_temporary.shrink_to_fit();
    g_temporary_result.clear();
    g_temporary_result.shrink_to_fit();
    g_temporary_keys.clear();
    g_temporary_keys.shrink_to_fit();
    g_sorted_keys.clear();
    g_sorted_keys.shrink_to_fit();
    g_segment_offsets.fill(0);
    g_workspace_budget.store(kDefaultWorkspaceBudget,
                             std::memory_order_relaxed);
}

SortSnapshot TestGetSortSnapshot() {
    return GetSortSnapshot();
}

SortTestSnapshot TestGetSortTestSnapshot() {
    return SortTestSnapshot{
        g_state.radix_passes, g_state.radix_calls,
        g_state.executed_passes, g_state.changed_bits, g_state.descents,
        g_state.final_copies, g_state.insertion_calls,
        g_state.insertion_moves, g_state.insertion_aborts};
}

void TestResetSortTestRecorder() {
    g_state.radix_passes = 0;
    g_state.radix_calls = 0;
    g_state.executed_passes = 0;
    g_state.changed_bits = 0;
    g_state.descents = 0;
    g_state.final_copies = 0;
    g_state.insertion_calls = 0;
    g_state.insertion_moves = 0;
    g_state.insertion_aborts = 0;
}

}  // namespace vic3::compute

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSimulationSortFlags() {
    const auto status = vic3::compute::GetSortStatus();
    return (status.supported_build ? 1u : 0u) |
        (status.initialized ? 2u : 0u) |
        (status.installed ? 4u : 0u);
}

extern "C" __declspec(dllexport) void WINAPI
Vic3PerfGetSimulationSortSnapshot(vic3::compute::SortSnapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::compute::GetSortSnapshot();
    }
}
