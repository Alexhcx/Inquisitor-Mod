#include "logger.h"
#include "config.h"
#include <cstdio>
#include <cstdarg>

static CRITICAL_SECTION g_logCs;
static bool g_logInit = false;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static DWORD g_startTick = 0;

void LogInit() {
    if (g_logInit) return;
    InitializeCriticalSection(&g_logCs);
    g_logInit = true;
    g_startTick = GetTickCount();

    wchar_t dir[MAX_PATH] = {0};
    GetModDirectoryW(dir, MAX_PATH);
    wchar_t logPath[MAX_PATH] = {0};
    _snwprintf_s(logPath, MAX_PATH, _TRUNCATE, L"%s\\InquisitorMod.log", dir);

    g_logFile = CreateFileW(logPath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void LogShutdown() {
    if (!g_logInit) return;
    EnterCriticalSection(&g_logCs);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_logFile);
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&g_logCs);
    DeleteCriticalSection(&g_logCs);
    g_logInit = false;
}

static void LogV(const char* level, const char* fmt, va_list ap) {
    if (!g_logInit) return;
    char msg[2048];
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    DWORD elapsedSec = (GetTickCount() - g_startTick) / 1000;

    char line[2304];
    int len = _snprintf_s(
        line, sizeof(line), _TRUNCATE,
        "[%02u:%02u:%02u +%05lus] [%s] %s\r\n",
        st.wHour, st.wMinute, st.wSecond,
        static_cast<unsigned long>(elapsedSec),
        level, msg);

    if (len <= 0) return;

    EnterCriticalSection(&g_logCs);
    if (g_logFile != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_logFile, line, static_cast<DWORD>(len), &written, nullptr);
    }
    LeaveCriticalSection(&g_logCs);
}

void LogInfo(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV("INFO", fmt, ap);
    va_end(ap);
}

void LogWarn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV("WARN", fmt, ap);
    va_end(ap);
}

void LogError(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV("ERR ", fmt, ap);
    va_end(ap);
}

HANDLE OpenLeakReportFile(bool isExitReport) {
    wchar_t dir[MAX_PATH] = {0};
    GetModDirectoryW(dir, MAX_PATH);
    wchar_t path[MAX_PATH] = {0};
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", dir,
                 isExitReport ? L"InquisitorMod_Leaks_Exit.txt" : L"InquisitorMod_Leaks_Live.txt");
    return CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void WriteRawText(HANDLE hFile, const char* fmt, ...) {
    if (hFile == INVALID_HANDLE_VALUE) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int len = _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (len > 0) {
        DWORD written = 0;
        WriteFile(hFile, buf, static_cast<DWORD>(len), &written, nullptr);
    }
}
