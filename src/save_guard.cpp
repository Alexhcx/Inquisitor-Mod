#include "save_guard.h"
#include "config.h"
#include "logger.h"
#include "iat_hook.h"
#include "memory_guard.h"
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <algorithm>

static CRITICAL_SECTION g_saveCs;
static bool g_saveInit = false;

struct ActiveSaveHandle {
    HANDLE handle;
    wchar_t path[MAX_PATH];
    bool hadError;
};

static constexpr size_t MAX_ACTIVE_SAVES = 32;
static ActiveSaveHandle g_activeSaves[MAX_ACTIVE_SAVES] = {};

using PFN_CreateFileA = HANDLE (WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using PFN_CreateFileW = HANDLE (WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using PFN_WriteFile   = BOOL   (WINAPI*)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
using PFN_CloseHandle = BOOL   (WINAPI*)(HANDLE);

static PFN_CreateFileA g_origCreateFileA = nullptr;
static PFN_CreateFileW g_origCreateFileW = nullptr;
static PFN_WriteFile   g_origWriteFile   = nullptr;
static PFN_CloseHandle g_origCloseHandle = nullptr;

static thread_local bool t_inSaveHook = false;

static bool ContainsIgnoreCaseW(const wchar_t* haystack, const wchar_t* needle) {
    if (!haystack || !needle) return false;
    size_t nlen = wcslen(needle);
    if (nlen == 0) return true;
    for (const wchar_t* p = haystack; *p; ++p) {
        if (_wcsnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static bool IsSaveGamePathW(const wchar_t* path) {
    if (!path || !path[0]) return false;
    // Ignore our own backup folder and logs
    if (ContainsIgnoreCaseW(path, L"_InquisitorMod_Backups")) return false;
    if (ContainsIgnoreCaseW(path, L"InquisitorMod")) return false;
    if (ContainsIgnoreCaseW(path, L"d3dparams.ini")) return false;
    if (ContainsIgnoreCaseW(path, L"Inquisitor_SaveGames")) return true;
    if (ContainsIgnoreCaseW(path, L"save.dpk")) return true;
    if (ContainsIgnoreCaseW(path, L"main_save_data.dat")) return true;
    return false;
}

static void EnsureDirectoryTreeW(const wchar_t* dirPath) {
    wchar_t tmp[MAX_PATH] = {0};
    wcsncpy_s(tmp, MAX_PATH, dirPath, _TRUNCATE);
    for (wchar_t* p = tmp; *p; ++p) {
        if (*p == L'\\' || *p == L'/') {
            if (p == tmp || (p == tmp + 2 && tmp[1] == L':')) continue;
            wchar_t saved = *p;
            *p = L'\0';
            CreateDirectoryW(tmp, nullptr);
            *p = saved;
        }
    }
    CreateDirectoryW(tmp, nullptr);
}

static void PruneOldBackupsW(const wchar_t* backupDir, const wchar_t* fileBaseName) {
    if (g_config.maxBackupsPerFile == 0) return;
    wchar_t pattern[MAX_PATH] = {0};
    _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%s\\%s.*.bak", backupDir, fileBaseName);

    struct BackupEntry {
        wchar_t name[MAX_PATH];
        ULONGLONG writeTime;
    };
    BackupEntry entries[64] = {};
    size_t count = 0;

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && count < 64) {
            wcsncpy_s(entries[count].name, MAX_PATH, fd.cFileName, _TRUNCATE);
            ULARGE_INTEGER uli;
            uli.LowPart = fd.ftLastWriteTime.dwLowDateTime;
            uli.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            entries[count].writeTime = uli.QuadPart;
            count++;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (count <= g_config.maxBackupsPerFile) return;

    // Sort oldest first
    std::sort(entries, entries + count, [](const BackupEntry& a, const BackupEntry& b) {
        return a.writeTime < b.writeTime;
    });

    size_t toDelete = count - g_config.maxBackupsPerFile;
    for (size_t i = 0; i < toDelete; ++i) {
        wchar_t full[MAX_PATH] = {0};
        _snwprintf_s(full, MAX_PATH, _TRUNCATE, L"%s\\%s", backupDir, entries[i].name);
        DeleteFileW(full);
    }
}

static void BackupExistingSaveFileW(const wchar_t* saveFilePath) {
    WIN32_FILE_ATTRIBUTE_DATA attr = {};
    if (!GetFileAttributesExW(saveFilePath, GetFileExInfoStandard, &attr)) return;
    if (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
    if (attr.nFileSizeHigh == 0 && attr.nFileSizeLow == 0) return;

    wchar_t fullPath[MAX_PATH] = {0};
    if (GetFullPathNameW(saveFilePath, MAX_PATH, fullPath, nullptr) == 0) {
        wcsncpy_s(fullPath, MAX_PATH, saveFilePath, _TRUNCATE);
    }

    // Find the Inquisitor_SaveGames root so backups live neatly inside it
    const wchar_t* marker = L"Inquisitor_SaveGames";
    const wchar_t* found = nullptr;
    size_t mlen = wcslen(marker);
    for (const wchar_t* p = fullPath; *p; ++p) {
        if (_wcsnicmp(p, marker, mlen) == 0) {
            found = p;
            break;
        }
    }

    wchar_t backupDir[MAX_PATH] = {0};
    const wchar_t* fileName = wcsrchr(fullPath, L'\\');
    fileName = fileName ? (fileName + 1) : fullPath;

    if (found) {
        size_t rootLen = static_cast<size_t>((found - fullPath) + mlen);
        wchar_t rootDir[MAX_PATH] = {0};
        wcsncpy_s(rootDir, MAX_PATH, fullPath, rootLen);

        // Extract relative subfolder (e.g., "save_1")
        const wchar_t* relStart = fullPath + rootLen;
        if (*relStart == L'\\' || *relStart == L'/') relStart++;
        const wchar_t* lastSlash = wcsrchr(relStart, L'\\');
        if (lastSlash && lastSlash > relStart) {
            wchar_t subDir[MAX_PATH] = {0};
            wcsncpy_s(subDir, MAX_PATH, relStart, static_cast<size_t>(lastSlash - relStart));
            _snwprintf_s(backupDir, MAX_PATH, _TRUNCATE, L"%s\\_InquisitorMod_Backups\\%s", rootDir, subDir);
        } else {
            _snwprintf_s(backupDir, MAX_PATH, _TRUNCATE, L"%s\\_InquisitorMod_Backups", rootDir);
        }
    } else {
        // Fallback: backup next to file in _InquisitorMod_Backups
        wchar_t parent[MAX_PATH] = {0};
        wcsncpy_s(parent, MAX_PATH, fullPath, _TRUNCATE);
        wchar_t* slash = wcsrchr(parent, L'\\');
        if (slash) *slash = L'\0';
        _snwprintf_s(backupDir, MAX_PATH, _TRUNCATE, L"%s\\_InquisitorMod_Backups", parent);
    }

    EnsureDirectoryTreeW(backupDir);

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t dstPath[MAX_PATH] = {0};
    _snwprintf_s(dstPath, MAX_PATH, _TRUNCATE, L"%s\\%s.%04u%02u%02u_%02u%02u%02u.bak",
                 backupDir, fileName,
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    if (CopyFileW(fullPath, dstPath, FALSE)) {
        MemoryGuardNotifySaveBackup();
        PruneOldBackupsW(backupDir, fileName);

        char narrowSrc[MAX_PATH] = {0};
        char narrowDst[MAX_PATH] = {0};
        WideCharToMultiByte(CP_ACP, 0, fullPath, -1, narrowSrc, MAX_PATH, nullptr, nullptr);
        WideCharToMultiByte(CP_ACP, 0, dstPath, -1, narrowDst, MAX_PATH, nullptr, nullptr);
        LogInfo("[SaveGuard] Backup criado (%lu bytes): %s -> %s",
                static_cast<unsigned long>(attr.nFileSizeLow), narrowSrc, narrowDst);
    } else {
        LogWarn("[SaveGuard] Falha ao copiar backup (GetLastError=%lu)", GetLastError());
    }
}

static void RegisterSaveHandle(HANDLE h, const wchar_t* path) {
    if (h == INVALID_HANDLE_VALUE || !g_saveInit) return;
    EnterCriticalSection(&g_saveCs);
    for (size_t i = 0; i < MAX_ACTIVE_SAVES; ++i) {
        if (g_activeSaves[i].handle == nullptr || g_activeSaves[i].handle == INVALID_HANDLE_VALUE) {
            g_activeSaves[i].handle = h;
            wcsncpy_s(g_activeSaves[i].path, MAX_PATH, path, _TRUNCATE);
            g_activeSaves[i].hadError = false;
            break;
        }
    }
    LeaveCriticalSection(&g_saveCs);
}

static void HandlePreSaveCheck(const wchar_t* path, DWORD access, DWORD creationDisp) {
    bool isWrite = ((access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0) ||
                   (creationDisp == CREATE_ALWAYS || creationDisp == TRUNCATE_EXISTING);
    if (!isWrite || !IsSaveGamePathW(path)) return;

    // 1. Always backup existing save BEFORE it gets overwritten!
    BackupExistingSaveFileW(path);

    // 2. Alert the player if memory is currently at WARNING/CRITICAL or red polygon risk occurred!
    if (g_config.alertOnSaveDuringRisk && MemoryGuardIsAtRisk()) {
        MemoryHealthSnapshot snap = MemoryGuardGetLastHealth();
        bool isCrit = (snap.level == HealthLevel::CRITICAL || snap.redPolygonRisk);
        if (isCrit) {
            MemoryGuardTriggerAlertBanner(
                "SAVE GUARD WARNING: CRITICAL MEMORY! PREVIOUS BACKUP SAVED - RESTART GAME!",
                25000, true);
            LogError("[SaveGuard] ALERT: Save written during CRITICAL memory state! FreeVirt=%llu MB, TexOOM=%u",
                     snap.freeVirtualBytes / (1024 * 1024), snap.textureAllocFailures);
        } else {
            MemoryGuardTriggerAlertBanner(
                "SAVE GUARD: HIGH MEMORY USAGE (BACKUP CREATED). CONSIDER RESTARTING SOON.",
                12000, false);
            LogWarn("[SaveGuard] Save written during WARNING memory state. FreeVirt=%llu MB",
                    snap.freeVirtualBytes / (1024 * 1024));
        }
    }
}

static HANDLE WINAPI HookedCreateFileA(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    wchar_t wpath[MAX_PATH] = {0};
    bool tracked = false;
    if (g_config.enableSaveGuard && !t_inSaveHook && lpFileName) {
        t_inSaveHook = true;
        MultiByteToWideChar(CP_ACP, 0, lpFileName, -1, wpath, MAX_PATH);
        if (IsSaveGamePathW(wpath)) {
            HandlePreSaveCheck(wpath, dwDesiredAccess, dwCreationDisposition);
            tracked = true;
        }
        t_inSaveHook = false;
    }

    HANDLE h = g_origCreateFileA(lpFileName, dwDesiredAccess, dwShareMode,
                                 lpSecurityAttributes, dwCreationDisposition,
                                 dwFlagsAndAttributes, hTemplateFile);

    if (tracked && h != INVALID_HANDLE_VALUE &&
        ((dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA)) != 0)) {
        RegisterSaveHandle(h, wpath);
    }
    return h;
}

static HANDLE WINAPI HookedCreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    bool tracked = false;
    if (g_config.enableSaveGuard && !t_inSaveHook && lpFileName) {
        t_inSaveHook = true;
        if (IsSaveGamePathW(lpFileName)) {
            HandlePreSaveCheck(lpFileName, dwDesiredAccess, dwCreationDisposition);
            tracked = true;
        }
        t_inSaveHook = false;
    }

    HANDLE h = g_origCreateFileW(lpFileName, dwDesiredAccess, dwShareMode,
                                 lpSecurityAttributes, dwCreationDisposition,
                                 dwFlagsAndAttributes, hTemplateFile);

    if (tracked && h != INVALID_HANDLE_VALUE &&
        ((dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA)) != 0)) {
        RegisterSaveHandle(h, lpFileName);
    }
    return h;
}

static BOOL WINAPI HookedWriteFile(
    HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
    LPDWORD lpNumberOfBytesWritten, LPOVERLAPPED lpOverlapped) {
    DWORD localWritten = 0;
    LPDWORD pWritten = lpNumberOfBytesWritten ? lpNumberOfBytesWritten : &localWritten;
    BOOL ok = g_origWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, pWritten, lpOverlapped);

    if (g_config.enableSaveGuard && g_saveInit && !t_inSaveHook &&
        (!ok || (!lpOverlapped && *pWritten != nNumberOfBytesToWrite))) {
        t_inSaveHook = true;
        EnterCriticalSection(&g_saveCs);
        for (size_t i = 0; i < MAX_ACTIVE_SAVES; ++i) {
            if (g_activeSaves[i].handle == hFile) {
                g_activeSaves[i].hadError = true;
                LeaveCriticalSection(&g_saveCs);
                MemoryGuardNotifySaveWriteError();
                LogError("[SaveGuard] ERRO DE ESCRITA EM SAVE! Esperado=%lu, Gravado=%lu, Err=%lu",
                         nNumberOfBytesToWrite, *pWritten, GetLastError());
                t_inSaveHook = false;
                return ok;
            }
        }
        LeaveCriticalSection(&g_saveCs);
        t_inSaveHook = false;
    }
    return ok;
}

static BOOL WINAPI HookedCloseHandle(HANDLE hObject) {
    if (g_saveInit && !t_inSaveHook && hObject && hObject != INVALID_HANDLE_VALUE) {
        EnterCriticalSection(&g_saveCs);
        for (size_t i = 0; i < MAX_ACTIVE_SAVES; ++i) {
            if (g_activeSaves[i].handle == hObject) {
                g_activeSaves[i].handle = nullptr;
                g_activeSaves[i].path[0] = L'\0';
                g_activeSaves[i].hadError = false;
                break;
            }
        }
        LeaveCriticalSection(&g_saveCs);
    }
    return g_origCloseHandle(hObject);
}

void SaveGuardInit() {
    if (g_saveInit || !g_config.enableSaveGuard) return;
    InitializeCriticalSection(&g_saveCs);
    g_saveInit = true;

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (hExe) {
        bool c1 = PatchIAT(hExe, "KERNEL32.dll", "CreateFileA", reinterpret_cast<void*>(&HookedCreateFileA),
                           reinterpret_cast<void**>(&g_origCreateFileA));
        bool c2 = PatchIAT(hExe, "KERNEL32.dll", "CreateFileW", reinterpret_cast<void*>(&HookedCreateFileW),
                           reinterpret_cast<void**>(&g_origCreateFileW));
        bool c3 = PatchIAT(hExe, "KERNEL32.dll", "WriteFile", reinterpret_cast<void*>(&HookedWriteFile),
                           reinterpret_cast<void**>(&g_origWriteFile));
        bool c4 = PatchIAT(hExe, "KERNEL32.dll", "CloseHandle", reinterpret_cast<void*>(&HookedCloseHandle),
                           reinterpret_cast<void**>(&g_origCloseHandle));
        LogInfo("[SaveGuard] IAT hooks installed: CreateFileA=%d CreateFileW=%d WriteFile=%d CloseHandle=%d (MaxBackups=%u)",
                c1, c2, c3, c4, g_config.maxBackupsPerFile);
    }
}

void SaveGuardShutdown() {
    if (!g_saveInit) return;
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (hExe) {
        if (g_origCreateFileA) PatchIAT(hExe, "KERNEL32.dll", "CreateFileA", reinterpret_cast<void*>(g_origCreateFileA), nullptr);
        if (g_origCreateFileW) PatchIAT(hExe, "KERNEL32.dll", "CreateFileW", reinterpret_cast<void*>(g_origCreateFileW), nullptr);
        if (g_origWriteFile)   PatchIAT(hExe, "KERNEL32.dll", "WriteFile", reinterpret_cast<void*>(g_origWriteFile), nullptr);
        if (g_origCloseHandle) PatchIAT(hExe, "KERNEL32.dll", "CloseHandle", reinterpret_cast<void*>(g_origCloseHandle), nullptr);
    }
    DeleteCriticalSection(&g_saveCs);
    g_saveInit = false;
}
