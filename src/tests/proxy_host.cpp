#include "common/win32_utils.h"

#include <windows.h>
#include <winver.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>

namespace {

bool FileContains(const std::wstring& path, const std::string& expected) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    char buffer[8192]{};
    DWORD bytes_read = 0;
    const BOOL read = ReadFile(file, buffer, static_cast<DWORD>(std::size(buffer) - 1),
                               &bytes_read, nullptr) != FALSE;
    CloseHandle(file);
    if (!read) {
        return false;
    }
    const std::string contents(buffer, bytes_read);
    return contents.find(expected) != std::string::npos;
}

}  // namespace

int wmain() {
    const std::wstring directory = vic3::win32::GetModuleDirectory(nullptr);
    const std::wstring version_path = vic3::win32::JoinPath(directory, L"version.dll");
    HMODULE version = LoadLibraryW(version_path.c_str());
    if (version == nullptr) {
        std::fprintf(stderr, "failed to load proxy version.dll: %u\n", GetLastError());
        return 1;
    }

    using GetVersionSizeFn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    const auto get_version_size =
        reinterpret_cast<GetVersionSizeFn>(GetProcAddress(version, "GetFileVersionInfoSizeW"));
    if (get_version_size == nullptr) {
        std::fprintf(stderr, "proxy export is missing\n");
        return 2;
    }
    DWORD ignored = 0;
    const DWORD version_bytes =
        get_version_size(L"C:\\Windows\\System32\\kernel32.dll", &ignored);
    if (version_bytes == 0) {
        std::fprintf(stderr, "version proxy forwarding failed: %u\n", GetLastError());
        return 3;
    }

    const std::wstring log_path =
        vic3::win32::JoinPath(directory, L"plugins\\vic3_perf_accel.log");
    for (int attempt = 0; attempt < 30; ++attempt) {
        Sleep(100);
        if (FileContains(log_path, "[READY]")) {
            WIN32_FILE_ATTRIBUTE_DATA first{};
            WIN32_FILE_ATTRIBUTE_DATA second{};
            if (!GetFileAttributesExW(version_path.c_str(), GetFileExInfoStandard, &first) ||
                !GetFileAttributesExW(version_path.c_str(), GetFileExInfoStandard, &second) ||
                first.nFileSizeLow != second.nFileSizeLow ||
                first.ftLastWriteTime.dwLowDateTime != second.ftLastWriteTime.dwLowDateTime) {
                std::fprintf(stderr, "file metadata cache changed results: %u\n", GetLastError());
                return 4;
            }

            HANDLE handle = CreateFileW(version_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) {
                std::fprintf(stderr, "host file probe failed: %u\n", GetLastError());
                return 5;
            }
            CloseHandle(handle);
            std::puts("proxy host loaded the Victoria 3 accelerator");
            return 0;
        }
    }
    std::fprintf(stderr, "accelerator log did not reach READY\n");
    return 6;
}
