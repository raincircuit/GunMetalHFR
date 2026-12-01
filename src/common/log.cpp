#include "common/log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>

namespace gmhfr {
namespace {
HANDLE g_file = INVALID_HANDLE_VALUE;
CRITICAL_SECTION g_lock;
bool g_lockReady = false;
}

bool OpenLog(const std::string& path) {
    if (!g_lockReady) {
        InitializeCriticalSection(&g_lock);
        g_lockReady = true;
    }
    g_file = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
    return g_file != INVALID_HANDLE_VALUE;
}

void LogRaw(const std::string& text) {
    if (g_file == INVALID_HANDLE_VALUE) return;
    EnterCriticalSection(&g_lock);
    DWORD written = 0;
    WriteFile(g_file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    LeaveCriticalSection(&g_lock);
}

void Log(const char* format, ...) {
    if (g_file == INVALID_HANDLE_VALUE) return;
    char buffer[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = std::snprintf(buffer, sizeof(buffer), "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute,
                          t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, format);
    n += std::vsnprintf(buffer + n, sizeof(buffer) - n - 2, format, args);
    va_end(args);
    if (n > static_cast<int>(sizeof(buffer)) - 3) n = sizeof(buffer) - 3;
    buffer[n++] = '\r';
    buffer[n++] = '\n';
    LogRaw(std::string(buffer, n));
}

void CloseLog() {
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
}

} // namespace gmhfr
