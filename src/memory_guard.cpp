#include "memory_guard.h"
#include "config.h"
#include "logger.h"
#include "iat_hook.h"
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <algorithm>

#pragma intrinsic(_ReturnAddress)

// Zero-recursion open-addressed tables allocated via raw VirtualAlloc (never touching process heap!)
static constexpr uint32_t PTR_TABLE_CAP      = 1u << 19; // 524,288 slots (~8 MB)
static constexpr uint32_t PTR_TABLE_MASK     = PTR_TABLE_CAP - 1;
static constexpr uint32_t CALLSITE_TABLE_CAP = 1u << 13; // 8,192 callsites (~384 KB)
static constexpr uint32_t CALLSITE_MASK      = CALLSITE_TABLE_CAP - 1;

struct PtrSlot {
    uintptr_t ptr;       // 0 = empty, 1 = tombstone
    uint32_t  size;
    uint32_t  callerIp;
};

struct CallsiteStat {
    uint32_t callerIp;   // 0 = empty
    uint32_t isVirtual;  // 0 = HeapAlloc, 1 = VirtualAlloc
    int64_t  liveBytes;
    int64_t  liveCount;
    uint64_t totalAllocs;
    uint64_t totalBytes;
    int64_t  peakLiveBytes;
};

static CRITICAL_SECTION g_memCs;
static bool             g_memInit = false;
static PtrSlot*         g_ptrTable = nullptr;
static CallsiteStat*    g_csTable = nullptr;
static uint32_t         g_ptrCount = 0;
static uint32_t         g_ptrTombstones = 0;
static uint64_t         g_ptrOverflows = 0;

static uintptr_t        g_exeBase = 0;
static uintptr_t        g_exeEnd = 0;
static bool             g_isLAA = false;

static volatile LONG    g_heapAllocFailures = 0;
static volatile LONG    g_textureAllocFailures = 0;
static volatile LONG    g_oomRecoveredCount = 0;
static volatile LONG    g_saveBackupsCreated = 0;
static volatile LONG    g_saveWriteErrors = 0;
static volatile LONG    g_redPolygonRisk = 0;

static int64_t          g_trackedHeapLiveBytes = 0;
static int64_t          g_trackedHeapLiveBlocks = 0;
static int64_t          g_trackedVirtLiveBytes = 0;
static int64_t          g_trackedVirtLiveBlocks = 0;

static MemoryHealthSnapshot g_lastHealth;

// Alert banner state
static char             g_bannerText[256] = {0};
static DWORD            g_bannerExpireTick = 0;
static bool             g_bannerCritical = false;
static DWORD            g_lastBeepTick = 0;

// Original Win32 function pointers
using PFN_HeapAlloc          = LPVOID (WINAPI*)(HANDLE, DWORD, SIZE_T);
using PFN_HeapReAlloc        = LPVOID (WINAPI*)(HANDLE, DWORD, LPVOID, SIZE_T);
using PFN_HeapFree           = BOOL   (WINAPI*)(HANDLE, DWORD, LPVOID);
using PFN_HeapCreate         = HANDLE (WINAPI*)(DWORD, SIZE_T, SIZE_T);
using PFN_VirtualAlloc       = LPVOID (WINAPI*)(LPVOID, SIZE_T, DWORD, DWORD);
using PFN_VirtualFree        = BOOL   (WINAPI*)(LPVOID, SIZE_T, DWORD);
using PFN_GlobalMemoryStatus = VOID   (WINAPI*)(LPMEMORYSTATUS);

static PFN_HeapAlloc          g_origHeapAlloc = nullptr;
static PFN_HeapReAlloc        g_origHeapReAlloc = nullptr;
static PFN_HeapFree           g_origHeapFree = nullptr;
static PFN_HeapCreate         g_origHeapCreate = nullptr;
static PFN_VirtualAlloc       g_origVirtualAlloc = nullptr;
static PFN_VirtualFree        g_origVirtualFree = nullptr;
static PFN_GlobalMemoryStatus g_origGlobalMemoryStatus = nullptr;

static thread_local bool t_inMemHook = false;

