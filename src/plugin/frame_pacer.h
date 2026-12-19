#pragma once

#include <cstdint>

namespace vic3::pacer {

struct PacerConfig {
    std::uint32_t yield_interval = 0;
};

struct PacerStatus {
    bool supported_build = false;
    bool prefix_ok = false;
    bool installed = false;
};

PacerStatus InitializePacer(const PacerConfig& config);

PacerStatus GetPacerStatus();

void ShutdownPacer();

bool TestInstallPacerHook(void* image_base);

void TestUninstallPacerHook();

bool TestPacerObserve(std::uint32_t caller_rva, std::uint32_t interval);

void TestPacerReset();

bool TestPacerConvert(std::uint64_t count, std::uint64_t frequency, std::uint64_t& nanoseconds);

}  // namespace vic3::pacer
