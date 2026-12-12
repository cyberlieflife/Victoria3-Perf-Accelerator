#include "common/iat_hook.h"

#include "common/pe_image.h"

namespace vic3::hook {

namespace {

bool PatchPointer(void** slot, void* value) {
    if (slot == nullptr) {
        return false;
    }
    DWORD old_protection = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protection) == FALSE) {
        return false;
    }
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), value);
    FlushProcessWriteBuffers();
    VirtualProtect(slot, sizeof(void*), old_protection, &old_protection);
    return true;
}

}  // namespace

bool IatHookManager::Install(HMODULE module, std::wstring_view module_name, std::string_view function_name,
                             void* detour, void** original) {
    for (const auto& hook : hooks_) {
        if (hook.detour == detour) {
            *original = hook.original;
            return true;
        }
    }
    void** slot = pe::FindIatSlot(module, module_name, function_name);
    if (slot == nullptr || slot[0] == detour) {
        return false;
    }
    const Hook hook{slot, slot[0], detour};
    if (!PatchPointer(slot, detour)) {
        return false;
    }
    hooks_.push_back(hook);
    *original = hook.original;
    return true;
}

void IatHookManager::Uninstall() {
    const size_t count = hooks_.size();
    for (size_t index = 0; index < count; ++index) {
        const Hook& hook = hooks_[count - 1 - index];
        PatchPointer(hook.slot, hook.original);
    }
    hooks_.clear();
}

bool IatHookManager::Empty() const {
    return hooks_.empty();
}

size_t IatHookManager::Count() const {
    return hooks_.size();
}

}  // namespace vic3::hook
