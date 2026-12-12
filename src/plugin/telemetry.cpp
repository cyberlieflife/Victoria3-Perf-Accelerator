#include "plugin/telemetry.h"

#include <atomic>

namespace vic3::telemetry {

namespace {

std::atomic<std::uint64_t> g_attribute_cache_hits{0};
std::atomic<std::uint64_t> g_attribute_cache_misses{0};
std::atomic<std::uint64_t> g_directory_miss_hits{0};
std::atomic<std::uint64_t> g_directory_miss_misses{0};
std::atomic<std::uint64_t> g_directory_listing_hits{0};
std::atomic<std::uint64_t> g_directory_listing_stores{0};
std::atomic<std::uint64_t> g_directory_listing_fallbacks{0};
std::atomic<std::uint64_t> g_sequential_read_hints{0};
std::atomic<std::uint64_t> g_large_fetch_hints{0};
std::atomic<std::uint64_t> g_critical_section_entries{0};
std::atomic<std::uint64_t> g_switch_thread_calls{0};

}  // namespace

void RecordAttributeHit() {
    g_attribute_cache_hits.fetch_add(1, std::memory_order_relaxed);
}

void RecordAttributeMiss() {
    g_attribute_cache_misses.fetch_add(1, std::memory_order_relaxed);
}

void RecordDirectoryMissHit() {
    g_directory_miss_hits.fetch_add(1, std::memory_order_relaxed);
}

void RecordDirectoryMissMiss() {
    g_directory_miss_misses.fetch_add(1, std::memory_order_relaxed);
}

void RecordDirectoryListingHit() {
    g_directory_listing_hits.fetch_add(1, std::memory_order_relaxed);
}

void RecordDirectoryListingStore() {
    g_directory_listing_stores.fetch_add(1, std::memory_order_relaxed);
}

void RecordDirectoryListingFallback() {
    g_directory_listing_fallbacks.fetch_add(1, std::memory_order_relaxed);
}

void RecordSequentialReadHint() {
    g_sequential_read_hints.fetch_add(1, std::memory_order_relaxed);
}

void RecordLargeFetchHint() {
    g_large_fetch_hints.fetch_add(1, std::memory_order_relaxed);
}

void RecordCriticalSectionEntry() {
    g_critical_section_entries.fetch_add(1, std::memory_order_relaxed);
}

void RecordSwitchThreadCall() {
    g_switch_thread_calls.fetch_add(1, std::memory_order_relaxed);
}

Snapshot GetSnapshot() {
    return Snapshot{
        g_attribute_cache_hits.load(std::memory_order_relaxed),
        g_attribute_cache_misses.load(std::memory_order_relaxed),
        g_directory_miss_hits.load(std::memory_order_relaxed),
        g_directory_miss_misses.load(std::memory_order_relaxed),
        g_directory_listing_hits.load(std::memory_order_relaxed),
        g_directory_listing_stores.load(std::memory_order_relaxed),
        g_directory_listing_fallbacks.load(std::memory_order_relaxed),
        g_sequential_read_hints.load(std::memory_order_relaxed),
        g_large_fetch_hints.load(std::memory_order_relaxed),
        g_critical_section_entries.load(std::memory_order_relaxed),
        g_switch_thread_calls.load(std::memory_order_relaxed),
    };
}

}  // namespace vic3::telemetry

extern "C" void WINAPI Vic3PerfGetTelemetry(vic3::telemetry::Snapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::telemetry::GetSnapshot();
    }
}