static inline uint32_t HashPtr(uintptr_t p) {
    uint32_t x = static_cast<uint32_t>(p >> 3);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static void EnableLFHOnHeap(HANDLE hHeap) {
    if (!g_config.enableLFH || !hHeap) return;
    ULONG lfh = 2; // Low Fragmentation Heap
    HeapSetInformation(hHeap, HeapCompatibilityInformation, &lfh, sizeof(lfh));
}

static CallsiteStat* FindOrInsertCallsite(uint32_t callerIp, uint32_t isVirtual) {
    if (!g_csTable || callerIp == 0) return nullptr;
    uint32_t key = callerIp ^ (isVirtual ? 0x9E3779B9u : 0u);
    uint32_t idx = HashPtr(key) & CALLSITE_MASK;
    for (uint32_t probe = 0; probe < 128; ++probe) {
        CallsiteStat& s = g_csTable[(idx + probe) & CALLSITE_MASK];
        if (s.callerIp == 0) {
            s.callerIp = callerIp;
            s.isVirtual = isVirtual;
            return &s;
        }
        if (s.callerIp == callerIp && s.isVirtual == isVirtual) {
            return &s;
        }
    }
    return nullptr;
}

static void TrackAllocInternal(void* ptr, uint32_t size, uint32_t callerIp, bool isVirtual) {
    if (!ptr || !g_ptrTable) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    if (p <= 1) return;

    EnterCriticalSection(&g_memCs);

    CallsiteStat* cs = FindOrInsertCallsite(callerIp, isVirtual ? 1u : 0u);
    if (cs) {
        cs->totalAllocs++;
        cs->totalBytes += size;
    }

    // Track individual pointers if >= min threshold (or virtual alloc)
    bool shouldTrackPtr = isVirtual || (size >= g_config.heapTrackMinBytes);
    if (shouldTrackPtr) {
        // Prevent table from exceeding 72% load factor
        if ((g_ptrCount + g_ptrTombstones) >= (PTR_TABLE_CAP * 72 / 100)) {
            if (g_ptrTombstones > PTR_TABLE_CAP / 8) {
                // Rehash in-place would be heavy; only skip small blocks if full
                if (size < 4096 && !isVirtual) {
                    g_ptrOverflows++;
                    LeaveCriticalSection(&g_memCs);
                    return;
                }
            } else {
                g_ptrOverflows++;
                LeaveCriticalSection(&g_memCs);
                return;
            }
        }

        uint32_t idx = HashPtr(p) & PTR_TABLE_MASK;
        uint32_t firstTomb = UINT32_MAX;
        for (uint32_t probe = 0; probe < 256; ++probe) {
            uint32_t slotIdx = (idx + probe) & PTR_TABLE_MASK;
            PtrSlot& slot = g_ptrTable[slotIdx];
            if (slot.ptr == 0) {
                uint32_t target = (firstTomb != UINT32_MAX) ? firstTomb : slotIdx;
                if (firstTomb != UINT32_MAX) g_ptrTombstones--;
                g_ptrTable[target].ptr = p;
                g_ptrTable[target].size = size;
                g_ptrTable[target].callerIp = callerIp | (isVirtual ? 0x80000000u : 0u);
                g_ptrCount++;
                if (isVirtual) {
                    g_trackedVirtLiveBytes += size;
                    g_trackedVirtLiveBlocks++;
                } else {
                    g_trackedHeapLiveBytes += size;
                    g_trackedHeapLiveBlocks++;
                }
                if (cs) {
                    cs->liveBytes += size;
                    cs->liveCount++;
                    if (cs->liveBytes > cs->peakLiveBytes) cs->peakLiveBytes = cs->liveBytes;
                }
                break;
            }
            if (slot.ptr == 1 && firstTomb == UINT32_MAX) {
                firstTomb = slotIdx;
            } else if (slot.ptr == p) {
                // Pointer reused without observed free; update delta
                int64_t delta = static_cast<int64_t>(size) - static_cast<int64_t>(slot.size);
                slot.size = size;
                if (isVirtual) g_trackedVirtLiveBytes += delta;
                else g_trackedHeapLiveBytes += delta;
                if (cs) cs->liveBytes += delta;
                break;
            }
        }
    }

    LeaveCriticalSection(&g_memCs);
}

static void TrackFreeInternal(void* ptr, bool isVirtual) {
    if (!ptr || !g_ptrTable) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
    if (p <= 1) return;

    EnterCriticalSection(&g_memCs);
    uint32_t idx = HashPtr(p) & PTR_TABLE_MASK;
    for (uint32_t probe = 0; probe < 256; ++probe) {
        PtrSlot& slot = g_ptrTable[(idx + probe) & PTR_TABLE_MASK];
        if (slot.ptr == 0) break;
        if (slot.ptr == p) {
            uint32_t sz = slot.size;
            bool wasVirt = (slot.callerIp & 0x80000000u) != 0;
            uint32_t origCaller = slot.callerIp & 0x7FFFFFFFu;
            slot.ptr = 1; // tombstone
            slot.size = 0;
            slot.callerIp = 0;
            if (g_ptrCount > 0) g_ptrCount--;
            g_ptrTombstones++;

            if (wasVirt) {
                g_trackedVirtLiveBytes -= sz;
                g_trackedVirtLiveBlocks--;
            } else {
                g_trackedHeapLiveBytes -= sz;
                g_trackedHeapLiveBlocks--;
            }

            CallsiteStat* cs = FindOrInsertCallsite(origCaller, wasVirt ? 1u : 0u);
            if (cs) {
                cs->liveBytes -= sz;
                cs->liveCount--;
            }
            break;
        }
    }
    LeaveCriticalSection(&g_memCs);
    (void)isVirtual;
}

static uint32_t ResolveGameCallerIp(void* retAddr) {
    uintptr_t ip = reinterpret_cast<uintptr_t>(retAddr);
    if (ip >= g_exeBase && ip < g_exeEnd) {
        return static_cast<uint32_t>(ip);
    }
    // Walk up a few frames to find the first frame inside Inquisitor.exe (skipping CRT wrappers if any)
    void* frames[8] = {0};
    USHORT count = CaptureStackBackTrace(1, 8, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        uintptr_t f = reinterpret_cast<uintptr_t>(frames[i]);
        if (f >= g_exeBase && f < g_exeEnd) {
            return static_cast<uint32_t>(f);
        }
    }
    return static_cast<uint32_t>(ip);
}

static LPVOID WINAPI HookedHeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes) {
    LPVOID res = g_origHeapAlloc(hHeap, dwFlags, dwBytes);
    if (!res && dwBytes > 0) {
        InterlockedIncrement(&g_heapAllocFailures);
        InterlockedExchange(&g_redPolygonRisk, 1);
        MemoryGuardTriggerAlertBanner("CRITICAL ALERT: HeapAlloc FAILED (OUT OF MEMORY)!", 15000, true);
        LogError("HeapAlloc FAILED for %Iu bytes (caller=0x%08X)", dwBytes,
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(_ReturnAddress())));
        return nullptr;
    }
    if (g_config.enableHeapProfiler && !t_inMemHook && res) {
        t_inMemHook = true;
        uint32_t caller = ResolveGameCallerIp(_ReturnAddress());
        TrackAllocInternal(res, static_cast<uint32_t>(dwBytes), caller, false);
        t_inMemHook = false;
    }
    return res;
}

