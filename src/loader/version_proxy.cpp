#include <windows.h>
#include <winver.h>

#include <cstddef>
#include <iterator>
#include <string>

namespace {

HMODULE g_system_version = nullptr;
HMODULE g_plugin = nullptr;
std::wstring g_loader_directory;
DWORD g_host_thread_id = 0;

using GetFileVersionInfoByHandleFn = BOOL(WINAPI*)(DWORD, HANDLE, LPVOID, DWORD);

GetFileVersionInfoByHandleFn g_get_file_version_info_by_handle = nullptr;

template <typename T>
T Resolve(const char* name) {
    return g_system_version == nullptr
        ? nullptr
        : reinterpret_cast<T>(GetProcAddress(g_system_version, name));
}

bool ResolveSystemVersion() {
    wchar_t system_directory[MAX_PATH]{};
    if (GetSystemDirectoryW(system_directory, static_cast<UINT>(std::size(system_directory))) == 0) {
        return false;
    }
    std::wstring path(system_directory);
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    path.append(L"version.dll");
    g_system_version = LoadLibraryW(path.c_str());
    if (g_system_version == nullptr) {
        return false;
    }
    g_get_file_version_info_by_handle =
        Resolve<GetFileVersionInfoByHandleFn>("GetFileVersionInfoByHandle");
    return true;
}

std::wstring ModuleDirectory(HMODULE module) {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path))) == 0) {
        return {};
    }
    const size_t slash = std::wstring(path).find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(path) : std::wstring(path, slash);
}

bool IsVictoryHost() {
    wchar_t path[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path))) == 0) {
        return false;
    }
    const size_t slash = std::wstring(path).find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? std::wstring(path) : std::wstring(path + slash + 1);
    return _wcsicmp(name.c_str(), L"victoria3.exe") == 0;
}

DWORD WINAPI LoadPluginThread(void*) {
    std::wstring plugin_path = g_loader_directory;
    if (!plugin_path.empty() && plugin_path.back() != L'\\') {
        plugin_path.push_back(L'\\');
    }
    plugin_path.append(L"plugins\\vic3_perf_accel.dll");
    g_plugin = LoadLibraryW(plugin_path.c_str());
    return g_plugin == nullptr ? 1 : 0;
}

}  // namespace

extern "C" BOOL WINAPI GetFileVersionInfoA(LPCSTR file_name, DWORD handle, DWORD length, LPVOID data) {
    using Fn = BOOL(WINAPI*)(LPCSTR, DWORD, DWORD, LPVOID);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(file_name, handle, length, data);
}

extern "C" BOOL WINAPI GetFileVersionInfoW(LPCWSTR file_name, DWORD handle, DWORD length, LPVOID data) {
    using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(file_name, handle, length, data);
}

extern "C" BOOL WINAPI GetFileVersionInfoByHandle(DWORD flags, HANDLE file, LPVOID data, DWORD length) {
    if (g_get_file_version_info_by_handle == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return g_get_file_version_info_by_handle(flags, file, data, length);
}

extern "C" BOOL WINAPI GetFileVersionInfoExA(DWORD flags, LPCSTR file_name, DWORD handle, DWORD length,
                                             LPVOID data) {
    using Fn = BOOL(WINAPI*)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoExA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(flags, file_name, handle, length, data);
}

extern "C" BOOL WINAPI GetFileVersionInfoExW(DWORD flags, LPCWSTR file_name, DWORD handle, DWORD length,
                                             LPVOID data) {
    using Fn = BOOL(WINAPI*)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoExW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(flags, file_name, handle, length, data);
}

extern "C" DWORD WINAPI GetFileVersionInfoSizeA(LPCSTR file_name, LPDWORD handle) {
    using Fn = DWORD(WINAPI*)(LPCSTR, LPDWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoSizeA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(file_name, handle);
}

extern "C" DWORD WINAPI GetFileVersionInfoSizeW(LPCWSTR file_name, LPDWORD handle) {
    using Fn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoSizeW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(file_name, handle);
}

extern "C" DWORD WINAPI GetFileVersionInfoSizeExA(DWORD flags, LPCSTR file_name, LPDWORD handle) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPDWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoSizeExA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, file_name, handle);
}

