#include "common/logger.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <share.h>

namespace vic3::logging {

namespace {

SRWLOCK g_lock = SRWLOCK_INIT;
FILE* g_file = nullptr;

void WriteLine(std::string_view level, std::string_view message) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_file != nullptr) {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        std::fprintf(g_file, "[%04u-%02u-%02u %02u:%02u:%02u.%03u][%.*s] %.*s\n",
                     time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
                     time.wSecond, time.wMilliseconds, static_cast<int>(level.size()),
                     level.data(), static_cast<int>(message.size()), message.data());
        std::fflush(g_file);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace

bool Initialize(const std::wstring& path) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    FILE* file = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    g_file = file;
    ReleaseSRWLockExclusive(&g_lock);
    return g_file != nullptr;
}

void Write(std::string_view level, std::string_view message) {
    WriteLine(level, message);
}

void WriteFormat(std::string_view level, const char* format, ...) {
    char buffer[2048]{};
    va_list args;
    va_start(args, format);
    const int count = _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    if (count < 0) {
        Write(level, "log message exceeded the buffer limit");
        return;
    }
    Write(level, std::string_view(buffer, static_cast<size_t>(count)));
}

void Shutdown() {
    AcquireSRWLockExclusive(&g_lock);
    if (g_file != nullptr) {
        std::fclose(g_file);
        g_file = nullptr;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace vic3::logging
