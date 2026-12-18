#include "common/win32_utils.h"
#include "plugin/simulation_compute.h"
#include "plugin/simulation_sort.h"
#include "plugin/telemetry.h"
#include "vic3/zlib_observe.h"

#include <windows.h>
#include <winver.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>

namespace {

extern "C" __declspec(dllimport) HRESULT WINAPI
SetThreadDescription(HANDLE thread, PCWSTR description);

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

    const std::string narrow_version = [&]() {
        char buffer[MAX_PATH]{};
        const int length = WideCharToMultiByte(
            CP_ACP, 0, version_path.c_str(), -1, buffer,
            static_cast<int>(std::size(buffer)), nullptr, nullptr);
        return length > 0 ? std::string(buffer) : std::string{};
    }();
    if (!narrow_version.empty()) {
        const DWORD attributes = GetFileAttributesA(narrow_version.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            std::fprintf(stderr, "ANSI metadata probe failed: %u\n", GetLastError());
            return false;
        }
        HANDLE ansi_handle = CreateFileA(
            narrow_version.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ansi_handle == INVALID_HANDLE_VALUE) {
            std::fprintf(stderr, "ANSI file open failed: %u\n", GetLastError());
            return false;
        }
        CloseHandle(ansi_handle);
    }

    const std::string ansi_question_path = [&]() {
        char buffer[MAX_PATH]{};
        const int length = WideCharToMultiByte(
            CP_ACP, 0, version_path.c_str(), -1, buffer,
            static_cast<int>(std::size(buffer)), nullptr, nullptr);
        if (length <= 0) {
            return std::string{};
        }
        std::string path(buffer);
        const char* file_name = std::strrchr(path.c_str(), '\\');
        const std::size_t position =
            file_name == nullptr ? 0 : static_cast<std::size_t>(file_name - path.c_str() + 1);
        path.insert(position, "?");
        return path;
    }();
    if (!ansi_question_path.empty()) {
        const HANDLE ansi_question = CreateFileA(
            ansi_question_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ansi_question != INVALID_HANDLE_VALUE) {
            std::fputs("ANSI '?' path resolved through the wide fallback\n", stderr);
            CloseHandle(ansi_question);
            return false;
        }
        if (GetLastError() != ERROR_FILE_NOT_FOUND &&
            GetLastError() != ERROR_PATH_NOT_FOUND &&
            GetLastError() != ERROR_INVALID_NAME) {
            std::fprintf(stderr, "ANSI '?' path changed its error: %u\n",
                         GetLastError());
            return false;
        }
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
    vic3::telemetry::Snapshot before{};
    get_telemetry(&before);
    CRITICAL_SECTION sync_probe{};
    InitializeCriticalSection(&sync_probe);
    EnterCriticalSection(&sync_probe);
    LeaveCriticalSection(&sync_probe);
    DeleteCriticalSection(&sync_probe);
    SwitchToThread();
    vic3::telemetry::Snapshot after{};
    get_telemetry(&after);
    std::printf(
        "telemetry attribute=%llu/%llu directory=%llu/%llu listing=%llu/%llu/%llu "
        "sequential=%llu large_fetch=%llu sync=%llu/%llu\n",
        static_cast<unsigned long long>(after.attribute_cache_hits),
        static_cast<unsigned long long>(after.attribute_cache_misses),
        static_cast<unsigned long long>(after.directory_miss_hits),
        static_cast<unsigned long long>(after.directory_miss_misses),
        static_cast<unsigned long long>(after.directory_listing_hits),
        static_cast<unsigned long long>(after.directory_listing_stores),
        static_cast<unsigned long long>(after.directory_listing_fallbacks),
        static_cast<unsigned long long>(after.sequential_read_hints),
        static_cast<unsigned long long>(after.large_fetch_hints),
        static_cast<unsigned long long>(after.critical_section_entries),
        static_cast<unsigned long long>(after.switch_thread_calls));
    const bool base_counters =
        after.attribute_cache_hits != 0 && after.attribute_cache_misses != 0 &&
        after.directory_miss_hits != 0 && after.directory_miss_misses != 0 &&
        after.directory_listing_hits != 0 && after.directory_listing_stores != 0 &&
        after.sequential_read_hints != 0 && after.large_fetch_hints != 0;
    const bool sync_enabled = before.critical_section_entries != 0;
    const bool sync_progress =
        after.critical_section_entries > before.critical_section_entries &&
        after.switch_thread_calls > before.switch_thread_calls;
    return base_counters && (!sync_enabled || sync_progress);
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

struct WorkerProbeContext {
    PCWSTR name = nullptr;
    HANDLE done = nullptr;
};

DWORD WINAPI NamedWorkerProbeThread(void* parameter) {
    const auto* context = static_cast<const WorkerProbeContext*>(parameter);
    SetThreadDescription(GetCurrentThread(), context->name);
    volatile uint64_t accumulator = 0;
    for (uint64_t index = 0; index < 50000000; ++index) {
        accumulator += index ^ (index >> 3);
    }
    (void)accumulator;
    SetEvent(context->done);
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
        std::fputs("scheduler description hook is unavailable\n", stderr);
        return false;
    }

    const PCWSTR names[] = {
        L"Task_P_N 1",
        L"Task_N 3",
        L"Task_P_BN 1",
        L"Task_BN 3",
        L"Task_Render",
    };
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (done == nullptr) {
        return false;
    }
    for (PCWSTR name : names) {
        ResetEvent(done);
        WorkerProbeContext context{name, done};
        HANDLE thread = CreateThread(
            nullptr, 0, &NamedWorkerProbeThread,
            &context, 0, nullptr);
        if (thread != nullptr) {
            WaitForSingleObject(done, 5000);
            WaitForSingleObject(thread, 5000);
            CloseHandle(thread);
        }
    }
    CloseHandle(done);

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
    std::printf("scheduler background_priority_lowered=%llu\n",
                static_cast<unsigned long long>(get_counter(9)));
    std::printf("scheduler compact_group_landings=%llu\n",
                static_cast<unsigned long long>(get_counter(10)));
    std::printf("scheduler normal_priority_raised=%llu hard_affinity=%llu/%llu\n",
                static_cast<unsigned long long>(get_counter(11)),
                static_cast<unsigned long long>(get_counter(12)),
                static_cast<unsigned long long>(get_counter(13)));
    std::printf("scheduler core_class_affinity=%llu/%llu\n",
                static_cast<unsigned long long>(get_counter(14)),
                static_cast<unsigned long long>(get_counter(15)));
    std::printf("scheduler task_cpu_threads=%llu task_cpu_ms=%llu task_cpu_avg_ms=%llu\n",
                static_cast<unsigned long long>(get_counter(16)),
                static_cast<unsigned long long>(get_counter(17)),
                static_cast<unsigned long long>(get_counter(18)));
    std::printf("scheduler task_execution=%llu/%llu\n",
                static_cast<unsigned long long>(get_counter(19)),
                static_cast<unsigned long long>(get_counter(20)));
    return get_counter(1) >= 4 && get_counter(2) >= 4 &&
           get_counter(3) >= 4 && get_counter(4) != 0 &&
           get_counter(5) >= 2 && get_counter(6) >= 2 &&
           get_counter(7) >= 2 && get_counter(8) >= 2 &&
           get_counter(9) != 0 && get_counter(14) >= 4 &&
           get_counter(15) == 0 && get_counter(16) >= 4 &&
           get_counter(17) > 0 && get_counter(18) > 0 &&
           get_counter(19) >= 4;
}

bool CheckCriticalSectionTune() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        return false;
    }
    using GetSpinCountFn = uint32_t(WINAPI*)();
    using GetFlagsFn = uint32_t(WINAPI*)();
    using GetCounterFn = uint64_t(WINAPI*)(uint32_t);
    const auto get_spin_count = reinterpret_cast<GetSpinCountFn>(
        GetProcAddress(plugin, "Vic3PerfGetSyncTuneSpinCount"));
    const auto get_flags = reinterpret_cast<GetFlagsFn>(
        GetProcAddress(plugin, "Vic3PerfGetSyncTuneFlags"));
    const auto get_counter = reinterpret_cast<GetCounterFn>(
        GetProcAddress(plugin, "Vic3PerfGetSyncTuneCounter"));
    if (get_spin_count == nullptr || get_flags == nullptr ||
        get_counter == nullptr) {
        return false;
    }

    const uint32_t spin_count = get_spin_count();
    const uint32_t flags = get_flags();
    const uint64_t before = get_counter(0);
    CRITICAL_SECTION section{};
    if (!InitializeCriticalSectionEx(&section, 0, 0)) {
        return false;
    }
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    DeleteCriticalSection(&section);
    const uint64_t after = get_counter(0);
    std::printf("sync tune spin=%u flags=%u sections=%llu/%llu\n",
                spin_count, flags,
                static_cast<unsigned long long>(before),
                static_cast<unsigned long long>(after));
    return spin_count != 0 && (flags & 7u) == 7u && after > before;
}