extern "C" DWORD WINAPI GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR file_name, LPDWORD handle) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPDWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("GetFileVersionInfoSizeExW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, file_name, handle);
}

extern "C" DWORD WINAPI VerFindFileA(DWORD flags, LPCSTR file_name, LPCSTR windows_directory,
                                     LPCSTR system_directory, LPSTR installed_directory,
                                     PUINT installed_directory_length, LPSTR destination_directory,
                                     PUINT destination_directory_length) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerFindFileA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, file_name, windows_directory, system_directory, installed_directory,
                    installed_directory_length, destination_directory, destination_directory_length);
}

extern "C" DWORD WINAPI VerFindFileW(DWORD flags, LPCWSTR file_name, LPCWSTR windows_directory,
                                     LPCWSTR system_directory, LPWSTR installed_directory,
                                     PUINT installed_directory_length, LPWSTR destination_directory,
                                     PUINT destination_directory_length) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerFindFileW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, file_name, windows_directory, system_directory, installed_directory,
                    installed_directory_length, destination_directory, destination_directory_length);
}

extern "C" DWORD WINAPI VerInstallFileA(DWORD flags, LPCSTR source_file, LPCSTR destination_file,
                                        LPCSTR source_directory, LPCSTR destination_directory,
                                        LPCSTR current_directory, LPSTR temporary_file,
                                        PUINT temporary_file_length) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerInstallFileA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, source_file, destination_file, source_directory, destination_directory,
                    current_directory, temporary_file, temporary_file_length);
}

extern "C" DWORD WINAPI VerInstallFileW(DWORD flags, LPCWSTR source_file, LPCWSTR destination_file,
                                        LPCWSTR source_directory, LPCWSTR destination_directory,
                                        LPCWSTR current_directory, LPWSTR temporary_file,
                                        PUINT temporary_file_length) {
    using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerInstallFileW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(flags, source_file, destination_file, source_directory, destination_directory,
                    current_directory, temporary_file, temporary_file_length);
}

extern "C" DWORD WINAPI VerLanguageNameA(DWORD language, LPSTR buffer, DWORD size) {
    using Fn = DWORD(WINAPI*)(DWORD, LPSTR, DWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerLanguageNameA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(language, buffer, size);
}

extern "C" DWORD WINAPI VerLanguageNameW(DWORD language, LPWSTR buffer, DWORD size) {
    using Fn = DWORD(WINAPI*)(DWORD, LPWSTR, DWORD);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerLanguageNameW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return 0;
    }
    return function(language, buffer, size);
}

extern "C" BOOL WINAPI VerQueryValueA(LPCVOID block, LPCSTR sub_block, LPVOID* value, PUINT length) {
    using Fn = BOOL(WINAPI*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerQueryValueA");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(block, sub_block, value, length);
}

extern "C" BOOL WINAPI VerQueryValueW(LPCVOID block, LPCWSTR sub_block, LPVOID* value, PUINT length) {
    using Fn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    static Fn function = nullptr;
    if (function == nullptr) {
        function = Resolve<Fn>("VerQueryValueW");
    }
    if (function == nullptr) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    return function(block, sub_block, value, length);
}

extern "C" __declspec(dllexport) DWORD WINAPI Vic3PerfAcceleratorMainThreadId() {
    return g_host_thread_id;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    UNREFERENCED_PARAMETER(reserved);
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        g_loader_directory = ModuleDirectory(instance);
        g_host_thread_id = GetCurrentThreadId();
        if (!ResolveSystemVersion() || !IsVictoryHost()) {
            return TRUE;
        }
        HANDLE thread = CreateThread(nullptr, 0, &LoadPluginThread, nullptr, 0, nullptr);
        if (thread != nullptr) {
            CloseHandle(thread);
        }
    }
    return TRUE;
}
