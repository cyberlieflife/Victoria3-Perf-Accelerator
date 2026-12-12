#pragma once

#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

namespace vic3::hook {

class IatHookManager {
public:
    bool Install(HMODULE module, std::wstring_view module_name, std::string_view function_name,
                 void* detour, void** original);

    void Uninstall();

    bool Empty() const;

    size_t Count() const;

private:
    struct Hook {
        void** slot = nullptr;
        void* original = nullptr;
        void* detour = nullptr;
    };

    std::vector<Hook> hooks_;
};

}  // namespace vic3::hook
