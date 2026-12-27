#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

enum class HealthLevel : int {
    OK = 0,
    WARNING = 1,
    CRITICAL = 2
};

struct MemoryHealthSnapshot {
    uint64_t totalVirtualBytes = 0;
    uint64_t freeVirtualBytes = 0;
    uint64_t usedVirtualBytes = 0;
    uint64_t largestFreeBlockBytes = 0;
    uint64_t trackedHeapLiveBytes = 0;
    uint64_t trackedHeapLiveBlocks = 0;
    uint64_t trackedVirtualLiveBytes = 0;
    uint64_t trackedVirtualLiveBlocks = 0;
    uint32_t heapAllocFailures = 0;
    uint32_t textureAllocFailures = 0;
    uint32_t oomRecoveredCount = 0;
    uint32_t saveBackupsCreated = 0;
    uint32_t saveWriteErrors = 0;
    bool     isLargeAddressAware = false;
    bool     redPolygonRisk = false;
    HealthLevel level = HealthLevel::OK;
};

void MemoryGuardInit();
void MemoryGuardShutdown();
void MemoryGuardRefreshHealth(MemoryHealthSnapshot* outSnap);
MemoryHealthSnapshot MemoryGuardGetLastHealth();

// Status flags updated by D3D8 & Save Guard
void MemoryGuardNotifyTextureOOM(bool recovered);
void MemoryGuardNotifySaveBackup();
void MemoryGuardNotifySaveWriteError();
bool MemoryGuardIsAtRisk();
void MemoryGuardTriggerAlertBanner(const char* text, DWORD durationMs, bool critical);
bool MemoryGuardGetAlertBanner(char* outBuf, size_t outSize, bool* outCritical);

// Formats a caller address as "Inquisitor.exe+0xXXXXX" if inside the main exe, else "0xXXXXXXXX"
void FormatExeAddress(uintptr_t addr, char* outBuf, size_t outSize);

// Writes Heap/VirtualAlloc leak summary into an open report file
void MemoryGuardDumpLeakReport(HANDLE hFile);
