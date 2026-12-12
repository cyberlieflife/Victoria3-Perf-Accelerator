#pragma once

#include <cstddef>
#include <vector>

namespace vic3::hook {

class FunctionHookManager {
public:
    FunctionHookManager() = default;
    ~FunctionHookManager();

    FunctionHookManager(const FunctionHookManager&) = delete;
    FunctionHookManager& operator=(const FunctionHookManager&) = delete;

    bool Initialize();
    bool Create(void* target, void* detour, void** original);
    bool Enable();
    void Uninstall();

    size_t Count() const;

private:
    std::vector<void*> targets_;
    bool initialized_ = false;
    bool enabled_ = false;
    bool owns_minhook_ = false;
};

}  // namespace vic3::hook
