#pragma once

#include <windows.h>

#include <cstdint>

namespace vic3::telemetry {

struct Snapshot {
    std::uint64_t attribute_cache_hits;
    std::uint64_t attribute_cache_misses;
    std::uint64_t directory_miss_hits;
    std::uint64_t directory_miss_misses;
    std::uint64_t directory_listing_hits;
    std::uint64_t directory_listing_stores;
    std::uint64_t directory_listing_fallbacks;
    std::uint64_t sequential_read_hints;
    std::uint64_t large_fetch_hints;
    std::uint64_t critical_section_entries;
    std::uint64_t switch_thread_calls;
};

void RecordAttributeHit();

void RecordAttributeMiss();

void RecordDirectoryMissHit();

void RecordDirectoryMissMiss();

void RecordDirectoryListingHit();

void RecordDirectoryListingStore();

void RecordDirectoryListingFallback();

void RecordSequentialReadHint();

void RecordLargeFetchHint();

void RecordCriticalSectionEntry();

void RecordSwitchThreadCall();

Snapshot GetSnapshot();

void TestResetTelemetry();

}  // namespace vic3::telemetry

extern "C" __declspec(dllexport) void WINAPI
Vic3PerfGetTelemetry(vic3::telemetry::Snapshot* snapshot);