static LPVOID WINAPI HookedHeapReAlloc(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem, SIZE_T dwBytes) {
    if (g_config.enableHeapProfiler && !t_inMemHook && lpMem) {
        t_inMemHook = true;
        TrackFreeInternal(lpMem, false);
        t_inMemHook = false;
    }
    LPVOID res = g_origHeapReAlloc(hHeap, dwFlags, lpMem, dwBytes);
    if (!res && dwBytes > 0) {
        InterlockedIncrement(&g_heapAllocFailures);
        InterlockedExchange(&g_redPolygonRisk, 1);
        LogError("HeapReAlloc FAILED for %Iu bytes", dwBytes);
        return nullptr;
    }
    if (g_config.enableHeapProfiler && !t_inMemHook && res) {
        t_inMemHook = true;
        uint32_t caller = ResolveGameCallerIp(_ReturnAddress());
        TrackAllocInternal(res, static_cast<uint32_t>(dwBytes), caller, false);
        t_inMemHook = false;
    }
    return res;
}

static BOOL WINAPI HookedHeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem) {
    if (g_config.enableHeapProfiler && !t_inMemHook && lpMem) {
        t_inMemHook = true;
        TrackFreeInternal(lpMem, false);
        t_inMemHook = false;
    }
    return g_origHeapFree(hHeap, dwFlags, lpMem);
}

