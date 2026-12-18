#include "common/pe_image.h"
#include "common/win32_utils.h"
#include "vic3/zlib_resolver.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

const std::set<std::string> kInterestingImports = {
    "CreateFileW",
    "CreateFileA",
    "GetFileAttributesExW",
    "GetFileAttributesA",
    "FindFirstFileW",
    "FindFirstFileExW",
    "FindNextFileW",
    "FindClose",
    "ReadFile",
    "SwitchToThread",
    "SetThreadDescription",
    "D3D11CreateDevice",
    "CreateDXGIFactory1",
    "D3DCompile",
    "VerQueryValueA",
};

std::string ReadUtf8Text(const std::wstring& path) {
    std::ifstream stream(path, std::ios::binary);
    return stream ? std::string(std::istreambuf_iterator<char>(stream), {}) : std::string{};
}

std::string Trim(std::string value) {
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ')) {
        value.pop_back();
    }
    return value;
}

std::string WideToAscii(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, result.data(), bytes, nullptr, nullptr);
    result.resize(static_cast<size_t>(bytes - 1));
    return result;
}

bool InspectTasks(const void* mapped, const vic3::pe::ModuleInfo& image, LONGLONG size) {
    if (image.machine != IMAGE_FILE_MACHINE_AMD64 || image.timestamp != 0x6B0D428D ||
        image.image_size != 0x612F000 || image.checksum != 0x05FCB40A || size != 100431480) {
        std::puts("simulation: unsupported build");
        return false;
    }
    struct Task {
        const char* name;
        unsigned entry;
        unsigned expected_begin;
        unsigned expected_end;
        bool thunk;
    };
    constexpr Task tasks[] = {
        {"RecalculateModifierNodes", 0x147E6E0, 0x147E6E0, 0x147E885, false},
        {"UpdatePopGrowth", 0xE8B1F0, 0xE8B1F0, 0xE8B230, true},
        {"UpdateEmployment", 0xDDE8E0, 0xDDE8E0, 0xDDEB0B, false},
        {"ProcessEconomicMigration", 0x1590A00, 0x1590A00, 0x1590A0A, false},
        {"UpdateWorldMarket", 0x1050EC0, 0x1050EC0, 0x1050F02, false},
        {"PrepareNavyAIData", 0x16B0220, 0x16B0220, 0x16B03C1, false},
        {"UpdateAI", 0x165C4C0, 0x165C4C0, 0x165C657, false},
    };
    const auto* bytes = static_cast<const unsigned char*>(mapped);
    vic3::pe::SectionRange text{};
    if (!vic3::pe::GetSection(mapped, false, ".text", text)) {
        std::puts("simulation: text section missing");
        return false;
    }
    const auto text_offset = static_cast<std::size_t>(
        text.data - static_cast<const std::uint8_t*>(mapped));
    constexpr unsigned char sort_prefix[] = {
        0x48, 0x89, 0x5C, 0x24, 0x18, 0x4C, 0x89, 0x4C,
        0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48,
    };
    if (0x1079DC0 < text.rva ||
        static_cast<std::size_t>(0x1079DC0 - text.rva) + sizeof(sort_prefix) >
            text.size ||
        std::memcmp(bytes + text_offset + (0x1079DC0 - text.rva),
                    sort_prefix, sizeof(sort_prefix)) != 0) {
        std::puts("simulation: sort prefix mismatch");
        return false;
    }
    std::puts("StablePointerSort candidate_rva=0x1079DC0");
    for (const auto& task : tasks) {
        vic3::pe::FunctionRange function{};
        if (!vic3::pe::FindFunction(mapped, false, task.entry, function)) {
            std::printf("%s candidate_rva=0x%X function=thunk\n",
                        task.name, task.entry);
            if (!task.thunk) {
                return false;
            }
            continue;
        }
        if (!task.thunk &&
            (function.begin_rva != task.expected_begin ||
             function.end_rva != task.expected_end)) {
            std::printf("%s candidate_rva=0x%X unexpected=0x%X-0x%X\n",
                        task.name, task.entry, function.begin_rva,
                        function.end_rva);
            return false;
        }
        std::printf("%s candidate_rva=0x%X begin=0x%X end=0x%X size=%u\n",
                    task.name, task.entry, function.begin_rva,
                    function.end_rva, function.end_rva - function.begin_rva);
        if (function.begin_rva < text.rva ||
            function.end_rva - text.rva > text.size) {
            continue;
        }
        const auto calls = vic3::pe::DecodeRelativeCalls(
            bytes + text_offset + (function.begin_rva - text.rva),
            function.end_rva - function.begin_rva, function.begin_rva);
        for (const auto& call : calls) {
            vic3::pe::FunctionRange target_range{};
            if (vic3::pe::FindFunction(mapped, false, call.target_rva,
                                       target_range)) {
                std::printf("%s call_rva=0x%X target_rva=0x%X "
                            "target_begin=0x%X target_end=0x%X target_size=%u\n",
                            task.name, call.instruction_rva, call.target_rva,
                            target_range.begin_rva, target_range.end_rva,
                            target_range.end_rva - target_range.begin_rva);
            } else {
                std::printf("%s call_rva=0x%X target_rva=0x%X target=thunk\n",
                            task.name, call.instruction_rva, call.target_rva);
            }
        }
    }
    return true;
}

