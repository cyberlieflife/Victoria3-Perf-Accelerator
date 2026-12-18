#include "common/pe_image.h"

#include <algorithm>
#include <cwchar>
#include <cstring>
#include <iterator>
#include <memory>

namespace vic3::pe {

namespace {

struct ImageLayout {
    const IMAGE_NT_HEADERS64* nt = nullptr;
};

bool ParseImage(const void* image, ImageLayout& output) {
    if (image == nullptr) {
        return false;
    }
    const auto* dos = static_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
        static_cast<const std::uint8_t*>(image) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    output.nt = nt;
    return true;
}

const IMAGE_IMPORT_DESCRIPTOR* ImportDescriptors(const IMAGE_NT_HEADERS64& nt, const void* image) {
    const std::uint32_t rva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (rva == 0) {
        return nullptr;
    }
    return reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
        static_cast<const std::uint8_t*>(image) + rva);
}

const std::uint8_t* RawRvaToPointer(const void* image, const IMAGE_NT_HEADERS64& nt, std::uint32_t rva) {
    const auto* bytes = static_cast<const std::uint8_t*>(image);
    if (rva < nt.OptionalHeader.SizeOfHeaders) {
        return bytes + rva;
    }
    const auto* section = IMAGE_FIRST_SECTION(&nt);
    for (WORD index = 0; index < nt.FileHeader.NumberOfSections; ++index, ++section) {
        const std::uint32_t virtual_size = (std::max)(section->Misc.VirtualSize, section->SizeOfRawData);
        if (rva < section->VirtualAddress || rva >= section->VirtualAddress + virtual_size) {
            continue;
        }
        const std::uint32_t offset = rva - section->VirtualAddress;
        if (offset >= section->SizeOfRawData) {
            return nullptr;
        }
        return bytes + section->PointerToRawData + offset;
    }
    return nullptr;
}

std::string ImportNameFromThunk(const IMAGE_THUNK_DATA64& thunk, const void* image) {
    if (IMAGE_SNAP_BY_ORDINAL64(thunk.u1.Ordinal)) {
        return "#" + std::to_string(IMAGE_ORDINAL64(thunk.u1.Ordinal));
    }
    const auto* name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
        static_cast<const std::uint8_t*>(image) + thunk.u1.AddressOfData);
    return std::string(name->Name);
}

std::string NarrowPath(const wchar_t* path) {
    if (path == nullptr || path[0] == L'\0') {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path, -1, result.data(), bytes, nullptr, nullptr);
    result.resize(static_cast<size_t>(bytes - 1));
    return result;
}

void FillModuleInfo(const IMAGE_NT_HEADERS64& nt, const void* image, std::string_view path, ModuleInfo& output) {
    output.base = image;
    output.image_size = nt.OptionalHeader.SizeOfImage;
    output.timestamp = nt.FileHeader.TimeDateStamp;
    output.checksum = nt.OptionalHeader.CheckSum;
    output.machine = nt.FileHeader.Machine;
    output.path.assign(path);
}

}  // namespace

bool InspectImage(const void* image, std::string_view path, ModuleInfo& output) {
    ImageLayout layout{};
    if (!ParseImage(image, layout)) {
        return false;
    }
    FillModuleInfo(*layout.nt, image, path, output);
    return true;
}

bool InspectModule(HMODULE module, ModuleInfo& output) {
    ImageLayout layout{};
    if (module == nullptr || !ParseImage(module, layout)) {
        return false;
    }
    wchar_t module_path[MAX_PATH]{};
    GetModuleFileNameW(module, module_path, static_cast<DWORD>(std::size(module_path)));
    FillModuleInfo(*layout.nt, module, NarrowPath(module_path), output);
    return true;
}

bool InspectFile(const std::wstring& path, ModuleInfo& output, DWORD* error_code) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error_code != nullptr) {
            *error_code = GetLastError();
        }
        return false;
    }

    LARGE_INTEGER size{};
    bool result = GetFileSizeEx(file, &size) != FALSE && size.QuadPart >= sizeof(IMAGE_DOS_HEADER);
    DWORD last_error = result ? ERROR_SUCCESS : GetLastError();
    HANDLE mapping = result
        ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)
        : nullptr;
    if (result && mapping == nullptr) {
        last_error = GetLastError();
    }
    const void* image = mapping != nullptr
        ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)
        : nullptr;
    if (mapping != nullptr && image == nullptr) {
        last_error = GetLastError();
    }
    if (image != nullptr) {
        result = InspectImage(image, NarrowPath(path.c_str()), output);
        if (!result) {
            last_error = ERROR_BAD_EXE_FORMAT;
        }
        UnmapViewOfFile(image);
    } else {
        result = false;
    }
    if (mapping != nullptr) {
        CloseHandle(mapping);
    }
    CloseHandle(file);
    if (error_code != nullptr) {
        *error_code = result ? ERROR_SUCCESS : last_error;
    }
    return result;
}

std::vector<ImportedFunction> EnumerateImports(HMODULE module) {
    std::vector<ImportedFunction> result;
    ImageLayout layout{};
    if (module == nullptr || !ParseImage(module, layout)) {
        return result;
    }

    const IMAGE_IMPORT_DESCRIPTOR* descriptor = ImportDescriptors(*layout.nt, module);
    if (descriptor == nullptr) {
        return result;
    }

    const std::uint8_t* image = static_cast<const std::uint8_t*>(static_cast<const void*>(module));
    for (; descriptor->Name != 0; ++descriptor) {
        const char* module_name = reinterpret_cast<const char*>(image + descriptor->Name);
        const IMAGE_THUNK_DATA64* original = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
            image + (descriptor->OriginalFirstThunk != 0 ? descriptor->OriginalFirstThunk : descriptor->FirstThunk));
        for (size_t index = 0; original[index].u1.AddressOfData != 0; ++index) {
            ImportedFunction entry{};
            entry.module.assign(module_name, module_name + std::strlen(module_name));
            entry.name = ImportNameFromThunk(original[index], image);
            entry.slot = reinterpret_cast<void**>(const_cast<std::uint8_t*>(image) +
                                                  descriptor->FirstThunk + index * sizeof(void*));
            result.push_back(std::move(entry));
        }
    }
    return result;
}

