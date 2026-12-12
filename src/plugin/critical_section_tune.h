#pragma once

#include <windows.h>

#include <cstdint>

namespace vic3::sync {

struct Config {
    uint32_t spin_count = 0;
};

struct Status {
    bool initialize_hooked = false;
    bool initialize_ex_hooked = false;
    uint32_t spin_count = 0;
    uint64_t sections_tuned = 0;
};

Status Initialize(const Config& config);

Status GetStatus();

void Shutdown();

}  // namespace vic3::sync

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSyncTuneSpinCount();

extern "C" __declspec(dllexport) uint32_t WINAPI
Vic3PerfGetSyncTuneFlags();

extern "C" __declspec(dllexport) uint64_t WINAPI
Vic3PerfGetSyncTuneCounter(uint32_t index);
