#include "common/win32_utils.h"
#include "plugin/telemetry.h"
#include "vic3/zlib_observe.h"

#include <windows.h>
#include <winver.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>

namespace {

struct EnumerationResult {
    DWORD count = 0;
    WIN32_FIND_DATAW first{};
};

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

bool EnumerateWithFindFirstFileW(const std::wstring& pattern, EnumerationResult& result) {
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    result.first = data;
    result.count = 1;
    while (FindNextFileW(handle, &data)) {
        ++result.count;
    }
    const DWORD next_error = GetLastError();
    FindClose(handle);
    return next_error == ERROR_NO_MORE_FILES;
}

bool EnumerateWithFindFirstFileExW(const std::wstring& pattern, EnumerationResult& result) {
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                     FindExSearchNameMatch, nullptr, 0);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    result.first = data;
    result.count = 1;
    while (FindNextFileW(handle, &data)) {
        ++result.count;
    }
    const DWORD next_error = GetLastError();
    FindClose(handle);
    return next_error == ERROR_NO_MORE_FILES;
}

bool ExerciseStartupFileApis(const std::wstring& directory) {
    const std::wstring version_path = vic3::win32::JoinPath(directory, L"version.dll");
    WIN32_FILE_ATTRIBUTE_DATA first{};
    WIN32_FILE_ATTRIBUTE_DATA second{};
    const std::wstring missing =
        vic3::win32::JoinPath(directory, L"plugins\\vic3_missing_probe.bin");
    const std::wstring plugin_pattern =
        vic3::win32::JoinPath(directory, L"plugins\\*.dll");
    const std::wstring missing_pattern =
        vic3::win32::JoinPath(directory, L"plugins\\missing-*.bin");

    if (!GetFileAttributesExW(version_path.c_str(), GetFileExInfoStandard, &first) ||
        !GetFileAttributesExW(version_path.c_str(), GetFileExInfoStandard, &second) ||
        first.nFileSizeLow != second.nFileSizeLow ||
        first.ftLastWriteTime.dwLowDateTime != second.ftLastWriteTime.dwLowDateTime) {
        std::fprintf(stderr, "file metadata cache changed results: %u\n", GetLastError());
        return false;
    }

    WIN32_FILE_ATTRIBUTE_DATA missing_first{};
    WIN32_FILE_ATTRIBUTE_DATA missing_second{};
    const BOOL missing_result_first =
        GetFileAttributesExW(missing.c_str(), GetFileExInfoStandard, &missing_first);
    const DWORD missing_error_first = GetLastError();
    const BOOL missing_result_second =
        GetFileAttributesExW(missing.c_str(), GetFileExInfoStandard, &missing_second);
    const DWORD missing_error_second = GetLastError();
    if (missing_result_first || missing_result_second ||
        missing_error_first != missing_error_second) {
        std::fprintf(stderr, "negative metadata cache changed results\n");
        return false;
    }

    HANDLE handle = CreateFileW(version_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "host file probe failed: %u\n", GetLastError());
        return false;
    }
    CloseHandle(handle);

    EnumerationResult find_first{};
    EnumerationResult find_replay{};
    if (!EnumerateWithFindFirstFileW(plugin_pattern, find_first) ||
        !EnumerateWithFindFirstFileW(plugin_pattern, find_replay) ||
        find_first.count != find_replay.count ||
        _wcsicmp(find_first.first.cFileName, find_replay.first.cFileName) != 0) {
        std::fprintf(stderr, "FindFirstFileW listing cache changed results\n");
        return false;
    }

    WIN32_FIND_DATAW find_missing_data_first{};
    WIN32_FIND_DATAW find_missing_data_second{};
    const HANDLE find_missing_first =
        FindFirstFileW(missing_pattern.c_str(), &find_missing_data_first);
    const DWORD find_missing_error_first = GetLastError();
    const HANDLE find_missing_second =
        FindFirstFileW(missing_pattern.c_str(), &find_missing_data_second);
    const DWORD find_missing_error_second = GetLastError();
    if (find_missing_first != INVALID_HANDLE_VALUE ||
        find_missing_second != INVALID_HANDLE_VALUE ||
        find_missing_error_first != find_missing_error_second) {
        std::fprintf(stderr, "FindFirstFileW negative cache changed results\n");
        return false;
    }

    EnumerationResult find_ex_first{};
    EnumerationResult find_ex_replay{};
    if (!EnumerateWithFindFirstFileExW(plugin_pattern, find_ex_first) ||
        !EnumerateWithFindFirstFileExW(plugin_pattern, find_ex_replay) ||
        find_ex_first.count != find_ex_replay.count ||
        _wcsicmp(find_ex_first.first.cFileName, find_ex_replay.first.cFileName) != 0) {
        std::fprintf(stderr, "FindFirstFileExW listing cache changed results\n");
        return false;
    }

    WIN32_FIND_DATAW missing_ex_first{};
    WIN32_FIND_DATAW missing_ex_second{};
    const HANDLE find_ex_missing_first = FindFirstFileExW(
        missing_pattern.c_str(), FindExInfoBasic, &missing_ex_first,
        FindExSearchNameMatch, nullptr, 0);
    const DWORD find_ex_error_first = GetLastError();
    const HANDLE find_ex_missing_second = FindFirstFileExW(
        missing_pattern.c_str(), FindExInfoBasic, &missing_ex_second,
        FindExSearchNameMatch, nullptr, 0);
    const DWORD find_ex_error_second = GetLastError();
    if (find_ex_missing_first != INVALID_HANDLE_VALUE ||
        find_ex_missing_second != INVALID_HANDLE_VALUE ||
        find_ex_error_first != find_ex_error_second) {
        std::fprintf(stderr, "FindFirstFileExW negative cache changed results\n");
        return false;
    }
    return true;
}

