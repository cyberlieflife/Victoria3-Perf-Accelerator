#include "common/function_hook.h"

#include "MinHook.h"

#include <atomic>

namespace vic3::hook {

namespace {

std::atomic<std::uint32_t> g_initialized_managers{0};

}  // namespace

FunctionHookManager::~FunctionHookManager() {
    Uninstall();
}

bool FunctionHookManager::Initialize() {
    if (initialized_) {
        return true;
    }
    const MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        return false;
    }
    g_initialized_managers.fetch_add(1, std::memory_order_relaxed);
    initialized_ = true;
    return true;
}

bool FunctionHookManager::Create(void* target, void* detour, void** original) {
    if (!initialized_ || enabled_ || target == nullptr || detour == nullptr ||
        original == nullptr) {
        return false;
    }
    if (MH_CreateHook(target, detour, original) != MH_OK) {
        return false;
    }
    targets_.push_back(target);
    return true;
}

bool FunctionHookManager::Enable() {
    if (!initialized_ || enabled_ || targets_.empty()) {
        return false;
    }
    for (size_t index = 0; index < targets_.size(); ++index) {
        if (MH_EnableHook(targets_[index]) == MH_OK) {
            continue;
        }
        for (size_t enabled = 0; enabled < index; ++enabled) {
            MH_DisableHook(targets_[enabled]);
        }
        return false;
    }
    enabled_ = true;
    return true;
}

void FunctionHookManager::Uninstall() {
    if (enabled_) {
        for (void* target : targets_) {
            MH_DisableHook(target);
        }
        enabled_ = false;
    }
    for (void* target : targets_) {
        MH_RemoveHook(target);
    }
    targets_.clear();
    if (initialized_) {
        const std::uint32_t remaining =
            g_initialized_managers.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (remaining == 0) {
            MH_Uninitialize();
        }
    }
    initialized_ = false;
}

size_t FunctionHookManager::Count() const {
    return targets_.size();
}

}  // namespace vic3::hook