bool CheckComputeTelemetry() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        return false;
    }
    using GetFlagsFn = uint32_t(WINAPI*)();
    using GetHooksFn = uint32_t(WINAPI*)();
    using GetTaskFn = void(WINAPI*)(uint32_t, vic3::compute::TaskSnapshot*);
    const auto get_flags = reinterpret_cast<GetFlagsFn>(
        GetProcAddress(plugin, "Vic3PerfGetComputeFlags"));
    const auto get_hooks = reinterpret_cast<GetHooksFn>(
        GetProcAddress(plugin, "Vic3PerfGetComputeInstalledHooks"));
    const auto get_task = reinterpret_cast<GetTaskFn>(
        GetProcAddress(plugin, "Vic3PerfGetComputeTaskSnapshot"));
    if (get_flags == nullptr || get_hooks == nullptr || get_task == nullptr) {
        return false;
    }
    vic3::compute::TaskSnapshot snapshot{};
    get_task(1, &snapshot);
    if (get_hooks() == 1) {
        std::fputs("compute timing is unsupported on the test host\n", stderr);
    }
    std::printf("compute flags=%u hooks=%u calls=%llu max_ns=%llu\n",
                get_flags(), get_hooks(),
                static_cast<unsigned long long>(snapshot.calls),
                static_cast<unsigned long long>(snapshot.max_ns));
    const uint32_t flags = get_flags();
    return (flags & 1u) == 0 ||
        ((flags & 2u) != 0 && get_hooks() == 7 && snapshot.calls > 0);
}

