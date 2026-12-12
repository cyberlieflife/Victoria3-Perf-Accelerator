#include "common/function_hook.h"

#include "MinHook.h"

namespace vic3::hook {

FunctionHookManager::~FunctionHookManager() {
    Uninstall();
}

bool FunctionHookManager::Initialize() {
    if (initialized_) {
        return true;
    }
    const MH_STATUS status = MH_Initialize();
    if (status == MH_ERROR_ALREADY_INITIALIZED) {
        initialized_ = true;
        return true;
    }
    if (status != MH_OK) {
        return false;
    }
    initialized_ = true;
    owns_minhook_ = true;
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
    if (initialized_ && owns_minhook_) {
        MH_Uninitialize();
    }
    initialized_ = false;
    owns_minhook_ = false;
}

size_t FunctionHookManager::Count() const {
    return targets_.size();
}

}  // namespace vic3::hook
