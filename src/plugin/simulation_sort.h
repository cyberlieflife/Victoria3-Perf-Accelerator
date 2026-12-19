#pragma once

#include <cstddef>
#include <cstdint>

namespace vic3::compute {

struct SortConfig {
    bool enabled = false;
    bool telemetry_enabled = false;
};

struct SortStatus {
    bool supported_build = false;
    bool initialized = false;
    bool installed = false;
};

struct SortSnapshot {
    std::uint64_t calls = 0;
    std::uint64_t elements = 0;
    std::uint64_t fallbacks = 0;
    std::uint64_t failures = 0;
    std::uint64_t small_calls = 0;
    std::uint64_t medium_calls = 0;
    std::uint64_t large_calls = 0;
};

struct SortTestSnapshot {
    std::uint64_t passes = 0;
    std::uint64_t pass_calls = 0;
    std::uint64_t executed_passes = 0;
    std::uint64_t changed_bits = 0;
    std::uint64_t descents = 0;
    std::uint64_t final_copies = 0;
    std::uint64_t insertion_calls = 0;
    std::uint64_t insertion_moves = 0;
    std::uint64_t insertion_aborts = 0;
};

SortStatus InitializeSort(const SortConfig& config);

SortStatus GetSortStatus();

SortSnapshot GetSortSnapshot();

void ShutdownSort();

bool StableSortPointersByOffset24(void* const* begin, void* const* end);

bool StableSortPointersByOffset24Reference(void** begin, void** end);

std::size_t SortWorkspaceBytesForElements(std::size_t count);

void TestSetSortWorkspaceBudget(std::size_t bytes);

void TestSetSortTelemetry(bool enabled);

bool TestSortWorkspaceWithinCapacity(std::size_t elements);

std::size_t TestSortSecondScratchCapacity();

void TestResetSortRecorder();

SortSnapshot TestGetSortSnapshot();

void TestRunSortHookThreads(void** begin, void** end, std::size_t thread_count,
                            std::uint64_t calls_per_thread,
                            const void* original);

void TestFlushSortThreadTelemetry();

SortTestSnapshot TestGetSortTestSnapshot();

void TestResetSortTestRecorder();

void TestResetSortWorkspace();

bool TestRunSortHook(void** begin, void** end, std::uint64_t count,
                     std::uint64_t capacity, bool use_optimized,
                     const void* original);

void TestSetSortOriginal(void* original);

}  // namespace vic3::compute
