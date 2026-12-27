#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void LogInit();
void LogShutdown();
void LogInfo(const char* fmt, ...);
void LogWarn(const char* fmt, ...);
void LogError(const char* fmt, ...);

// Writes a standalone leak report file (InquisitorMod_Leaks_Live.txt or InquisitorMod_Leaks_Exit.txt)
HANDLE OpenLeakReportFile(bool isExitReport);
void WriteRawText(HANDLE hFile, const char* fmt, ...);