void PrintUsage() {
    std::puts("usage: vic3_probe [--exe path] [--game-root path] [--zlib] [--simulation]");
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring exe_path = L"D:\\Steam\\steamapps\\common\\Victoria 3\\binaries\\victoria3.exe";
    std::wstring game_root = L"D:\\Steam\\steamapps\\common\\Victoria 3";
    bool resolve_zlib = false;
    bool simulation = false;
    for (int index = 1; index < argc; ++index) {
        if (std::wstring(argv[index]) == L"--exe" && index + 1 < argc) {
            exe_path = argv[++index];
        } else if (std::wstring(argv[index]) == L"--game-root" && index + 1 < argc) {
            game_root = argv[++index];
        } else if (std::wstring(argv[index]) == L"--simulation") {
            simulation = true;
        } else if (std::wstring(argv[index]) == L"--zlib") {
            resolve_zlib = true;
        } else {
            PrintUsage();
            return 2;
        }
    }

    vic3::pe::ModuleInfo image{};
    DWORD inspect_error = ERROR_SUCCESS;
    if (!vic3::pe::InspectFile(exe_path, image, &inspect_error)) {
        std::fprintf(stderr, "could not parse PE: %ls error=%u\n", exe_path.c_str(), inspect_error);
        return 1;
    }

    std::puts("[victoria3.exe]");
    std::printf("path=%s\n", image.path.c_str());
    std::printf("machine=%u (%s)\n", image.machine,
                image.machine == IMAGE_FILE_MACHINE_AMD64 ? "amd64" : "unexpected");
    std::printf("image_size=0x%X\n", image.image_size);
    std::printf("timestamp=0x%08X\n", image.timestamp);
    std::printf("checksum=0x%08X\n", image.checksum);

    DWORD ignored = 0;
    const DWORD version_size = GetFileVersionInfoSizeW(exe_path.c_str(), &ignored);
    std::printf("version_resource_bytes=%u\n", version_size);

    const std::string branch = Trim(ReadUtf8Text(vic3::win32::JoinPath(game_root, L"caligula_branch.txt")));
    const std::string revision = Trim(ReadUtf8Text(vic3::win32::JoinPath(game_root, L"caligula_rev.txt")));
    const std::string app_id = Trim(ReadUtf8Text(vic3::win32::JoinPath(game_root, L"steam_appid.txt")));
    std::printf("branch=%s\n", branch.c_str());
    std::printf("revision=%s\n", revision.c_str());
    std::printf("app_id=%s\n", app_id.c_str());

    HANDLE file = CreateFileW(exe_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 1;
    }
    LARGE_INTEGER file_size{};
    GetFileSizeEx(file, &file_size);
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    const void* mapped = mapping != nullptr ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (mapped == nullptr) {
        CloseHandle(mapping);
        CloseHandle(file);
        return 1;
    }

    const auto imports = vic3::pe::EnumerateImportNames(mapped);
    std::printf("import_count=%zu\n", imports.size());
    std::puts("[relevant_imports]");
    for (const auto& entry : imports) {
        if (kInterestingImports.find(entry.name) != kInterestingImports.end()) {
            const std::string module = WideToAscii(entry.module);
            std::printf("%s!%s\n", module.c_str(), entry.name.c_str());
        }
    }

    int unresolved = 0;
    if (simulation && !InspectTasks(mapped, image, file_size.QuadPart)) {
        std::puts("simulation: task validation failed");
        ++unresolved;
    }
    if (resolve_zlib) {
        std::puts("[zlib_functions]");
        const auto resolutions = vic3::zlib::ResolveFunctions(mapped, false);
        for (const auto& resolution : resolutions) {
            if (!resolution.Resolved()) {
                ++unresolved;
            }
            std::printf("%s expected_size=%u candidates=%zu", resolution.name.c_str(),
                        resolution.expected_size, resolution.rvas.size());
            for (const std::uint32_t rva : resolution.rvas) {
                std::printf(" rva=0x%X", rva);
            }
            std::puts(resolution.Resolved() ? " status=resolved" : " status=unresolved");
        }
    }

    UnmapViewOfFile(mapped);
    CloseHandle(mapping);
    CloseHandle(file);
    std::printf("file_size=%lld\n", static_cast<long long>(file_size.QuadPart));
    return unresolved == 0 ? 0 : 1;
}
