#include "common/logger.h"
#include "common/iat_hook.h"
#include "common/pe_image.h"
#include "common/win32_utils.h"
#include "plugin/telemetry.h"
#include "plugin/critical_section_tune.h"
#include "plugin/process_tune.h"
#include "plugin/simulation_compute.h"
#include "plugin/simulation_sort.h"
#include "plugin/task_scheduler.h"
#include "plugin/startup_vfs.h"
#include "vic3/zlib_observe.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

HMODULE g_module = nullptr;
HANDLE g_stop_event = nullptr;
HANDLE g_init_thread = nullptr;
HANDLE g_telemetry_thread = nullptr;
volatile LONG g_initializing = 0;
DWORD g_main_thread_id = 0;
bool g_ready = false;
vic3::hook::IatHookManager g_sync_hooks;

using EnterCriticalSectionFn = void(WINAPI*)(LPCRITICAL_SECTION);
using SwitchToThreadFn = BOOL(WINAPI*)();
EnterCriticalSectionFn g_original_enter_critical_section = nullptr;
SwitchToThreadFn g_original_switch_to_thread = nullptr;

void WINAPI HookEnterCriticalSection(LPCRITICAL_SECTION section) {
    g_original_enter_critical_section(section);
    vic3::telemetry::RecordCriticalSectionEntry();
}

BOOL WINAPI HookSwitchToThread() {
    vic3::telemetry::RecordSwitchThreadCall();
    return g_original_switch_to_thread();
}

DWORD WINAPI SchedulerTotalsThread(void*);

std::wstring ParentDirectory(std::wstring path) {
    path = std::wstring(path.c_str());
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    path.resize(slash);
    return path;
}

std::wstring DocumentsDirectory() {
    PWSTR documents = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents))) {
        return {};
    }
    std::wstring result(documents);
    CoTaskMemFree(documents);
    return result;
}

DWORD ResolveHostMainThreadId(DWORD fallback) {
    HMODULE version_module = GetModuleHandleW(L"version.dll");
    if (version_module == nullptr) {
        return fallback;
    }
    using GetMainThreadIdFn = DWORD(WINAPI*)();
    const auto function = reinterpret_cast<GetMainThreadIdFn>(
        GetProcAddress(version_module, "Vic3PerfAcceleratorMainThreadId"));
    return function != nullptr ? function() : fallback;
}

uint32_t ProfileUInt(const std::wstring& ini, const wchar_t* section, const wchar_t* key,
                     uint32_t fallback) {
    return static_cast<uint32_t>(GetPrivateProfileIntW(section, key, static_cast<INT>(fallback),
                                                       ini.c_str()));
}

int ProfileInt(const std::wstring& ini, const wchar_t* section, const wchar_t* key,
               int fallback) {
    return GetPrivateProfileIntW(section, key, fallback, ini.c_str());
}

bool ProfileBool(const std::wstring& ini, const wchar_t* section, const wchar_t* key, bool fallback) {
    return GetPrivateProfileIntW(section, key, fallback ? 1 : 0, ini.c_str()) != 0;
}

std::wstring ProfileString(const std::wstring& ini, const wchar_t* section, const wchar_t* key) {
    wchar_t buffer[32768]{};
    GetPrivateProfileStringW(section, key, L"", buffer, static_cast<DWORD>(std::size(buffer)),
                             ini.c_str());
    return buffer;
}

std::vector<std::wstring> ResolveRoots(const std::wstring& ini, const std::wstring& game_root,
                                       const std::wstring& host_directory) {
    std::vector<std::wstring> roots;
    roots.push_back(game_root);
    roots.push_back(host_directory);

    const std::wstring documents = DocumentsDirectory();
    if (!documents.empty()) {
        roots.push_back(vic3::win32::JoinPath(
            documents, L"Paradox Interactive\\Victoria 3"));
    }

    const std::wstring common_parent = ParentDirectory(game_root);
    const std::wstring steamapps = ParentDirectory(common_parent);
    if (!steamapps.empty()) {
        roots.push_back(vic3::win32::JoinPath(
            steamapps, L"workshop\\content\\529340"));
    }

    for (const wchar_t* key : {L"extra_root_1", L"extra_root_2"}) {
        const std::wstring configured = ProfileString(ini, L"loading", key);
        if (!configured.empty()) {
            roots.push_back(configured);
        }
    }
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end(), [](const auto& left, const auto& right) {
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    }), roots.end());
    return roots;
}