static HANDLE WINAPI HookedHeapCreate(DWORD flOptions, SIZE_T dwInitialSize, SIZE_T dwMaximumSize) {
    HANDLE h = g_origHeapCreate(flOptions, dwInitialSize, dwMaximumSize);
    if (h && g_config.enableLFH && !(flOptions & HEAP_NO_SERIALIZE)) {
        EnableLFHOnHeap(h);
    }
    return h;
}

static LPVOID WINAPI HookedVirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) {
    LPVOID res = g_origVirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
    if (!res && dwSize > 0) {
        InterlockedIncrement(&g_heapAllocFailures);
        InterlockedExchange(&g_redPolygonRisk, 1);
        MemoryGuardTriggerAlertBanner("CRITICAL ALERT: VirtualAlloc FAILED (OUT OF MEMORY)!", 15000, true);
        LogError("VirtualAlloc FAILED for %Iu bytes (caller=0x%08X)", dwSize,
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(_ReturnAddress())));
        return nullptr;
    }
    if (g_config.enableHeapProfiler && !t_inMemHook && res && (flAllocationType & MEM_COMMIT)) {
        t_inMemHook = true;
        uint32_t caller = ResolveGameCallerIp(_ReturnAddress());
        TrackAllocInternal(res, static_cast<uint32_t>(dwSize), caller, true);
        t_inMemHook = false;
    }
    return res;
}

static BOOL WINAPI HookedVirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD flFreeType) {
    if (g_config.enableHeapProfiler && !t_inMemHook && lpAddress && (flFreeType & MEM_RELEASE)) {
        t_inMemHook = true;
        TrackFreeInternal(lpAddress, true);
        t_inMemHook = false;
    }
    return g_origVirtualFree(lpAddress, dwSize, flFreeType);
}

static VOID WINAPI HookedGlobalMemoryStatus(LPMEMORYSTATUS lpBuffer) {
    if (!lpBuffer) return;
    MEMORYSTATUSEX ex = {};
    ex.dwLength = sizeof(ex);
    if (GlobalMemoryStatusEx(&ex)) {
        // FUN_0049a4a0 is the ONLY caller of GlobalMemoryStatus in Inquisitor.exe:
        // It computes internal raw-pixel cache limits as 40% / 10% / 20% of (dwTotalPhys - 48 MB).
        // On modern PCs (>= 2 GB RAM), that sets raw caches to ~1,400 MB (~6 GB WDDM VAS!),
        // preventing cache eviction until 32-bit OOM! Capping dwTotalPhys to CacheBudgetRAM_MB
        // restores healthy automatic eviction inside the engine's own cache manager.
        DWORDLONG physCap = 0x7FFF0000ULL;
        if (g_config.fixCacheBudgetFromRAM && g_config.cacheBudgetRAM_MB >= 96 && g_config.cacheBudgetRAM_MB <= 2047) {
            physCap = static_cast<DWORDLONG>(g_config.cacheBudgetRAM_MB) * 1024ULL * 1024ULL;
        }

        lpBuffer->dwLength        = sizeof(MEMORYSTATUS);
        lpBuffer->dwMemoryLoad    = ex.dwMemoryLoad;
        lpBuffer->dwTotalPhys     = static_cast<SIZE_T>((std::min)(ex.ullTotalPhys, physCap));
        lpBuffer->dwAvailPhys     = static_cast<SIZE_T>((std::min)(ex.ullAvailPhys, physCap));
        lpBuffer->dwTotalPageFile = static_cast<SIZE_T>((std::min)(ex.ullTotalPageFile, 0x7FFF0000ULL));
        lpBuffer->dwAvailPageFile = static_cast<SIZE_T>((std::min)(ex.ullAvailPageFile, 0x7FFF0000ULL));
        lpBuffer->dwTotalVirtual  = static_cast<SIZE_T>((std::min)(ex.ullTotalVirtual, static_cast<DWORDLONG>(0xFFF00000ULL)));
        lpBuffer->dwAvailVirtual  = static_cast<SIZE_T>((std::min)(ex.ullAvailVirtual, static_cast<DWORDLONG>(0xFFF00000ULL)));

        LogInfo("[MemoryGuard] GlobalMemoryStatus intercepted -> reporting TotalPhys=%lu MB (CacheBudgetRAM_MB=%u)",
                static_cast<unsigned long>(lpBuffer->dwTotalPhys / (1024 * 1024)),
                g_config.cacheBudgetRAM_MB);
    } else if (g_origGlobalMemoryStatus) {
        g_origGlobalMemoryStatus(lpBuffer);
    }
}