bool CheckTelemetry() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        std::fprintf(stderr, "accelerator module is not loaded\n");
        return false;
    }
    using GetTelemetryFn = void(WINAPI*)(vic3::telemetry::Snapshot*);
    const auto get_telemetry = reinterpret_cast<GetTelemetryFn>(
        GetProcAddress(plugin, "Vic3PerfGetTelemetry"));
    if (get_telemetry == nullptr) {
        std::fprintf(stderr, "telemetry export is missing\n");
        return false;
    }
    vic3::telemetry::Snapshot snapshot{};
    get_telemetry(&snapshot);
    std::printf(
        "telemetry attribute=%llu/%llu directory=%llu/%llu listing=%llu/%llu/%llu "
        "sequential=%llu large_fetch=%llu\n",
        static_cast<unsigned long long>(snapshot.attribute_cache_hits),
        static_cast<unsigned long long>(snapshot.attribute_cache_misses),
        static_cast<unsigned long long>(snapshot.directory_miss_hits),
        static_cast<unsigned long long>(snapshot.directory_miss_misses),
        static_cast<unsigned long long>(snapshot.directory_listing_hits),
        static_cast<unsigned long long>(snapshot.directory_listing_stores),
        static_cast<unsigned long long>(snapshot.directory_listing_fallbacks),
        static_cast<unsigned long long>(snapshot.sequential_read_hints),
        static_cast<unsigned long long>(snapshot.large_fetch_hints));
    return snapshot.attribute_cache_hits != 0 && snapshot.attribute_cache_misses != 0 &&
           snapshot.directory_miss_hits != 0 && snapshot.directory_miss_misses != 0 &&
           snapshot.directory_listing_hits != 0 && snapshot.directory_listing_stores != 0 &&
           snapshot.sequential_read_hints != 0 && snapshot.large_fetch_hints != 0;
}

bool CheckCompressionTelemetry() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        return false;
    }
    using GetFn = void(WINAPI*)(vic3::zlib::ObserveSnapshot*);
    const auto get = reinterpret_cast<GetFn>(
        GetProcAddress(plugin, "Vic3PerfGetCompressionTelemetry"));
    if (get == nullptr) {
        return false;
    }
    vic3::zlib::ObserveSnapshot snapshot{};
    get(&snapshot);
    std::printf("compression mode=%u init=%llu deflate=%llu reset=%llu end=%llu "
                "first=%d/%d/%d\n",
                static_cast<unsigned>(snapshot.mode),
                static_cast<unsigned long long>(snapshot.init_calls),
                static_cast<unsigned long long>(snapshot.deflate_calls),
                static_cast<unsigned long long>(snapshot.reset_calls),
                static_cast<unsigned long long>(snapshot.end_calls),
                snapshot.first_level, snapshot.first_window_bits,
                snapshot.first_strategy);
    return true;
}