bool CheckSortTelemetry() {
    HMODULE plugin = GetModuleHandleW(L"vic3_perf_accel.dll");
    if (plugin == nullptr) {
        return false;
    }
    using GetFlagsFn = uint32_t(WINAPI*)();
    using GetSnapshotFn = void(WINAPI*)(vic3::compute::SortSnapshot*);
    const auto get_flags = reinterpret_cast<GetFlagsFn>(
        GetProcAddress(plugin, "Vic3PerfGetSimulationSortFlags"));
    const auto get_snapshot = reinterpret_cast<GetSnapshotFn>(
        GetProcAddress(plugin, "Vic3PerfGetSimulationSortSnapshot"));
    if (get_flags == nullptr || get_snapshot == nullptr) {
        return false;
    }
    vic3::compute::SortSnapshot snapshot{};
    get_snapshot(&snapshot);
    std::printf("simulation sort flags=%u calls=%llu elements=%llu "
                "fallbacks=%llu failures=%llu small=%llu medium=%llu "
                "large=%llu\n",
                get_flags(),
                static_cast<unsigned long long>(snapshot.calls),
                static_cast<unsigned long long>(snapshot.elements),
                static_cast<unsigned long long>(snapshot.fallbacks),
                static_cast<unsigned long long>(snapshot.failures),
                static_cast<unsigned long long>(snapshot.small_calls),
                static_cast<unsigned long long>(snapshot.medium_calls),
                static_cast<unsigned long long>(snapshot.large_calls));
    const uint32_t flags = get_flags();
    return (flags & 1u) == 0 || (flags & 4u) != 0;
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
            if (!CheckCriticalSectionTune()) {
                return 9;
            }
            if (!CheckComputeTelemetry()) {
                return 10;
            }
            if (!CheckSortTelemetry()) {
                return 11;
            }
            std::puts("proxy host loaded the Victoria 3 accelerator");
            return 0;
        }
    }
    std::fprintf(stderr, "accelerator log did not reach READY\n");
    return 6;
}