void InitializePlugin() {
    const std::wstring plugin_directory = vic3::win32::GetModuleDirectory(g_module);
    const std::wstring log_path = vic3::win32::JoinPath(plugin_directory, L"vic3_perf_accel.log");
    const std::wstring ini_path = vic3::win32::JoinPath(plugin_directory, L"vic3_perf_accel.ini");

    if (!vic3::logging::Initialize(log_path)) {
        return;
    }
    vic3::logging::Write("INFO", "Victoria 3 Perf Accelerator initializing");

    const std::wstring host_path = vic3::win32::GetModulePath(nullptr);
    if (!vic3::win32::IsExecutableName(host_path, L"victoria3.exe")) {
        vic3::logging::Write("ERROR", "host is not victoria3.exe; plugin stays inactive");
        return;
    }
    if (!ProfileBool(ini_path, L"general", L"enabled", true)) {
        vic3::logging::Write("INFO", "disabled by configuration");
        return;
    }

    vic3::pe::ModuleInfo image{};
    if (!vic3::pe::InspectModule(GetModuleHandleW(nullptr), image) ||
        image.machine != IMAGE_FILE_MACHINE_AMD64) {
        vic3::logging::Write("ERROR", "host PE is not a valid AMD64 image");
        return;
    }

    vic3::logging::WriteFormat(
        "INFO", "host path=%s image=0x%X timestamp=0x%08X checksum=0x%08X",
        image.path.c_str(), image.image_size, image.timestamp, image.checksum);

    const std::wstring host_directory = vic3::win32::GetModuleDirectory(nullptr);
    const std::wstring game_root = ParentDirectory(host_directory);
    const std::vector<std::wstring> roots = ResolveRoots(ini_path, game_root, host_directory);

    vic3::process::Config process_config{};
    process_config.enable_timer_resolution =
        ProfileBool(ini_path, L"process", L"timer_resolution", true);
    process_config.disable_power_throttling =
        ProfileBool(ini_path, L"process", L"power_throttling", true);
    process_config.steer_main_thread =
        ProfileBool(ini_path, L"process", L"main_thread_p_core", false);
    process_config.boost_main_thread_priority =
        ProfileBool(ini_path, L"process", L"main_thread_above_normal", false);
    process_config.hard_affinity =
        ProfileBool(ini_path, L"process", L"hard_affinity", false);
    process_config.core_class_affinity =
        ProfileBool(ini_path, L"process", L"core_class_affinity", true);
    process_config.tune_task_execution =
        ProfileBool(ini_path, L"process", L"tune_task_execution", true);
    process_config.boost_normal_task_priority =
        ProfileBool(ini_path, L"process", L"normal_thread_above_normal", false);
    process_config.worker_thread_limit =
        ProfileUInt(ini_path, L"process", L"worker_thread_cap", 0);
    process_config.normal_task_thread_limit =
        ProfileUInt(ini_path, L"process", L"normal_task_threads", 0);
    process_config.low_priority_task_thread_limit =
        ProfileUInt(ini_path, L"process", L"low_priority_task_threads", 0);
    process_config.compact_normal_groups_per_core =
        ProfileUInt(ini_path, L"process", L"compact_task_groups_per_core", 0);
    process_config.normal_task_spill_threshold =
        ProfileUInt(ini_path, L"process", L"normal_task_spill_threshold", 0);
    const DWORD host_main_thread_id = ResolveHostMainThreadId(g_main_thread_id);
    const auto process_status = vic3::process::Initialize(process_config, host_main_thread_id);
    vic3::logging::WriteFormat(
        "INFO", "process timer=%u power=%u main_steered=%u ideal_cpu=%u "
                "requested_tasks=%u derived_tasks=%u normal_tasks=%u "
                "low_priority_tasks=%u compact_groups=%u normal_spill=%u "
                "core_class_affinity=%u hard_affinity=%u normal_boost=%u "
                "task_execution=%u topology=%s",
        process_status.timer_resolution_set, process_status.power_throttling_disabled,
        process_status.main_thread_steered, process_status.ideal_processor,
        process_config.worker_thread_limit,
        process_status.worker_thread_limit_derived,
        process_status.normal_task_thread_limit,
        process_status.low_priority_task_thread_limit,
        process_config.compact_normal_groups_per_core,
        process_status.normal_task_spill_threshold,
        process_status.core_class_affinity,
        process_status.hard_affinity,
        process_status.normal_task_priority_boosted,
        process_status.task_execution_tuned,
        process_status.topology_summary.c_str());

    vic3::sync::Config sync_config{};
    sync_config.spin_count =
        ProfileUInt(ini_path, L"process", L"critical_section_spin_count", 8192);
    const auto sync_status = vic3::sync::Initialize(sync_config);
    vic3::logging::WriteFormat(
        "INFO", "sync tune spin=%u initialize_hook=%u initialize_ex_hook=%u "
                "sections=%llu",
        sync_status.spin_count, sync_status.initialize_hooked,
        sync_status.initialize_ex_hooked,
        static_cast<unsigned long long>(sync_status.sections_tuned));

    vic3::scheduler::Config scheduler_config{};
    scheduler_config.enabled =
        ProfileBool(ini_path, L"process", L"steer_worker_threads", true);
    scheduler_config.worker_cap = process_status.worker_thread_limit;
    scheduler_config.steer_workers =
        ProfileBool(ini_path, L"process", L"steer_worker_threads", true);
    scheduler_config.normal_threads =
        process_status.normal_task_thread_limit;
    scheduler_config.low_priority_threads =
        process_status.low_priority_task_thread_limit;
    scheduler_config.compact_thread_groups_per_core =
        process_config.compact_normal_groups_per_core;
    scheduler_config.normal_spill_threshold =
        process_config.normal_task_spill_threshold;
    scheduler_config.boost_normal_priority =
        process_config.boost_normal_task_priority;
    scheduler_config.hard_affinity = process_config.hard_affinity;
    scheduler_config.core_class_affinity = process_config.core_class_affinity;
    scheduler_config.tune_task_execution = process_config.tune_task_execution;
    scheduler_config.lower_background_priority =
        ProfileBool(ini_path, L"process", L"lower_background_priority", true);
    const auto scheduler_status = vic3::scheduler::Initialize(scheduler_config);
    vic3::logging::WriteFormat(
        "INFO", "scheduler initialized=%u create_hook=%u description_hook=%u "
                "normal_tasks=%u low_priority_tasks=%u compact_groups=%u "
                "normal_spill=%u steer=%u lower_bg=%u normal_boost=%u "
                "core_class_affinity=%u hard_affinity=%u task_execution=%u",
        scheduler_status.initialized, scheduler_status.create_thread_hooked,
        scheduler_status.set_description_hooked,
        scheduler_config.normal_threads, scheduler_config.low_priority_threads,
        scheduler_config.compact_thread_groups_per_core,
        scheduler_config.normal_spill_threshold,
        scheduler_config.steer_workers,
        scheduler_config.lower_background_priority,
        scheduler_config.boost_normal_priority,
        scheduler_config.core_class_affinity,
        scheduler_config.hard_affinity,
        scheduler_config.tune_task_execution);

    vic3::vfs::Config vfs_config{};
    vfs_config.file_attribute_cache =
        ProfileBool(ini_path, L"loading", L"file_attribute_cache", true);
    vfs_config.sequential_read_hint =
        ProfileBool(ini_path, L"loading", L"sequential_read_hint", true);
    vfs_config.directory_miss_cache =
        ProfileBool(ini_path, L"loading", L"directory_miss_cache", true);
    vfs_config.directory_listing_cache =
        ProfileBool(ini_path, L"loading", L"directory_listing_cache", true);
    vfs_config.large_fetch_hint =
        ProfileBool(ini_path, L"loading", L"large_fetch_hint", true);
    vfs_config.cache_ttl_ms = ProfileUInt(ini_path, L"loading", L"cache_ttl_ms", 5000);
    vfs_config.active_window_ms =
        ProfileUInt(ini_path, L"loading", L"startup_window_sec", 180) * 1000u;
    vfs_config.max_cache_entries =
        ProfileUInt(ini_path, L"loading", L"max_cache_entries", 100000);
    vfs_config.max_directory_entries_per_listing =
        ProfileUInt(ini_path, L"loading", L"max_directory_entries_per_listing", 8192);
    vfs_config.max_cached_directory_entries =
        ProfileUInt(ini_path, L"loading", L"max_cached_directory_entries", 32768);
    vfs_config.roots = roots;
    const auto vfs_status = vic3::vfs::Initialize(vfs_config);
    vic3::logging::WriteFormat(
        "INFO", "vfs attributes=%u attributes_a=%u sequential=%u sequential_a=%u "
                "find=%u find_ex=%u next=%u close=%u roots=%zu window_ms=%u",
        vfs_status.file_attribute_hook, vfs_status.file_attribute_a_hook,
        vfs_status.create_file_hook, vfs_status.create_file_a_hook,
        vfs_status.find_first_file_hook, vfs_status.find_first_file_ex_hook,
        vfs_status.find_next_file_hook, vfs_status.find_close_hook,
        vfs_status.roots, vfs_status.active_window_ms);
    for (const auto& root : roots) {
        vic3::logging::WriteFormat("INFO", "vfs root=%ls", root.c_str());
    }

    const bool observe_compression =
        ProfileBool(ini_path, L"compression", L"observe", false);
    const bool canary_compression =
        ProfileBool(ini_path, L"compression", L"canary", false);
    const int canary_level =
        ProfileInt(ini_path, L"compression", L"canary_level", -1);
    vic3::zlib::Config compression_config{};
    compression_config.mode = canary_compression
        ? vic3::zlib::Mode::canary
        : (observe_compression ? vic3::zlib::Mode::observe : vic3::zlib::Mode::disabled);
    compression_config.canary_level = canary_level;
    compression_config.bridge_deflate =
        ProfileBool(ini_path, L"compression", L"bridge_deflate", true);
    compression_config.bridge_inflate =
        ProfileBool(ini_path, L"compression", L"bridge_inflate", true);
    const auto compression_status =
        vic3::zlib::StartBridge(GetModuleHandleW(nullptr), compression_config);
    vic3::logging::WriteFormat(
        "INFO", "compression mode=%u level=%d deflate=%u inflate=%u "
                "resolved=%u installed=%u",
        static_cast<unsigned>(compression_status.mode), canary_level,
        compression_status.deflate_bridged, compression_status.inflate_bridged,
        compression_status.resolved, compression_status.installed);

    vic3::compute::Config compute_config{};
    compute_config.enabled =
        ProfileBool(ini_path, L"simulation", L"compute_timing", false);
    const auto compute_status = vic3::compute::Initialize(compute_config);
    vic3::logging::WriteFormat(
        "INFO", "compute timing=%u supported=%u initialized=%u hooks=%u",
        compute_config.enabled, compute_status.supported_build,
        compute_status.initialized, compute_status.installed_hooks);

    vic3::compute::SortConfig sort_config{};
    sort_config.enabled =
        ProfileBool(ini_path, L"simulation", L"stable_sort", true);
    sort_config.telemetry_enabled =
        ProfileBool(ini_path, L"simulation", L"stable_sort_telemetry", false);
    const auto sort_status = vic3::compute::InitializeSort(sort_config);
    vic3::logging::WriteFormat(
        "INFO", "simulation sort=%u telemetry=%u supported=%u initialized=%u "
                "installed=%u",
        sort_config.enabled, sort_config.telemetry_enabled,
        sort_status.supported_build,
        sort_status.initialized, sort_status.installed);

    const bool observe_sync =
        ProfileBool(ini_path, L"telemetry", L"sync_counters", false);
    bool enter_hooked = false;
    bool switch_hooked = false;
    if (observe_sync) {
        enter_hooked = g_sync_hooks.Install(
            GetModuleHandleW(nullptr), L"kernel32.dll", "EnterCriticalSection",
            reinterpret_cast<void*>(&HookEnterCriticalSection),
            reinterpret_cast<void**>(&g_original_enter_critical_section));
        switch_hooked = g_sync_hooks.Install(
            GetModuleHandleW(nullptr), L"kernel32.dll", "SwitchToThread",
            reinterpret_cast<void*>(&HookSwitchToThread),
            reinterpret_cast<void**>(&g_original_switch_to_thread));
    }
    vic3::logging::WriteFormat(
        "INFO", "sync counters=%u enter=%u switch=%u", observe_sync,
        enter_hooked, switch_hooked);

    g_ready = true;
    g_telemetry_thread = CreateThread(nullptr, 0, &SchedulerTotalsThread,
                                      nullptr, 0, nullptr);
    vic3::logging::Write("READY", "Victoria 3 Perf Accelerator active");
}

