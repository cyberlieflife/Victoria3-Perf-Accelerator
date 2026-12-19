#pragma once

#include <cstdint>

namespace vic3::lookup {

struct LookupConfig {
    bool enabled = false;
};

struct LookupStatus {
    bool supported_build = false;
    bool prefix_ok = false;
    bool installed = false;
};

LookupStatus InitializeLookup(const LookupConfig& config);

LookupStatus GetLookupStatus();

void ShutdownLookup();

bool TestInstallLookupHook(void* image_base);

void TestUninstallLookupHook();

}  // namespace vic3::lookup