std::vector<ImportName> EnumerateImportNames(const void* image_pointer) {
    std::vector<ImportName> result;
    ImageLayout layout{};
    if (!ParseImage(image_pointer, layout)) {
        return result;
    }

    const std::uint32_t import_rva =
        layout.nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (import_rva == 0) {
        return result;
    }
    const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(
        RawRvaToPointer(image_pointer, *layout.nt, import_rva));
    if (descriptor == nullptr) {
        return result;
    }

    for (; descriptor->Name != 0; ++descriptor) {
        const std::uint32_t thunk_rva =
            descriptor->OriginalFirstThunk != 0 ? descriptor->OriginalFirstThunk : descriptor->FirstThunk;
        const auto* original = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
            RawRvaToPointer(image_pointer, *layout.nt, thunk_rva));
        const char* module_name = reinterpret_cast<const char*>(
            RawRvaToPointer(image_pointer, *layout.nt, descriptor->Name));
        if (original == nullptr || module_name == nullptr) {
            continue;
        }
        for (size_t index = 0; original[index].u1.AddressOfData != 0; ++index) {
            std::string function_name;
            if (IMAGE_SNAP_BY_ORDINAL64(original[index].u1.Ordinal)) {
                function_name = "#" + std::to_string(IMAGE_ORDINAL64(original[index].u1.Ordinal));
            } else {
                const auto* import_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                    RawRvaToPointer(image_pointer, *layout.nt,
                                    static_cast<std::uint32_t>(original[index].u1.AddressOfData)));
                if (import_name == nullptr) {
                    break;
                }
                function_name.assign(import_name->Name);
            }
            result.push_back(ImportName{
                std::wstring(module_name, module_name + std::strlen(module_name)),
                std::move(function_name)});
        }
    }
    return result;
}

bool GetSection(const void* image, bool loaded, std::string_view name, SectionRange& output) {
    ImageLayout layout{};
    if (image == nullptr || !ParseImage(image, layout) || name.size() > 8) {
        return false;
    }
    const auto* section = IMAGE_FIRST_SECTION(layout.nt);
    for (WORD index = 0; index < layout.nt->FileHeader.NumberOfSections; ++index, ++section) {
        char section_name[9]{};
        std::memcpy(section_name, section->Name, 8);
        if (name != section_name) {
            continue;
        }
        const std::uint8_t* bytes = loaded
            ? static_cast<const std::uint8_t*>(image) + section->VirtualAddress
            : RawRvaToPointer(image, *layout.nt, section->VirtualAddress);
        if (bytes == nullptr) {
            return false;
        }
        output.data = bytes;
        output.rva = section->VirtualAddress;
        output.size = loaded ? section->Misc.VirtualSize : section->SizeOfRawData;
        return output.size != 0;
    }
    return false;
}

std::vector<FunctionRange> EnumerateFunctions(const void* image, bool loaded) {
    std::vector<FunctionRange> result;
    SectionRange pdata{};
    if (!GetSection(image, loaded, ".pdata", pdata)) {
        return result;
    }
    const size_t count = pdata.size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
    const auto* entries = reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(pdata.data);
    for (size_t index = 0; index < count; ++index) {
        if (entries[index].BeginAddress < entries[index].EndAddress &&
            entries[index].BeginAddress != 0) {
            result.push_back(FunctionRange{
                entries[index].BeginAddress,
                entries[index].EndAddress,
            });
        }
    }
    return result;
}

bool FindFunction(const void* image, bool loaded, std::uint32_t rva,
                  FunctionRange& output) {
    if (image == nullptr || rva == 0) {
        return false;
    }
    for (const auto& function : EnumerateFunctions(image, loaded)) {
        if (function.begin_rva <= rva && rva < function.end_rva) {
            output = function;
            return true;
        }
    }
    return false;
}

std::vector<RelativeCall> DecodeRelativeCalls(const std::uint8_t* code,
                                               std::size_t size,
                                               std::uint32_t begin_rva) {
    std::vector<RelativeCall> result;
    if (code == nullptr || size < 5) {
        return result;
    }
    for (std::size_t offset = 0; offset + 5 <= size; ++offset) {
        if (code[offset] != 0xE8) {
            continue;
        }
        std::int32_t displacement = 0;
        std::memcpy(&displacement, code + offset + 1, sizeof(displacement));
        const std::uint32_t instruction_rva =
            begin_rva + static_cast<std::uint32_t>(offset);
        result.push_back(RelativeCall{
            instruction_rva,
            instruction_rva + 5 + static_cast<std::uint32_t>(displacement),
        });
    }
    return result;
}

void** FindIatSlot(HMODULE module, std::wstring_view module_name, std::string_view function_name) {
    for (const auto& entry : EnumerateImports(module)) {
        if (_wcsicmp(entry.module.c_str(), std::wstring(module_name).c_str()) == 0 &&
            entry.name == function_name) {
            return entry.slot;
        }
    }
    return nullptr;
}

}  // namespace vic3::pe