void ShutdownPlugin() {
    if (!g_ready) {
        vic3::logging::Shutdown();
        return;
    }
    const std::wstring plugin_directory =
        vic3::win32::GetModuleDirectory(g_module);
    if (g_telemetry_thread != nullptr) {
        SetEvent(g_stop_event);
        WaitForSingleObject(g_telemetry_thread, 5000);
        CloseHandle(g_telemetry_thread);
        g_telemetry_thread = nullptr;
    }
    const auto scheduler_status = vic3::scheduler::GetStatus();
    const auto compute_status = vic3::compute::GetStatus();
    const auto sort_status = vic3::compute::GetSortStatus();
    const auto sort_snapshot = vic3::compute::GetSortSnapshot();
    vic3::logging::WriteFormat(
        "INFO", "scheduler totals created=%llu tasks=%llu named=%llu steered=%llu "
                "normal=%u/%u low=%u/%u priority_lowered=%u "
                "normal_raised=%llu core_class_affinity=%llu/%llu "
                "hard_affinity=%llu/%llu task_cpu_threads=%llu "
                "task_cpu_ms=%llu task_cpu_avg_ms=%llu "
                "task_execution=%llu/%llu",
        static_cast<unsigned long long>(scheduler_status.created_threads),
        static_cast<unsigned long long>(scheduler_status.engine_task_threads),
        static_cast<unsigned long long>(scheduler_status.named_worker_threads),
        static_cast<unsigned long long>(scheduler_status.worker_threads_steered),
        scheduler_status.normal_task_steered,
        scheduler_status.normal_task_threads,
        scheduler_status.low_priority_task_steered,
        scheduler_status.low_priority_task_threads,
        scheduler_status.background_priority_lowered,
        static_cast<unsigned long long>(scheduler_status.normal_priority_raised),
        static_cast<unsigned long long>(scheduler_status.core_class_affinity_applied),
        static_cast<unsigned long long>(scheduler_status.core_class_affinity_failures),
        static_cast<unsigned long long>(scheduler_status.hard_affinity_applied),
        static_cast<unsigned long long>(scheduler_status.hard_affinity_failures),
        static_cast<unsigned long long>(
            vic3::scheduler::GetTaskCpuSnapshot().tracked_threads),
        static_cast<unsigned long long>(
            vic3::scheduler::GetTaskCpuSnapshot().total_ms),
        static_cast<unsigned long long>(
            vic3::scheduler::GetTaskCpuSnapshot().average_ms),
        static_cast<unsigned long long>(scheduler_status.task_execution_tuned),
        static_cast<unsigned long long>(scheduler_status.task_execution_failures));
    vic3::logging::WriteFormat(
        "INFO", "compute totals supported=%u initialized=%u hooks=%u calls=%llu ns=%llu",
        compute_status.supported_build, compute_status.initialized,
        compute_status.installed_hooks,
        static_cast<unsigned long long>(vic3::compute::GetTotalCalls()),
        static_cast<unsigned long long>(vic3::compute::GetTotalNanoseconds()));
    if (compute_status.initialized) {
        const std::wstring compute_path =
            vic3::win32::JoinPath(plugin_directory, L"vic3_compute_timings.csv");
        if (!vic3::compute::WriteSnapshot(compute_path.c_str())) {
            vic3::logging::WriteFormat(
                "ERROR", "compute timing dump failed path=%ls", compute_path.c_str());
        }
    }
    vic3::logging::WriteFormat(
        "INFO", "simulation sort supported=%u installed=%u calls=%llu "
                "elements=%llu fallbacks=%llu failures=%llu "
                "small=%llu medium=%llu large=%llu",
        sort_status.supported_build, sort_status.installed,
        static_cast<unsigned long long>(sort_snapshot.calls),
        static_cast<unsigned long long>(sort_snapshot.elements),
        static_cast<unsigned long long>(sort_snapshot.fallbacks),
        static_cast<unsigned long long>(sort_snapshot.failures),
        static_cast<unsigned long long>(sort_snapshot.small_calls),
        static_cast<unsigned long long>(sort_snapshot.medium_calls),
        static_cast<unsigned long long>(sort_snapshot.large_calls));
    vic3::compute::ShutdownSort();
    vic3::compute::Shutdown();
    vic3::zlib::StopBridge();
    g_sync_hooks.Uninstall();
    vic3::sync::Shutdown();
    vic3::scheduler::Shutdown();
    vic3::vfs::Shutdown();
    vic3::process::Shutdown();
    vic3::logging::Write("INFO", "Victoria 3 Perf Accelerator stopped");
    g_ready = false;
    vic3::logging::Shutdown();
}

