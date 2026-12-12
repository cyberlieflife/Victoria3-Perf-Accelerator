#include "plugin/critical_section_tune.h"

#include "common/iat_hook.h"

#include <atomic>

namespace vic3::sync {

namespace {

using InitializeCriticalSectionFn = void(WINAPI*)(LPCRITICAL_SECTION);
using InitializeCriticalSectionExFn = BOOL(WINAPI*)(LPCRITICAL_SECTION, DWORD, DWORD);

struct State {
    Status status{};
    std::atomic<std::uint64_t> sections_tuned{0};
};

State g_state{};
vic3::hook::IatHookManager g_hooks;
InitializeCriticalSectionFn g_original_initialize = nullptr;
InitializeCriticalSectionExFn g_original_initialize_ex = nullptr;

void ApplySpinCount(LPCRITICAL_SECTION section) {
    SetCriticalSectionSpinCount(section, g_state.status.spin_count);
    g_state.sections_tuned.fetch_add(1, std::memory_order_relaxed);
}

void WINAPI HookInitializeCriticalSection(LPCRITICAL_SECTION section) {
    g_original_initialize(section);
    ApplySpinCount(section);
}

BOOL WINAPI HookInitializeCriticalSectionEx(LPCRITICAL_SECTION section,
                                            DWORD, DWORD flags) {
    const BOOL result = g_original_initialize_ex(
        section, g_state.status.spin_count, flags);
    if (result) {
        g_state.sections_tuned.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

}  // namespace

Status Initialize(const Config& config) {
    g_state.status = {};
    g_state.status.spin_count = config.spin_count;
    if (config.spin_count == 0) {
        return g_state.status;
    }

    HMODULE host = GetModuleHandleW(nullptr);
    g_state.status.initialize_hooked = g_hooks.Install(
        host, L"kernel32.dll", "InitializeCriticalSection",
        reinterpret_cast<void*>(&HookInitializeCriticalSection),
        reinterpret_cast<void**>(&g_original_initialize));
    g_state.status.initialize_ex_hooked = g_hooks.Install(
        host, L"kernel32.dll", "InitializeCriticalSectionEx",
        reinterpret_cast<void*>(&HookInitializeCriticalSectionEx),
        reinterpret_cast<void**>(&g_original_initialize_ex));
    return GetStatus();
}

Status GetStatus() {
    Status status = g_state.status;
    status.sections_tuned =
        g_state.sections_tuned.load(std::memory_order_relaxed);
    return status;
}

void Shutdown() {
    g_hooks.Uninstall();
    g_original_initialize = nullptr;
    g_original_initialize_ex = nullptr;
    g_state.status = {};
    g_state.sections_tuned.store(0, std::memory_order_relaxed);
}

}  // namespace vic3::sync

extern "C" uint32_t WINAPI Vic3PerfGetSyncTuneSpinCount() {
    return vic3::sync::GetStatus().spin_count;
}

extern "C" uint32_t WINAPI Vic3PerfGetSyncTuneFlags() {
    const auto status = vic3::sync::GetStatus();
    return (status.spin_count != 0 ? 1u : 0u) |
        (status.initialize_hooked ? 2u : 0u) |
        (status.initialize_ex_hooked ? 4u : 0u);
}

extern "C" uint64_t WINAPI Vic3PerfGetSyncTuneCounter(uint32_t index) {
    const auto status = vic3::sync::GetStatus();
    return index == 0 ? status.sections_tuned : 0;
}
