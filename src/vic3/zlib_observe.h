#pragma once

#include <windows.h>

#include <cstdint>

namespace vic3::zlib {

struct ObserveStatus {
    bool resolved = false;
    bool installed = false;
};

struct ObserveSnapshot {
    std::uint64_t init_calls;
    std::uint64_t deflate_calls;
    std::uint64_t reset_calls;
    std::uint64_t end_calls;
};

ObserveStatus StartObserve(const void* image, bool enabled);

void StopObserve();

ObserveSnapshot GetObserveSnapshot();

}  // namespace vic3::zlib

extern "C" __declspec(dllexport) void WINAPI
Vic3PerfGetCompressionTelemetry(vic3::zlib::ObserveSnapshot* snapshot);