DWORD WINAPI InitThread(void*) {
    if (InterlockedCompareExchange(&g_initializing, 1, 0) == 0) {
        InitializePlugin();
    }
    return 0;
}

DWORD WINAPI SchedulerTotalsThread(void*) {
    WaitForSingleObject(g_stop_event, 15000);
    const auto status = vic3::scheduler::GetStatus();
    vic3::logging::WriteFormat(
        "INFO", "scheduler totals created=%llu tasks=%llu named=%llu steered=%llu "
                "normal=%u/%u low=%u/%u priority_lowered=%u "
                "normal_raised=%llu core_class_affinity=%llu/%llu "
                "hard_affinity=%llu/%llu task_execution=%llu/%llu",
        static_cast<unsigned long long>(status.created_threads),
        static_cast<unsigned long long>(status.engine_task_threads),
        static_cast<unsigned long long>(status.named_worker_threads),
        static_cast<unsigned long long>(status.worker_threads_steered),
        status.normal_task_steered, status.normal_task_threads,
        status.low_priority_task_steered, status.low_priority_task_threads,
        status.background_priority_lowered,
        static_cast<unsigned long long>(status.normal_priority_raised),
        static_cast<unsigned long long>(status.core_class_affinity_applied),
        static_cast<unsigned long long>(status.core_class_affinity_failures),
        static_cast<unsigned long long>(status.hard_affinity_applied),
        static_cast<unsigned long long>(status.hard_affinity_failures),
        static_cast<unsigned long long>(status.task_execution_tuned),
        static_cast<unsigned long long>(status.task_execution_failures));
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = instance;
        DisableThreadLibraryCalls(instance);
        g_main_thread_id = GetCurrentThreadId();
        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_stop_event != nullptr) {
            g_init_thread = CreateThread(nullptr, 0, &InitThread, nullptr, 0, nullptr);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved == nullptr && g_init_thread != nullptr) {
            SetEvent(g_stop_event);
            WaitForSingleObject(g_init_thread, 5000);
        }
        if (reserved == nullptr) {
            ShutdownPlugin();
        }
        if (g_init_thread != nullptr) {
            CloseHandle(g_init_thread);
            g_init_thread = nullptr;
        }
        if (g_stop_event != nullptr) {
            CloseHandle(g_stop_event);
            g_stop_event = nullptr;
        }
    }
    return TRUE;
}
