#include "plugin/telemetry.h"

#include <atomic>

namespace vic3::telemetry {

namespace {

struct LocalSnapshot {
    std::uint64_t attribute_cache_hits = 0;
    std::uint64_t attribute_cache_misses = 0;
    std::uint64_t directory_miss_hits = 0;
    std::uint64_t directory_miss_misses = 0;
    std::uint64_t directory_listing_hits = 0;
    std::uint64_t directory_listing_stores = 0;
    std::uint64_t directory_listing_fallbacks = 0;
    std::uint64_t sequential_read_hints = 0;
    std::uint64_t large_fetch_hints = 0;
    std::uint64_t critical_section_entries = 0;
    std::uint64_t switch_thread_calls = 0;

    ~LocalSnapshot();
};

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

void Flush(LocalSnapshot& local) {
    if (local.attribute_cache_hits == 0 &&
        local.attribute_cache_misses == 0 &&
        local.directory_miss_hits == 0 &&
        local.directory_miss_misses == 0 &&
        local.directory_listing_hits == 0 &&
        local.directory_listing_stores == 0 &&
        local.directory_listing_fallbacks == 0 &&
        local.sequential_read_hints == 0 &&
        local.large_fetch_hints == 0 &&
        local.critical_section_entries == 0 &&
        local.switch_thread_calls == 0) {
        return;
    }
    g_attribute_cache_hits.fetch_add(local.attribute_cache_hits,
                                      std::memory_order_relaxed);
    g_attribute_cache_misses.fetch_add(local.attribute_cache_misses,
                                        std::memory_order_relaxed);
    g_directory_miss_hits.fetch_add(local.directory_miss_hits,
                                    std::memory_order_relaxed);
    g_directory_miss_misses.fetch_add(local.directory_miss_misses,
                                      std::memory_order_relaxed);
    g_directory_listing_hits.fetch_add(local.directory_listing_hits,
                                       std::memory_order_relaxed);
    g_directory_listing_stores.fetch_add(local.directory_listing_stores,
                                         std::memory_order_relaxed);
    g_directory_listing_fallbacks.fetch_add(
        local.directory_listing_fallbacks, std::memory_order_relaxed);
    g_sequential_read_hints.fetch_add(local.sequential_read_hints,
                                      std::memory_order_relaxed);
    g_large_fetch_hints.fetch_add(local.large_fetch_hints,
                                  std::memory_order_relaxed);
    g_critical_section_entries.fetch_add(local.critical_section_entries,
                                         std::memory_order_relaxed);
    g_switch_thread_calls.fetch_add(local.switch_thread_calls,
                                    std::memory_order_relaxed);
    local = {};
}

thread_local LocalSnapshot g_local;

LocalSnapshot::~LocalSnapshot() {
    Flush(*this);
}

}  // namespace

void RecordAttributeHit() {
    ++g_local.attribute_cache_hits;
}

void RecordAttributeMiss() {
    ++g_local.attribute_cache_misses;
}

void RecordDirectoryMissHit() {
    ++g_local.directory_miss_hits;
}

void RecordDirectoryMissMiss() {
    ++g_local.directory_miss_misses;
}

void RecordDirectoryListingHit() {
    ++g_local.directory_listing_hits;
}

void RecordDirectoryListingStore() {
    ++g_local.directory_listing_stores;
}

void RecordDirectoryListingFallback() {
    ++g_local.directory_listing_fallbacks;
}

void RecordSequentialReadHint() {
    ++g_local.sequential_read_hints;
}

void RecordLargeFetchHint() {
    ++g_local.large_fetch_hints;
}

void RecordCriticalSectionEntry() {
    ++g_local.critical_section_entries;
}

void RecordSwitchThreadCall() {
    ++g_local.switch_thread_calls;
}

Snapshot GetSnapshot() {
    Flush(g_local);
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

void TestResetTelemetry() {
    g_local = {};
    g_attribute_cache_hits.store(0, std::memory_order_relaxed);
    g_attribute_cache_misses.store(0, std::memory_order_relaxed);
    g_directory_miss_hits.store(0, std::memory_order_relaxed);
    g_directory_miss_misses.store(0, std::memory_order_relaxed);
    g_directory_listing_hits.store(0, std::memory_order_relaxed);
    g_directory_listing_stores.store(0, std::memory_order_relaxed);
    g_directory_listing_fallbacks.store(0, std::memory_order_relaxed);
    g_sequential_read_hints.store(0, std::memory_order_relaxed);
    g_large_fetch_hints.store(0, std::memory_order_relaxed);
    g_critical_section_entries.store(0, std::memory_order_relaxed);
    g_switch_thread_calls.store(0, std::memory_order_relaxed);
}

}  // namespace vic3::telemetry

extern "C" void WINAPI Vic3PerfGetTelemetry(vic3::telemetry::Snapshot* snapshot) {
    if (snapshot != nullptr) {
        *snapshot = vic3::telemetry::GetSnapshot();
    }
}
