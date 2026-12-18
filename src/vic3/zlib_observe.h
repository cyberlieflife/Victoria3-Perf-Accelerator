#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vic3::zlib {

#ifdef VIC3_PERF_TESTING
bool TestCompressionRoundTrip(std::uint8_t* data, std::size_t size,
                              std::uint8_t* compressed, std::size_t capacity,
                              std::size_t* compressed_size);
bool TestDecompressionRoundTrip(const std::uint8_t* data, std::size_t size,
                                std::vector<std::uint8_t>* decoded);
bool TestDeflateResetRoundTrip(std::uint8_t* data, std::size_t size,
                               std::uint8_t* compressed,
                               std::size_t capacity,
                               std::size_t* compressed_size);
#endif

enum class Mode : std::uint32_t {
    disabled = 0,
    observe = 1,
    canary = 2,
};

struct Config {
    Mode mode = Mode::disabled;
    int canary_level = -1;
    bool bridge_deflate = true;
    bool bridge_inflate = true;
};

struct ObserveStatus {
    Mode mode = Mode::disabled;
    bool resolved = false;
    bool installed = false;
    bool deflate_bridged = false;
    bool inflate_bridged = false;
};

struct ObserveSnapshot {
    Mode mode;
    int first_level;
    int first_window_bits;
    int first_strategy;
    std::uint64_t init_calls;
    std::uint64_t deflate_calls;
    std::uint64_t reset_calls;
    std::uint64_t end_calls;
    std::uint64_t native_init_calls;
    std::uint64_t native_init_failures;
    std::uint64_t native_deflate_calls;
    std::uint64_t native_reset_calls;
    std::uint64_t native_end_calls;
    std::uint64_t original_fallbacks;
    std::uint64_t inflate_init_calls;
    std::uint64_t inflate_calls;
    std::uint64_t inflate_reset_calls;
    std::uint64_t inflate_end_calls;
    std::uint64_t native_inflate_init_calls;
    std::uint64_t native_inflate_init_failures;
    std::uint64_t native_inflate_calls;
    std::uint64_t native_inflate_reset_calls;
    std::uint64_t native_inflate_end_calls;
    std::uint64_t inflate_fallbacks;
};

ObserveStatus StartBridge(const void* image, const Config& config);

void StopBridge();

ObserveSnapshot GetObserveSnapshot();

}  // namespace vic3::zlib

extern "C" __declspec(dllexport) void WINAPI
Vic3PerfGetCompressionTelemetry(vic3::zlib::ObserveSnapshot* snapshot);
