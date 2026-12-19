#include "plugin/frame_pacer.h"

#include "common/function_hook.h"
#include "common/pe_image.h"

#include <windows.h>
#include <intrin.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace vic3::pacer {

namespace {

constexpr std::uint32_t kClockRva = 0x682060;
constexpr std::uint32_t kSpinClockReturnRva = 0x37C0BEC;
constexpr std::uint32_t kBuildTimestamp = 0x6B0D428D;
constexpr std::uint32_t kBuildImageSize = 0x612F000;
constexpr std::uint32_t kBuildChecksum = 0x05FCB40A;
constexpr std::array<std::uint8_t, 16> kClockPrefix{{
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
    0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0x62, 0xE7,
}};

using ClockFunction = void*(WINAPI*)(void*);

struct State {
    PacerConfig config{};
    PacerStatus status{};
    ClockFunction original = nullptr;
    std::uintptr_t image_base = 0;
    std::uint64_t cached_frequency = 0;
};

State g_state{};
vic3::hook::FunctionHookManager g_hook;
thread_local std::uint32_t g_clock_calls = 0;

bool ObserveYield(std::uint32_t caller_rva, std::uint32_t interval) {
    if (interval == 0 || caller_rva != kSpinClockReturnRva) {
        return false;
    }
    ++g_clock_calls;
    if (g_clock_calls < interval) {
        return false;
    }
    g_clock_calls = 0;
    return true;
}

// Caches the invariant QPF value: at 10 MHz a counter tick is exactly 100 ns.
bool ConvertFast(std::uint64_t count, std::uint64_t frequency, std::uint64_t& nanoseconds) {
    if (frequency != 10000000ull) {
        return false;
    }
    nanoseconds = count * 100ull;
    return true;
}

// Reads the cached-frequency clock and yields only when the caller is the frame-limiter spin loop.
void* WINAPI HookClock(void* out) {
    std::uint64_t converted = 0;
    void* result = nullptr;
    if (out != nullptr && g_state.cached_frequency == 10000000ull) {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        if (ConvertFast(static_cast<std::uint64_t>(counter.QuadPart),
                        g_state.cached_frequency, converted)) {
            *static_cast<std::uint64_t*>(out) = converted;
            result = out;
        } else {
            result = g_state.original(out);
        }
    } else {
        result = g_state.original(out);
    }
    const auto returned = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const std::uintptr_t delta = returned - g_state.image_base;
    if (delta < 0x100000000ull &&
        ObserveYield(static_cast<std::uint32_t>(delta), g_state.config.yield_interval)) {
        SwitchToThread();
    }
    return result;
}

bool IsSupportedBuild(const vic3::pe::ModuleInfo& image) {
    return image.machine == IMAGE_FILE_MACHINE_AMD64 &&
        image.timestamp == kBuildTimestamp &&
        image.image_size == kBuildImageSize &&
        image.checksum == kBuildChecksum;
}

bool HasClockPrefix(const std::uint8_t* base) {
    return std::memcmp(base + kClockRva, kClockPrefix.data(), kClockPrefix.size()) == 0;
}

bool InstallOn(std::uint8_t* base) {
    if (!g_hook.Initialize() ||
        !g_hook.Create(base + kClockRva, reinterpret_cast<void*>(&HookClock),
                       reinterpret_cast<void**>(&g_state.original))) {
        return false;
    }
    g_state.image_base = reinterpret_cast<std::uintptr_t>(base);
    LARGE_INTEGER frequency{};
    g_state.cached_frequency = QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0
        ? static_cast<std::uint64_t>(frequency.QuadPart) : 0;
    if (!g_hook.Enable()) {
        g_hook.Uninstall();
        g_state.original = nullptr;
        g_state.image_base = 0;
        return false;
    }
    g_state.status.installed = true;
    return true;
}

}  // namespace

PacerStatus InitializePacer(const PacerConfig& config) {
    ShutdownPacer();
    g_state.config = config;
    if (config.yield_interval == 0) {
        return g_state.status;
    }
    vic3::pe::ModuleInfo image{};
    if (!vic3::pe::InspectModule(GetModuleHandleW(nullptr), image) ||
        !IsSupportedBuild(image)) {
        return g_state.status;
    }
    g_state.status.supported_build = true;
    auto* base = static_cast<std::uint8_t*>(const_cast<void*>(image.base));
    if (!HasClockPrefix(base)) {
        return g_state.status;
    }
    g_state.status.prefix_ok = true;
    InstallOn(base);
    return g_state.status;
}

PacerStatus GetPacerStatus() {
    return g_state.status;
}

void ShutdownPacer() {
    g_hook.Uninstall();
    g_state.config = {};
    g_state.status = {};
    g_state.original = nullptr;
    g_state.image_base = 0;
    g_state.cached_frequency = 0;
}

bool TestInstallPacerHook(void* image_base) {
    ShutdownPacer();
    if (image_base == nullptr) {
        return false;
    }
    auto* base = static_cast<std::uint8_t*>(image_base);
    if (!HasClockPrefix(base)) {
        return false;
    }
    g_state.status.prefix_ok = true;
    return InstallOn(base);
}

void TestUninstallPacerHook() {
    ShutdownPacer();
}

bool TestPacerObserve(std::uint32_t caller_rva, std::uint32_t interval) {
    return ObserveYield(caller_rva, interval);
}

void TestPacerReset() {
    g_clock_calls = 0;
}

bool TestPacerConvert(std::uint64_t count, std::uint64_t frequency, std::uint64_t& nanoseconds) {
    return ConvertFast(count, frequency, nanoseconds);
}

}  // namespace vic3::pacer