static uint64_t ComputeLargestFreeVirtualBlock() {
    uint64_t largest = 0;
    MEMORY_BASIC_INFORMATION mbi = {};
    uintptr_t addr = 0;
    const uintptr_t maxAddr = g_isLAA ? 0xFFF00000u : 0x7FFF0000u;
    while (addr < maxAddr) {
        SIZE_T ret = VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi));
        if (ret == 0) break;
        if (mbi.State == MEM_FREE && mbi.RegionSize > largest) {
            largest = mbi.RegionSize;
        }
        uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= addr) break;
        addr = next;
    }
    return largest;
}

void FormatExeAddress(uintptr_t addr, char* outBuf, size_t outSize) {
    if (addr >= g_exeBase && addr < g_exeEnd) {
        _snprintf_s(outBuf, outSize, _TRUNCATE, "Inquisitor.exe+0x%06X (0x%08X)",
                    static_cast<unsigned>(addr - g_exeBase), static_cast<unsigned>(addr));
    } else {
        _snprintf_s(outBuf, outSize, _TRUNCATE, "0x%08X", static_cast<unsigned>(addr));
    }
}

void MemoryGuardInit() {
    if (g_memInit) return;
    InitializeCriticalSection(&g_memCs);
    g_memInit = true;

    HMODULE hExe = GetModuleHandleW(nullptr);
    g_exeBase = reinterpret_cast<uintptr_t>(hExe);
    if (hExe) {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hExe);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<BYTE*>(hExe) + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                g_exeEnd = g_exeBase + nt->OptionalHeader.SizeOfImage;
                g_isLAA = (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
            }
        }
    }

    // Enable LFH on existing process heaps
    if (g_config.enableLFH) {
        EnableLFHOnHeap(GetProcessHeap());
        HANDLE heaps[64] = {};
        DWORD n = GetProcessHeaps(64, heaps);
        for (DWORD i = 0; i < n && i < 64; ++i) {
            EnableLFHOnHeap(heaps[i]);
        }
        LogInfo("Low Fragmentation Heap (LFH) enabled across %lu process heaps.", static_cast<unsigned long>(n));
    }

    if (g_config.enableHeapProfiler) {
        g_ptrTable = static_cast<PtrSlot*>(
            VirtualAlloc(nullptr, PTR_TABLE_CAP * sizeof(PtrSlot), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        g_csTable = static_cast<CallsiteStat*>(
            VirtualAlloc(nullptr, CALLSITE_TABLE_CAP * sizeof(CallsiteStat), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    }

    // Install IAT hooks on the main executable ONLY
    if (hExe) {
        if (g_config.enableHeapProfiler) {
            bool h1 = PatchIAT(hExe, "KERNEL32.dll", "HeapAlloc", reinterpret_cast<void*>(&HookedHeapAlloc),
                               reinterpret_cast<void**>(&g_origHeapAlloc));
            bool h2 = PatchIAT(hExe, "KERNEL32.dll", "HeapReAlloc", reinterpret_cast<void*>(&HookedHeapReAlloc),
                               reinterpret_cast<void**>(&g_origHeapReAlloc));
            bool h3 = PatchIAT(hExe, "KERNEL32.dll", "HeapFree", reinterpret_cast<void*>(&HookedHeapFree),
                               reinterpret_cast<void**>(&g_origHeapFree));
            bool h4 = PatchIAT(hExe, "KERNEL32.dll", "HeapCreate", reinterpret_cast<void*>(&HookedHeapCreate),
                               reinterpret_cast<void**>(&g_origHeapCreate));
            bool h5 = PatchIAT(hExe, "KERNEL32.dll", "VirtualAlloc", reinterpret_cast<void*>(&HookedVirtualAlloc),
                               reinterpret_cast<void**>(&g_origVirtualAlloc));
            bool h6 = PatchIAT(hExe, "KERNEL32.dll", "VirtualFree", reinterpret_cast<void*>(&HookedVirtualFree),
                               reinterpret_cast<void**>(&g_origVirtualFree));
            LogInfo("Memory IAT hooks installed: HeapAlloc=%d ReAlloc=%d Free=%d Create=%d VirtualAlloc=%d VirtualFree=%d",
                    h1, h2, h3, h4, h5, h6);
        }
        if (g_config.fixGlobalMemoryStatus) {
            bool hg = PatchIAT(hExe, "KERNEL32.dll", "GlobalMemoryStatus",
                               reinterpret_cast<void*>(&HookedGlobalMemoryStatus),
                               reinterpret_cast<void**>(&g_origGlobalMemoryStatus));
            LogInfo("GlobalMemoryStatus legacy fix installed: %d", hg);
        }
    }

    MemoryHealthSnapshot snap;
    MemoryGuardRefreshHealth(&snap);
    LogInfo("Process Virtual Memory: Total=%llu MB, Free=%llu MB, Used=%llu MB, LargestContiguous=%llu MB, LAA=%s",
            snap.totalVirtualBytes / (1024 * 1024),
            snap.freeVirtualBytes / (1024 * 1024),
            snap.usedVirtualBytes / (1024 * 1024),
            snap.largestFreeBlockBytes / (1024 * 1024),
            g_isLAA ? "YES (4GB)" : "NO (2GB - APPLY 4GB PATCH!)");
}

void MemoryGuardShutdown() {
    if (!g_memInit) return;
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (hExe) {
        if (g_origHeapAlloc)          PatchIAT(hExe, "KERNEL32.dll", "HeapAlloc", reinterpret_cast<void*>(g_origHeapAlloc), nullptr);
        if (g_origHeapReAlloc)        PatchIAT(hExe, "KERNEL32.dll", "HeapReAlloc", reinterpret_cast<void*>(g_origHeapReAlloc), nullptr);
        if (g_origHeapFree)           PatchIAT(hExe, "KERNEL32.dll", "HeapFree", reinterpret_cast<void*>(g_origHeapFree), nullptr);
        if (g_origHeapCreate)         PatchIAT(hExe, "KERNEL32.dll", "HeapCreate", reinterpret_cast<void*>(g_origHeapCreate), nullptr);
        if (g_origVirtualAlloc)       PatchIAT(hExe, "KERNEL32.dll", "VirtualAlloc", reinterpret_cast<void*>(g_origVirtualAlloc), nullptr);
        if (g_origVirtualFree)        PatchIAT(hExe, "KERNEL32.dll", "VirtualFree", reinterpret_cast<void*>(g_origVirtualFree), nullptr);
        if (g_origGlobalMemoryStatus) PatchIAT(hExe, "KERNEL32.dll", "GlobalMemoryStatus", reinterpret_cast<void*>(g_origGlobalMemoryStatus), nullptr);
    }
    if (g_ptrTable) { VirtualFree(g_ptrTable, 0, MEM_RELEASE); g_ptrTable = nullptr; }
    if (g_csTable)  { VirtualFree(g_csTable, 0, MEM_RELEASE);  g_csTable = nullptr; }
    DeleteCriticalSection(&g_memCs);
    g_memInit = false;
}

void MemoryGuardRefreshHealth(MemoryHealthSnapshot* outSnap) {
    MemoryHealthSnapshot snap = {};
    MEMORYSTATUSEX ex = {};
    ex.dwLength = sizeof(ex);
    if (GlobalMemoryStatusEx(&ex)) {
        snap.totalVirtualBytes = ex.ullTotalVirtual;
        snap.freeVirtualBytes  = ex.ullAvailVirtual;
        snap.usedVirtualBytes  = (ex.ullTotalVirtual > ex.ullAvailVirtual)
                                   ? (ex.ullTotalVirtual - ex.ullAvailVirtual) : 0;
    }
    snap.largestFreeBlockBytes = ComputeLargestFreeVirtualBlock();

    if (g_memInit) {
        EnterCriticalSection(&g_memCs);
        snap.trackedHeapLiveBytes    = g_trackedHeapLiveBytes > 0 ? static_cast<uint64_t>(g_trackedHeapLiveBytes) : 0;
        snap.trackedHeapLiveBlocks   = g_trackedHeapLiveBlocks > 0 ? static_cast<uint64_t>(g_trackedHeapLiveBlocks) : 0;
        snap.trackedVirtualLiveBytes = g_trackedVirtLiveBytes > 0 ? static_cast<uint64_t>(g_trackedVirtLiveBytes) : 0;
        snap.trackedVirtualLiveBlocks = g_trackedVirtLiveBlocks > 0 ? static_cast<uint64_t>(g_trackedVirtLiveBlocks) : 0;
        LeaveCriticalSection(&g_memCs);
    }

    snap.heapAllocFailures    = static_cast<uint32_t>(g_heapAllocFailures);
    snap.textureAllocFailures = static_cast<uint32_t>(g_textureAllocFailures);
    snap.oomRecoveredCount    = static_cast<uint32_t>(g_oomRecoveredCount);
    snap.saveBackupsCreated   = static_cast<uint32_t>(g_saveBackupsCreated);
    snap.saveWriteErrors      = static_cast<uint32_t>(g_saveWriteErrors);
    snap.isLargeAddressAware  = g_isLAA;
    snap.redPolygonRisk       = (g_redPolygonRisk != 0);

    uint64_t freeMB = snap.freeVirtualBytes / (1024 * 1024);
    uint64_t largestMB = snap.largestFreeBlockBytes / (1024 * 1024);
    if (snap.redPolygonRisk || freeMB <= g_config.criticalFreeVirtualMB || largestMB < 64) {
        snap.level = HealthLevel::CRITICAL;
    } else if (freeMB <= g_config.warnFreeVirtualMB || largestMB < 160) {
        snap.level = HealthLevel::WARNING;
    } else {
        snap.level = HealthLevel::OK;
    }

    if (g_memInit) {
        EnterCriticalSection(&g_memCs);
        g_lastHealth = snap;
        LeaveCriticalSection(&g_memCs);
    }
    if (outSnap) *outSnap = snap;
}

MemoryHealthSnapshot MemoryGuardGetLastHealth() {
    MemoryHealthSnapshot snap = {};
    if (!g_memInit) return snap;
    EnterCriticalSection(&g_memCs);
    snap = g_lastHealth;
    LeaveCriticalSection(&g_memCs);
    return snap;
}

void MemoryGuardNotifyTextureOOM(bool recovered) {
    if (recovered) {
        InterlockedIncrement(&g_oomRecoveredCount);
    } else {
        InterlockedIncrement(&g_textureAllocFailures);
        InterlockedExchange(&g_redPolygonRisk, 1);
        MemoryGuardTriggerAlertBanner(
            "CRITICAL ALERT: TEXTURE ALLOCATION FAILED (RED POLYGON RISK)! RESTART GAME!",
            30000, true);
    }
}

void MemoryGuardNotifySaveBackup() {
    InterlockedIncrement(&g_saveBackupsCreated);
}

void MemoryGuardNotifySaveWriteError() {
    InterlockedIncrement(&g_saveWriteErrors);
    MemoryGuardTriggerAlertBanner(
        "ERRO AO GRAVAR SAVE! BACKUP ANTERIOR PRESERVADO EM _InquisitorMod_Backups",
        30000, true);
}

bool MemoryGuardIsAtRisk() {
    if (g_redPolygonRisk != 0) return true;
    MemoryHealthSnapshot snap = MemoryGuardGetLastHealth();
    return snap.level != HealthLevel::OK;
}

void MemoryGuardTriggerAlertBanner(const char* text, DWORD durationMs, bool critical) {
    if (!g_memInit || !text) return;
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_memCs);
    strncpy_s(g_bannerText, sizeof(g_bannerText), text, _TRUNCATE);
    g_bannerExpireTick = now + durationMs;
    g_bannerCritical = critical;
    bool shouldBeep = critical && g_config.audioAlertOnCritical && ((now - g_lastBeepTick) > 5000);
    if (shouldBeep) g_lastBeepTick = now;
    LeaveCriticalSection(&g_memCs);

    if (shouldBeep) {
        MessageBeep(MB_ICONEXCLAMATION);
    }
}

bool MemoryGuardGetAlertBanner(char* outBuf, size_t outSize, bool* outCritical) {
    if (!g_memInit || !outBuf || outSize == 0) return false;
    DWORD now = GetTickCount();
    EnterCriticalSection(&g_memCs);
    bool active = (g_bannerText[0] != '\0') && (static_cast<LONG>(g_bannerExpireTick - now) > 0);
    if (active) {
        strncpy_s(outBuf, outSize, g_bannerText, _TRUNCATE);
        if (outCritical) *outCritical = g_bannerCritical;
    }
    LeaveCriticalSection(&g_memCs);
    return active;
}

void MemoryGuardDumpLeakReport(HANDLE hFile) {
    if (!g_memInit || !g_csTable || hFile == INVALID_HANDLE_VALUE) return;

    MemoryHealthSnapshot snap;
    MemoryGuardRefreshHealth(&snap);

    WriteRawText(hFile, "====================================================================\r\n");
    WriteRawText(hFile, "INQUISITOR MOD - MEMORY & LEAK DIAGNOSTIC REPORT\r\n");
    WriteRawText(hFile, "====================================================================\r\n");
    WriteRawText(hFile, "LAA (4GB Patch):         %s\r\n", snap.isLargeAddressAware ? "YES (4GB)" : "NO (2GB)");
    WriteRawText(hFile, "Virtual Address Space:   Used=%llu MB / Total=%llu MB (Free=%llu MB, LargestContiguous=%llu MB)\r\n",
                 snap.usedVirtualBytes / (1024 * 1024),
                 snap.totalVirtualBytes / (1024 * 1024),
                 snap.freeVirtualBytes / (1024 * 1024),
                 snap.largestFreeBlockBytes / (1024 * 1024));
    WriteRawText(hFile, "Tracked Heap Live:       %llu KB (%llu blocks)\r\n",
                 snap.trackedHeapLiveBytes / 1024, snap.trackedHeapLiveBlocks);
    WriteRawText(hFile, "Tracked VirtualAlloc:    %llu KB (%llu blocks)\r\n",
                 snap.trackedVirtualLiveBytes / 1024, snap.trackedVirtualLiveBlocks);
    WriteRawText(hFile, "Failures / Recoveries:   TexOOM=%u | OOMRecovered=%u | HeapFail=%u | SaveBackups=%u | SaveErr=%u\r\n",
                 snap.textureAllocFailures, snap.oomRecoveredCount, snap.heapAllocFailures,
                 snap.saveBackupsCreated, snap.saveWriteErrors);
    WriteRawText(hFile, "Pointer Table Overflows: %llu (LiveSlots=%u / %u)\r\n\r\n",
                 g_ptrOverflows, g_ptrCount, PTR_TABLE_CAP);

    // Copy active callsites to stack/temp array for sorting (allocated via VirtualAlloc)
    CallsiteStat* sorted = static_cast<CallsiteStat*>(
        VirtualAlloc(nullptr, CALLSITE_TABLE_CAP * sizeof(CallsiteStat), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!sorted) return;

    uint32_t count = 0;
    EnterCriticalSection(&g_memCs);
    for (uint32_t i = 0; i < CALLSITE_TABLE_CAP; ++i) {
        if (g_csTable[i].callerIp != 0 && (g_csTable[i].liveBytes > 0 || g_csTable[i].totalBytes > 65536)) {
            sorted[count++] = g_csTable[i];
        }
    }
    LeaveCriticalSection(&g_memCs);

    std::sort(sorted, sorted + count, [](const CallsiteStat& a, const CallsiteStat& b) {
        return a.liveBytes > b.liveBytes;
    });

    WriteRawText(hFile, "--- TOP 30 HEAP / VIRTUALALLOC CALLSITES BY LIVE BYTES ---\r\n");
    WriteRawText(hFile, "%-36s | %-5s | %10s | %9s | %10s | %10s\r\n",
                 "Caller", "Type", "Live(KB)", "LiveCnt", "Peak(KB)", "TotalAllocs");
    WriteRawText(hFile, "-------------------------------------+-------+------------+-----------+------------+-----------\r\n");
    uint32_t limit = (count < 30) ? count : 30;
    for (uint32_t i = 0; i < limit; ++i) {
        char addrStr[64];
        FormatExeAddress(sorted[i].callerIp, addrStr, sizeof(addrStr));
        WriteRawText(hFile, "%-36s | %-5s | %10lld | %9lld | %10lld | %10llu\r\n",
                     addrStr,
                     sorted[i].isVirtual ? "VIRT" : "HEAP",
                     sorted[i].liveBytes / 1024,
                     sorted[i].liveCount,
                     sorted[i].peakLiveBytes / 1024,
                     sorted[i].totalAllocs);
    }
    WriteRawText(hFile, "\r\n");
    VirtualFree(sorted, 0, MEM_RELEASE);
}