bool SetCurrentThreadDescription(PCWSTR description) {
    using Fn = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    const auto function = reinterpret_cast<Fn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"));
    return function != nullptr && SUCCEEDED(function(GetCurrentThread(), description));
}

DWORD WINAPI NamedWorkerProbeThread(void* parameter) {
    SetCurrentThreadDescription(static_cast<PCWSTR>(parameter));
    return 0;
}

bool CheckSchedulerTelemetry() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        return false;
    }
    using GetCapFn = uint32_t(WINAPI*)();
    using GetFlagsFn = uint32_t(WINAPI*)();
    using GetCounterFn = uint64_t(WINAPI*)(uint32_t);
    const auto get_cap = reinterpret_cast<GetCapFn>(
        GetProcAddress(plugin, "Vic3PerfGetSchedulerCap"));
    const auto get_flags = reinterpret_cast<GetFlagsFn>(
        GetProcAddress(plugin, "Vic3PerfGetSchedulerFlags"));
    const auto get_counter = reinterpret_cast<GetCounterFn>(
        GetProcAddress(plugin, "Vic3PerfGetSchedulerCounter"));
    if (get_cap == nullptr || get_flags == nullptr || get_counter == nullptr) {
        return false;
    }

    const uint32_t before_flags = get_flags();
    const uint32_t before_cap = get_cap();
    std::fflush(stdout);
    std::fprintf(stderr, "scheduler flags=%u cap=%u\n", before_flags, before_cap);
    if ((before_flags & 2u) == 0) {
        std::fputs("scheduler create hook is not initialized\n", stderr);
        return false;
    }
    if ((before_flags & 4u) == 0) {
        std::puts("scheduler description hook skipped by the test host");
        return true;
    }

    const PCWSTR names[] = {
        L"Task_P_N 1",
        L"Task_N 3",
        L"Task_P_BN 1",
        L"Task_BN 3",
        L"Task_Render",
    };
    for (PCWSTR name : names) {
        HANDLE thread = CreateThread(
            nullptr, 0, &NamedWorkerProbeThread,
            const_cast<wchar_t*>(name), 0, nullptr);
        if (thread != nullptr) {
            WaitForSingleObject(thread, 1000);
            CloseHandle(thread);
        }
    }

    std::printf("scheduler cap=%u created=%llu tasks=%llu named=%llu steered=%llu "
                "last_cpu=%u normal=%llu/%llu low=%llu/%llu\n",
        get_cap(),
        static_cast<unsigned long long>(get_counter(0)),
        static_cast<unsigned long long>(get_counter(1)),
        static_cast<unsigned long long>(get_counter(2)),
        static_cast<unsigned long long>(get_counter(3)),
        static_cast<unsigned int>(get_counter(4)),
        static_cast<unsigned long long>(get_counter(7)),
        static_cast<unsigned long long>(get_counter(5)),
        static_cast<unsigned long long>(get_counter(8)),
        static_cast<unsigned long long>(get_counter(6)));
    return get_counter(1) >= 4 && get_counter(2) >= 4 &&
           get_counter(3) >= 4 && get_counter(4) != 0 &&
           get_counter(5) >= 2 && get_counter(6) >= 2 &&
           get_counter(7) >= 2 && get_counter(8) >= 2;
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
            if (!ExerciseStartupFileApis(directory)) {
                return 4;
            }
            if (!CheckTelemetry()) {
                return 5;
            }
            if (!CheckCompressionTelemetry()) {
                return 7;
            }
            if (!CheckSchedulerTelemetry()) {
                return 8;
            }
            std::puts("proxy host loaded the Victoria 3 accelerator");
            return 0;
        }
    }
    std::fprintf(stderr, "accelerator log did not reach READY\n");
    return 6;
}
