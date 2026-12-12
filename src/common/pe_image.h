#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vic3::pe {

struct ModuleInfo {
    const void* base = nullptr;
    std::uint32_t image_size = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t checksum = 0;
    std::uint16_t machine = 0;
    std::string path;
};

struct ImportedFunction {
    std::wstring module;
    std::string name;
    void** slot = nullptr;
};

struct ImportName {
    std::wstring module;
    std::string name;
};

bool InspectImage(const void* image, std::string_view path, ModuleInfo& output);

bool InspectModule(HMODULE module, ModuleInfo& output);

bool InspectFile(const std::wstring& path, ModuleInfo& output, DWORD* error_code = nullptr);

std::vector<ImportedFunction> EnumerateImports(HMODULE module);

std::vector<ImportName> EnumerateImportNames(const void* image);

void** FindIatSlot(HMODULE module, std::wstring_view module_name, std::string_view function_name);

}  // namespace vic3::pe
