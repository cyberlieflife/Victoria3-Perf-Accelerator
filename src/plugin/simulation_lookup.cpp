#include "plugin/simulation_lookup.h"

#include "common/function_hook.h"
#include "common/pe_image.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>

namespace vic3::lookup {

namespace {

constexpr std::uint32_t kTargetRva = 0x850830;
constexpr std::uint32_t kDefaultSlotRva = 0x46B3A70;
constexpr std::uint32_t kBuildTimestamp = 0x6B0D428D;
constexpr std::uint32_t kBuildImageSize = 0x612F000;
constexpr std::uint32_t kBuildChecksum = 0x05FCB40A;
constexpr std::size_t kEntryBytes = 24;
constexpr std::array<std::uint8_t, 16> kFunctionPrefix{{
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x7C,
    0x24, 0x10, 0x4C, 0x8B, 0x59, 0x08, 0x4C, 0x8B,
}};

using LookupFunction = void*(WINAPI*)(void*, std::uint64_t*, std::uint16_t);

struct State {
    LookupStatus status{};
    void* target = nullptr;
    LookupFunction original = nullptr;
    const std::uint64_t* default_value = nullptr;
};

State g_state{};
vic3::hook::FunctionHookManager g_hook;

std::uint32_t HashKey(std::uint16_t key) {
    std::uint32_t hash = (0x811c9dc5u ^ (key & 0xFFu)) * 0x01000193u;
    return (hash ^ (key >> 8)) * 0x01000193u;
}

// Equivalent lookup: 16-bit FNV-1a, linear probe bounded by each slot's limit,
// value at slot+0x10 and the static default slot when the chain misses.
void* WINAPI HookLookup(void* self, std::uint64_t* out, std::uint16_t key) {
    const auto* object = static_cast<const std::uint8_t*>(self);
    const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(object + 8);
    const std::int64_t mask = *reinterpret_cast<const std::int32_t*>(object + 0x14);
    const std::uint64_t index =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(
            static_cast<std::int32_t>(HashKey(key)))) &
        static_cast<std::uint64_t>(mask);
    const std::uint8_t* entry = entries + index * kEntryBytes;
    std::uint8_t probe = 1;
    if (entry[4] >= probe) {
        for (;;) {
            if (*reinterpret_cast<const std::uint16_t*>(entry + 8) == key) {
                const std::uint8_t* const end = entries +
                    (static_cast<std::uint64_t>(mask) + object[0x18] + 1) * kEntryBytes;
                if (entry != end) [[likely]] {
                    *out = *reinterpret_cast<const std::uint64_t*>(entry + 0x10);
                } else {
                    *out = *g_state.default_value;
                }
                return out;
            }
            entry += kEntryBytes;
            ++probe;
            if (probe > entry[4]) {
                break;
            }
        }
    }
    *out = *g_state.default_value;
    return out;
}

bool IsSupportedBuild(const vic3::pe::ModuleInfo& image) {
    return image.machine == IMAGE_FILE_MACHINE_AMD64 &&
        image.timestamp == kBuildTimestamp &&
        image.image_size == kBuildImageSize &&
        image.checksum == kBuildChecksum;
}

bool HasTargetPrefix(const std::uint8_t* base) {
    return std::memcmp(base + kTargetRva, kFunctionPrefix.data(),
                       kFunctionPrefix.size()) == 0;
}

bool InstallOn(std::uint8_t* base) {
    if (!g_hook.Initialize() ||
        !g_hook.Create(base + kTargetRva, reinterpret_cast<void*>(&HookLookup),
                       reinterpret_cast<void**>(&g_state.original))) {
        return false;
    }
    g_state.default_value =
        reinterpret_cast<const std::uint64_t*>(base + kDefaultSlotRva);
    if (!g_hook.Enable()) {
        g_state.default_value = nullptr;
        g_hook.Uninstall();
        g_state.original = nullptr;
        return false;
    }
    g_state.target = base + kTargetRva;
    g_state.status.installed = true;
    return true;
}

}  // namespace

LookupStatus InitializeLookup(const LookupConfig& config) {
    ShutdownLookup();
    if (!config.enabled) {
        return g_state.status;
    }
    vic3::pe::ModuleInfo image{};
    if (!vic3::pe::InspectModule(GetModuleHandleW(nullptr), image) ||
        !IsSupportedBuild(image)) {
        return g_state.status;
    }
    g_state.status.supported_build = true;
    auto* base = static_cast<std::uint8_t*>(const_cast<void*>(image.base));
    if (!HasTargetPrefix(base)) {
        return g_state.status;
    }
    g_state.status.prefix_ok = true;
    InstallOn(base);
    return g_state.status;
}

LookupStatus GetLookupStatus() {
    return g_state.status;
}

void ShutdownLookup() {
    g_hook.Uninstall();
    g_state.status = {};
    g_state.target = nullptr;
    g_state.original = nullptr;
    g_state.default_value = nullptr;
}

bool TestInstallLookupHook(void* image_base) {
    ShutdownLookup();
    if (image_base == nullptr) {
        return false;
    }
    auto* base = static_cast<std::uint8_t*>(image_base);
    if (!HasTargetPrefix(base)) {
        return false;
    }
    g_state.status.prefix_ok = true;
    return InstallOn(base);
}

void TestUninstallLookupHook() {
    ShutdownLookup();
}

}  // namespace vic3::lookup
