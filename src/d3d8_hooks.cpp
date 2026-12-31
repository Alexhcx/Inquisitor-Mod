#include "d3d8_hooks.h"
#include "config.h"
#include "logger.h"
#include "memory_guard.h"
#include "engine_patches.h"
#include "hud_overlay.h"
#include "camera_zoom.h"
#include "ui_scaling.h"
#include "potion_hotkeys.h"
#include "graphics_enhancements.h"
#include <intrin.h>
#include <cstdio>
#include <cstring>
#include <algorithm>

#pragma intrinsic(_ReturnAddress)

enum class D3DResKind : uint8_t {
    Texture = 0,
    VertexBuffer = 1,
    IndexBuffer = 2,
    ImageSurface = 3
};

struct D3DResRecord {
    uintptr_t  ptr;         // 0 = empty, 1 = tombstone
    uint64_t   bytes;
    uint32_t   width;
    uint32_t   height;
    uint32_t   format;
    uint32_t   pool;
    uint32_t   callerFrames[4];
    DWORD      createdTick;
    D3DResKind kind;
};

struct D3DCallsiteAgg {
    uint32_t   callerIp;
    uint32_t   frame1;
    D3DResKind kind;
    uint32_t   pool;
    uint32_t   liveCount;
    uint64_t   liveBytes;
    uint32_t   sampleW;
    uint32_t   sampleH;
};

struct VTableReleaseEntry {
    void**              vtable;
    PFN_IUnknown_Release origRelease;
};

static constexpr uint32_t RES_TABLE_CAP  = 1u << 18; // 262,144 live D3D8 objects (~12 MB)
static constexpr uint32_t RES_TABLE_MASK = RES_TABLE_CAP - 1;

static CRITICAL_SECTION   g_d3dCs;
static bool               g_d3dInit = false;
static D3DResRecord*      g_resTable = nullptr;
static D3D8StatsSnapshot  g_d3dStats = {};

static VTableReleaseEntry g_relEntries[16] = {};
static size_t             g_relEntryCount = 0;

// Hooked D3D8 & Device original function pointers
static PFN_IDirect3D8_CreateDevice          g_origCreateDevice = nullptr;
static PFN_IUnknown_Release                 g_origDeviceRelease = nullptr;
static PFN_Device_GetAvailableTextureMem    g_origGetAvailTexMem = nullptr;
static PFN_Device_ResourceManagerDiscardBytes g_origDiscardBytes = nullptr;
static PFN_Device_Reset                     g_origReset = nullptr;
static PFN_Device_Present                   g_origPresent = nullptr;
static PFN_Device_GetBackBuffer             g_origGetBackBuffer = nullptr;
static PFN_Device_CreateTexture             g_origCreateTexture = nullptr;
static PFN_Device_CreateVertexBuffer        g_origCreateVB = nullptr;
static PFN_Device_CreateIndexBuffer         g_origCreateIB = nullptr;
static PFN_Device_CreateImageSurface        g_origCreateImageSurface = nullptr;
static PFN_Device_GetRenderTarget           g_origGetRenderTarget = nullptr;
static PFN_Device_BeginScene                g_origBeginScene = nullptr;
static PFN_Device_EndScene                  g_origEndScene = nullptr;
static PFN_Device_Clear                     g_origClear = nullptr;

static void* g_activeDevice = nullptr;
static void* g_d3d8Obj = nullptr;
static UINT  g_adapterIdx = 0;
static HWND  g_deviceHwnd = nullptr;
static UINT  g_bbWidth = 1024;
static UINT  g_bbHeight = 768;
static RECT  g_borderlessMonRect = {0, 0, 0, 0};
static bool  g_borderlessActive = false;
static bool  g_useDwmFlushVSync = false;
static bool  g_dpiAwarenessSet = false;
static DWORD g_lastHealthTick = 0;
static DWORD g_lastTelemetryTick = 0;
static DWORD g_lastEvictTick = 0;
static bool  g_f9WasDown = false;
static bool  g_f10WasDown = false;

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR)
static constexpr uintptr_t INQ_EXE_BASE             = 0x00400000u;
static constexpr uintptr_t INQ_SIG_VA               = 0x0058C98Fu; // ZCombine2 prologue bytes (unpatched prefix)
static constexpr uintptr_t INQ_INIT_SCREEN_W_VA     = 0x006FE734u; // InitialScreenWidth
static constexpr uintptr_t INQ_INIT_SCREEN_H_VA     = 0x006FE738u; // InitialScreenHeight
static constexpr uintptr_t INQ_START_WINDOWED_VA    = 0x006FE774u; // StartWindowed flag
static constexpr uintptr_t INQ_SAVED_WND_STYLE_VA   = 0x0085D398u; // Saved windowed GWL_STYLE (FUN_00403e40 / FUN_00405660)
static constexpr uintptr_t INQ_SAVED_CLIENT_RECT_VA = 0x0085D4DCu; // Saved windowed ClientRect
static constexpr uintptr_t INQ_SAVED_WINDOW_RECT_VA = 0x0085D4ECu; // Saved windowed WindowRect (used by FUN_00404fb0 SetWindowPos)

using PFN_DwmFlush = HRESULT (WINAPI*)();
static PFN_DwmFlush g_pfnDwmFlush = nullptr;
static bool         g_dwmFlushResolved = false;

static bool IsInquisitorProcess() {
    static int cached = -1;
    if (cached != -1) return cached == 1;

    HMODULE hMain = GetModuleHandleW(nullptr);
    if (reinterpret_cast<uintptr_t>(hMain) != INQ_EXE_BASE) {
        cached = 0;
        return false;
    }

    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(reinterpret_cast<const void*>(INQ_SIG_VA), &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        cached = 0;
        return false;
    }

    static const BYTE kSig[9] = {0x8B, 0x95, 0xF0, 0xFD, 0xFF, 0xFF, 0x8B, 0x42, 0x04};
    cached = (memcmp(reinterpret_cast<const void*>(INQ_SIG_VA), kSig, sizeof(kSig)) == 0) ? 1 : 0;
    return cached == 1;
}

static void SafeWriteGameGlobal(uintptr_t va, const void* data, size_t len) {
    if (!IsInquisitorProcess() || !data || len == 0) return;
    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(reinterpret_cast<const void*>(va), &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT) {
        return;
    }
    DWORD p = mbi.Protect & 0xFFu;
    if (p != PAGE_READWRITE && p != PAGE_EXECUTE_READWRITE && p != PAGE_WRITECOPY && p != PAGE_EXECUTE_WRITECOPY) {
        return;
    }
    memcpy(reinterpret_cast<void*>(va), data, len);
}

static void TryEnableDpiAwareness() {
    if (g_dpiAwarenessSet || !IsInquisitorProcess() || !g_config.borderlessFullscreen) return;
    g_dpiAwarenessSet = true;

    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (!hUser32) return;

    // Prefer Per-Monitor v2 on Windows 10 1703+ so GetMonitorInfoW returns physical native pixels
    using PFN_SetProcessDpiAwarenessContext = BOOL (WINAPI*)(HANDLE);
    auto fnSetCtx = reinterpret_cast<PFN_SetProcessDpiAwarenessContext>(
        GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
    if (fnSetCtx && fnSetCtx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
        LogInfo("[Display] Enabled DPI awareness (Per-Monitor v2).");
        return;
    }

    using PFN_SetProcessDPIAware = BOOL (WINAPI*)();
    auto fnSetAware = reinterpret_cast<PFN_SetProcessDPIAware>(
        GetProcAddress(hUser32, "SetProcessDPIAware"));
    if (fnSetAware && fnSetAware()) {
        LogInfo("[Display] Enabled DPI awareness (System DPI Aware).");
    }
}

static void CallDwmFlush() {
    if (!g_dwmFlushResolved) {
        g_dwmFlushResolved = true;
        HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
        if (hDwm) {
            g_pfnDwmFlush = reinterpret_cast<PFN_DwmFlush>(GetProcAddress(hDwm, "DwmFlush"));
        }
    }
    if (g_pfnDwmFlush) {
        g_pfnDwmFlush();
    }
}

static bool QueryMonitorRectAndFormat(void* pD3D8, UINT adapter, HWND hWnd, RECT* outMonRect, DWORD* outDesktopFmt) {
    HMONITOR hMon = nullptr;
    DWORD desktopFmt = D3D8FMT_X8R8G8B8;

    if (pD3D8) {
        void** vt = *reinterpret_cast<void***>(pD3D8);
        if (vt) {
            auto fnGetMon = reinterpret_cast<PFN_IDirect3D8_GetAdapterMonitor>(
                vt[D3D8VTable::IDirect3D8_GetAdapterMonitor]);
            if (fnGetMon) {
                hMon = fnGetMon(pD3D8, adapter);
            }
            auto fnGetMode = reinterpret_cast<PFN_IDirect3D8_GetAdapterDisplayMode>(
                vt[D3D8VTable::IDirect3D8_GetAdapterDisplayMode]);
            D3D8DISPLAYMODE dm = {};
            if (fnGetMode && SUCCEEDED(fnGetMode(pD3D8, adapter, &dm)) && dm.Format != 0) {
                desktopFmt = dm.Format;
            }
        }
    }

    if (!hMon && hWnd) {
        hMon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTOPRIMARY);
    }
    if (!hMon) {
        POINT pt = {0, 0};
        hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        if (outMonRect) *outMonRect = mi.rcMonitor;
        if (outDesktopFmt) *outDesktopFmt = desktopFmt;
        return true;
    }

    if (outMonRect) {
        outMonRect->left = 0;
        outMonRect->top = 0;
        outMonRect->right = GetSystemMetrics(SM_CXSCREEN);
        outMonRect->bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    if (outDesktopFmt) *outDesktopFmt = desktopFmt;
    return outMonRect && (outMonRect->right > outMonRect->left) && (outMonRect->bottom > outMonRect->top);
}

static void ApplyBorderlessWindowStyleAndRect(HWND hWnd, const RECT& monRect, bool updateGameGlobals, bool initialShow) {
    if (!hWnd || !IsWindow(hWnd)) return;
    int monX = monRect.left;
    int monY = monRect.top;
    int monW = monRect.right - monRect.left;
    int monH = monRect.bottom - monRect.top;
    if (monW <= 0 || monH <= 0) return;

    LONG style = GetWindowLongA(hWnd, GWL_STYLE);
    LONG newStyle = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER | WS_DLGFRAME))
                  | WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
    if (newStyle != style) {
        SetWindowLongA(hWnd, GWL_STYLE, newStyle);
    }

    LONG exStyle = GetWindowLongA(hWnd, GWL_EXSTYLE);
    LONG newExStyle = exStyle & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
    if (newExStyle != exStyle) {
        SetWindowLongA(hWnd, GWL_EXSTYLE, newExStyle);
    }

    UINT swpFlags = SWP_FRAMECHANGED;
    if (initialShow) {
        swpFlags |= SWP_SHOWWINDOW;
        SetWindowPos(hWnd, HWND_NOTOPMOST, monX, monY, monW, monH, swpFlags);
    } else {
        swpFlags |= SWP_NOZORDER | SWP_NOACTIVATE;
        SetWindowPos(hWnd, nullptr, monX, monY, monW, monH, swpFlags);
    }

    if (updateGameGlobals && IsInquisitorProcess()) {
        RECT clientRect = {0, 0, monW, monH};
        BOOL windowedFlag = TRUE;
        SafeWriteGameGlobal(INQ_SAVED_WND_STYLE_VA, &newStyle, sizeof(newStyle));
        SafeWriteGameGlobal(INQ_SAVED_WINDOW_RECT_VA, &monRect, sizeof(monRect));
        SafeWriteGameGlobal(INQ_SAVED_CLIENT_RECT_VA, &clientRect, sizeof(clientRect));
        SafeWriteGameGlobal(INQ_START_WINDOWED_VA, &windowedFlag, sizeof(windowedFlag));
        if (g_config.borderlessUseNativeResolution) {
            UINT uW = static_cast<UINT>(monW);
            UINT uH = static_cast<UINT>(monH);
            SafeWriteGameGlobal(INQ_INIT_SCREEN_W_VA, &uW, sizeof(uW));
            SafeWriteGameGlobal(INQ_INIT_SCREEN_H_VA, &uH, sizeof(uH));
        }
    }
}

static void EnsureBorderlessWindowAligned() {
    if (!g_borderlessActive || !g_deviceHwnd || !IsWindow(g_deviceHwnd)) return;
    if (IsIconic(g_deviceHwnd)) return; // Respect user minimize / Alt+Tab

    RECT rc = {};
    if (!GetWindowRect(g_deviceHwnd, &rc)) return;
    LONG style = GetWindowLongA(g_deviceHwnd, GWL_STYLE);
    bool hasFrame = (style & (WS_CAPTION | WS_THICKFRAME | WS_BORDER)) != 0;
    bool wrongPos = (rc.left != g_borderlessMonRect.left ||
                     rc.top != g_borderlessMonRect.top ||
                     rc.right != g_borderlessMonRect.right ||
                     rc.bottom != g_borderlessMonRect.bottom);
    if (hasFrame || wrongPos) {
        ApplyBorderlessWindowStyleAndRect(g_deviceHwnd, g_borderlessMonRect, false, false);
    }
}

struct DisplayOverrideResult {
    bool appliedBorderless;
    bool triedCopyVSync;
    bool triedFullscreenIntervalOne;
};

static DisplayOverrideResult PrepareDisplayPresentParams(
    void* pD3D8, UINT adapter, HWND hWnd, D3D8PRESENT_PARAMETERS* pPP) {
    DisplayOverrideResult res = {false, false, false};
    if (!pPP) return res;

    // 1. Borderless Fullscreen (Inquisitor.exe only so external unit test harness windows are untouched)
    if (g_config.borderlessFullscreen && IsInquisitorProcess() && hWnd) {
        RECT monRect = {};
        DWORD desktopFmt = D3D8FMT_X8R8G8B8;
        if (QueryMonitorRectAndFormat(pD3D8, adapter, hWnd, &monRect, &desktopFmt)) {
            int monW = monRect.right - monRect.left;
            int monH = monRect.bottom - monRect.top;
            if (monW > 0 && monH > 0) {
                pPP->Windowed = TRUE;
                pPP->BackBufferFormat = desktopFmt;
                pPP->FullScreen_RefreshRateInHz = 0;
                pPP->FullScreen_PresentationInterval = D3D8PRESENT_INTERVAL_DEFAULT;
                if (!pPP->hDeviceWindow) {
                    pPP->hDeviceWindow = hWnd;
                }
                if (g_config.borderlessUseNativeResolution) {
                    pPP->BackBufferWidth = static_cast<UINT>(monW);
                    pPP->BackBufferHeight = static_cast<UINT>(monH);
                }
                g_borderlessMonRect = monRect;
                g_borderlessActive = true;
                res.appliedBorderless = true;
                ApplyBorderlessWindowStyleAndRect(hWnd, monRect, true, true);
            }
        }
    } else {
        g_borderlessActive = false;
    }

    // 2. VSync override (works for both Borderless/Windowed and Exclusive Fullscreen)
    if (g_config.enableVSync) {
        if (pPP->Windowed) {
            pPP->SwapEffect = D3D8SWAPEFFECT_COPY_VSYNC;
            pPP->BackBufferCount = 1;
            pPP->MultiSampleType = 0;
            pPP->FullScreen_RefreshRateInHz = 0;
            pPP->FullScreen_PresentationInterval = D3D8PRESENT_INTERVAL_DEFAULT;
            res.triedCopyVSync = true;
        } else {
            pPP->FullScreen_PresentationInterval = D3D8PRESENT_INTERVAL_ONE;
            res.triedFullscreenIntervalOne = true;
        }
    } else {
        if (pPP->Windowed) {
            if (pPP->SwapEffect == D3D8SWAPEFFECT_COPY_VSYNC) {
                pPP->SwapEffect = D3D8SWAPEFFECT_DISCARD;
            }
            pPP->FullScreen_RefreshRateInHz = 0;
            pPP->FullScreen_PresentationInterval = D3D8PRESENT_INTERVAL_DEFAULT;
        } else {
            pPP->FullScreen_PresentationInterval = D3D8PRESENT_INTERVAL_IMMEDIATE;
        }
    }

    return res;
}

static inline uint32_t HashD3DPtr(uintptr_t p) {
    uint32_t x = static_cast<uint32_t>(p >> 3);
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static bool PatchVTableSlot(void* comObj, size_t slotIdx, void* newFn, void** outOrig) {
    if (!comObj || !newFn) return false;
    void** vtable = *reinterpret_cast<void***>(comObj);
    if (!vtable) return false;
    if (vtable[slotIdx] == newFn) return true; // already patched

    DWORD oldProt = 0;
    if (!VirtualProtect(&vtable[slotIdx], sizeof(void*), PAGE_READWRITE, &oldProt)) {
        return false;
    }
    if (outOrig && *outOrig == nullptr) {
        *outOrig = vtable[slotIdx];
    }
    vtable[slotIdx] = newFn;
    VirtualProtect(&vtable[slotIdx], sizeof(void*), oldProt, &oldProt);
    return true;
}

static ULONG STDMETHODCALLTYPE HookedResourceRelease(void* self) {
    PFN_IUnknown_Release orig = nullptr;
    void** vt = self ? *reinterpret_cast<void***>(self) : nullptr;

    EnterCriticalSection(&g_d3dCs);
    for (size_t i = 0; i < g_relEntryCount; ++i) {
        if (g_relEntries[i].vtable == vt) {
            orig = g_relEntries[i].origRelease;
            break;
        }
    }
    LeaveCriticalSection(&g_d3dCs);

    if (!orig) return 0;
    ULONG refCount = orig(self);

    if (refCount == 0 && g_resTable && self) {
        uintptr_t p = reinterpret_cast<uintptr_t>(self);
        EnterCriticalSection(&g_d3dCs);
        uint32_t idx = HashD3DPtr(p) & RES_TABLE_MASK;
        for (uint32_t probe = 0; probe < 256; ++probe) {
            D3DResRecord& rec = g_resTable[(idx + probe) & RES_TABLE_MASK];
            if (rec.ptr == 0) break;
            if (rec.ptr == p) {
                switch (rec.kind) {
                    case D3DResKind::Texture:
                        if (g_d3dStats.liveTextures > 0) g_d3dStats.liveTextures--;
                        if (g_d3dStats.liveTextureBytes >= rec.bytes) g_d3dStats.liveTextureBytes -= rec.bytes;
                        else g_d3dStats.liveTextureBytes = 0;
                        break;
                    case D3DResKind::VertexBuffer:
                    case D3DResKind::IndexBuffer:
                        if (g_d3dStats.liveBuffers > 0) g_d3dStats.liveBuffers--;
                        if (g_d3dStats.liveBufferBytes >= rec.bytes) g_d3dStats.liveBufferBytes -= rec.bytes;
                        else g_d3dStats.liveBufferBytes = 0;
                        break;
                    case D3DResKind::ImageSurface:
                        if (g_d3dStats.liveSurfaces > 0) g_d3dStats.liveSurfaces--;
                        if (g_d3dStats.liveSurfaceBytes >= rec.bytes) g_d3dStats.liveSurfaceBytes -= rec.bytes;
                        else g_d3dStats.liveSurfaceBytes = 0;
                        break;
                }
                rec.ptr = 1; // tombstone
                break;
            }
        }
        LeaveCriticalSection(&g_d3dCs);
    }

    return refCount;
}

static void EnsureResourceReleaseHooked(void* comObj) {
    if (!comObj || !g_d3dInit) return;
    void** vt = *reinterpret_cast<void***>(comObj);
    if (!vt) return;

    EnterCriticalSection(&g_d3dCs);
    for (size_t i = 0; i < g_relEntryCount; ++i) {
        if (g_relEntries[i].vtable == vt) {
            LeaveCriticalSection(&g_d3dCs);
            return;
        }
    }
    if (g_relEntryCount < 16) {
        void* orig = nullptr;
        if (PatchVTableSlot(comObj, D3D8VTable::IUnknown_Release, reinterpret_cast<void*>(&HookedResourceRelease), &orig)) {
            g_relEntries[g_relEntryCount].vtable = vt;
            g_relEntries[g_relEntryCount].origRelease = reinterpret_cast<PFN_IUnknown_Release>(orig);
            g_relEntryCount++;
        }
    }
    LeaveCriticalSection(&g_d3dCs);
}

static void TrackD3DResource(void* comObj, D3DResKind kind, uint64_t bytes,
                             UINT w, UINT h, DWORD fmt, DWORD pool, void* immediateRet) {
    if (!comObj || !g_resTable || !g_config.enableD3DProfiler) return;
    EnsureResourceReleaseHooked(comObj);

    uint32_t frames[4] = {0, 0, 0, 0};
    frames[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(immediateRet));
    void* bt[6] = {0};
    USHORT n = CaptureStackBackTrace(2, 6, bt, nullptr);
    for (USHORT i = 0; i < n && i < 3; ++i) {
        frames[i + 1] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(bt[i]));
    }

    uintptr_t p = reinterpret_cast<uintptr_t>(comObj);
    EnterCriticalSection(&g_d3dCs);
    uint32_t idx = HashD3DPtr(p) & RES_TABLE_MASK;
    uint32_t firstTomb = UINT32_MAX;
    for (uint32_t probe = 0; probe < 256; ++probe) {
        uint32_t slotIdx = (idx + probe) & RES_TABLE_MASK;
        D3DResRecord& rec = g_resTable[slotIdx];
        if (rec.ptr == 0 || rec.ptr == p) {
            uint32_t target = (rec.ptr == 0 && firstTomb != UINT32_MAX) ? firstTomb : slotIdx;
            D3DResRecord& dst = g_resTable[target];
            bool isNew = (dst.ptr != p);
            dst.ptr = p;
            dst.bytes = bytes;
            dst.width = w;
            dst.height = h;
            dst.format = fmt;
            dst.pool = pool;
            memcpy(dst.callerFrames, frames, sizeof(frames));
            dst.createdTick = GetTickCount();
            dst.kind = kind;
            if (isNew) {
                switch (kind) {
                    case D3DResKind::Texture:
                        g_d3dStats.liveTextures++;
                        g_d3dStats.liveTextureBytes += bytes;
                        g_d3dStats.totalTexturesCreated++;
                        break;
                    case D3DResKind::VertexBuffer:
                    case D3DResKind::IndexBuffer:
                        g_d3dStats.liveBuffers++;
                        g_d3dStats.liveBufferBytes += bytes;
                        break;
                    case D3DResKind::ImageSurface:
                        g_d3dStats.liveSurfaces++;
                        g_d3dStats.liveSurfaceBytes += bytes;
                        break;
                }
            }
            break;
        }
        if (rec.ptr == 1 && firstTomb == UINT32_MAX) {
            firstTomb = slotIdx;
        }
    }
    LeaveCriticalSection(&g_d3dCs);
}

static void TryEvictManaged(void* pDevice, const char* reason) {
    if (!pDevice || !g_origDiscardBytes) return;
    HRESULT hr = g_origDiscardBytes(pDevice, 0); // 0 = discard ALL managed resources
    EnterCriticalSection(&g_d3dCs);
    g_d3dStats.totalEvictions++;
    LeaveCriticalSection(&g_d3dCs);
    g_lastEvictTick = GetTickCount();
    LogInfo("[D3D8] ResourceManagerDiscardBytes(0) triggered (%s) -> hr=0x%08X", reason, static_cast<unsigned>(hr));
}

// ---------- Hooked IDirect3DDevice8 methods ----------

static UINT STDMETHODCALLTYPE HookedGetAvailableTextureMem(void* self) {
    UINT raw = g_origGetAvailTexMem ? g_origGetAvailTexMem(self) : (512u * 1024u * 1024u);
    if (!g_config.fixAvailableTextureMem) return raw;
    // Clamp modern multi-GB GPUs to a clean 32-bit positive value so legacy D3D8 code never overflows signed int math
    UINT maxSafe = g_config.clampedTextureMemMB * 1024u * 1024u;
    if (raw > maxSafe || raw < (64u * 1024u * 1024u)) {
        return maxSafe;
    }
    return raw;
}

static HRESULT STDMETHODCALLTYPE HookedCreateTexture(
    void* self, UINT Width, UINT Height, UINT Levels, DWORD Usage, DWORD Format, DWORD Pool, void** ppTexture) {
    void* caller = _ReturnAddress();
    HRESULT hr = g_origCreateTexture(self, Width, Height, Levels, Usage, Format, Pool, ppTexture);

    if ((hr == D3D8ERR_OUTOFVIDEOMEMORY || hr == E_OUTOFMEMORY) && g_config.autoEvictOnOOM) {
        LogWarn("[D3D8] CreateTexture(%ux%u, fmt=%lu, pool=%s) OOM (0x%08X) - attempting evict + retry...",
                Width, Height, Format, D3D8PoolToString(Pool), static_cast<unsigned>(hr));
        TryEvictManaged(self, "CreateTexture OOM");
        hr = g_origCreateTexture(self, Width, Height, Levels, Usage, Format, Pool, ppTexture);
        if (SUCCEEDED(hr)) {
            MemoryGuardNotifyTextureOOM(true);
            LogInfo("[D3D8] CreateTexture RECOVERED after ResourceManagerDiscardBytes(0)!");
        } else {
            MemoryGuardNotifyTextureOOM(false);
            LogError("[D3D8] CreateTexture FAILED EVEN AFTER EVICT! (%ux%u, pool=%s, hr=0x%08X) - RED POLYGON RISK!",
                     Width, Height, D3D8PoolToString(Pool), static_cast<unsigned>(hr));
            D3D8HooksDumpFullReport("CreateTexture OOM Failure");
        }
    } else if (hr == D3D8ERR_OUTOFVIDEOMEMORY || hr == E_OUTOFMEMORY) {
        MemoryGuardNotifyTextureOOM(false);
        LogError("[D3D8] CreateTexture OOM (%ux%u, hr=0x%08X)", Width, Height, static_cast<unsigned>(hr));
    }

    if (SUCCEEDED(hr) && ppTexture && *ppTexture) {
        uint64_t bytes = EstimateTextureBytes(Width, Height, Levels, Format);
        TrackD3DResource(*ppTexture, D3DResKind::Texture, bytes, Width, Height, Format, Pool, caller);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedCreateVertexBuffer(
    void* self, UINT Length, DWORD Usage, DWORD FVF, DWORD Pool, void** ppVertexBuffer) {
    void* caller = _ReturnAddress();
    HRESULT hr = g_origCreateVB(self, Length, Usage, FVF, Pool, ppVertexBuffer);
    if ((hr == D3D8ERR_OUTOFVIDEOMEMORY || hr == E_OUTOFMEMORY) && g_config.autoEvictOnOOM) {
        TryEvictManaged(self, "CreateVertexBuffer OOM");
        hr = g_origCreateVB(self, Length, Usage, FVF, Pool, ppVertexBuffer);
        MemoryGuardNotifyTextureOOM(SUCCEEDED(hr));
    }
    if (SUCCEEDED(hr) && ppVertexBuffer && *ppVertexBuffer) {
        TrackD3DResource(*ppVertexBuffer, D3DResKind::VertexBuffer, Length, Length, 1, FVF, Pool, caller);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedCreateIndexBuffer(
    void* self, UINT Length, DWORD Usage, DWORD Format, DWORD Pool, void** ppIndexBuffer) {
    void* caller = _ReturnAddress();
    HRESULT hr = g_origCreateIB(self, Length, Usage, Format, Pool, ppIndexBuffer);
    if (SUCCEEDED(hr) && ppIndexBuffer && *ppIndexBuffer) {
        TrackD3DResource(*ppIndexBuffer, D3DResKind::IndexBuffer, Length, Length, 1, Format, Pool, caller);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedCreateImageSurface(
    void* self, UINT Width, UINT Height, DWORD Format, void** ppSurface) {
    void* caller = _ReturnAddress();
    HRESULT hr = g_origCreateImageSurface(self, Width, Height, Format, ppSurface);
    if (SUCCEEDED(hr) && ppSurface && *ppSurface) {
        uint64_t bytes = EstimateTextureBytes(Width, Height, 1, Format);
        TrackD3DResource(*ppSurface, D3DResKind::ImageSurface, bytes, Width, Height, Format, D3D8POOL_SYSTEMMEM, caller);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedReset(void* self, D3D8PRESENT_PARAMETERS* pPP) {
    GraphicsEnhancementsOnBeforeReset();
    D3D8PRESENT_PARAMETERS origPP = {};
    DisplayOverrideResult ovr = {false, false, false};
    if (pPP) {
        origPP = *pPP;
        HWND targetWnd = pPP->hDeviceWindow ? pPP->hDeviceWindow : g_deviceHwnd;
        ovr = PrepareDisplayPresentParams(g_d3d8Obj, g_adapterIdx, targetWnd, pPP);
    }

    g_useDwmFlushVSync = false;
    HRESULT hr = g_origReset(self, pPP);

    if (FAILED(hr) && pPP && ovr.triedCopyVSync) {
        LogWarn("[Display] Device::Reset with COPY_VSYNC failed (hr=0x%08X) - retrying with DISCARD + DwmFlush VSync.",
                static_cast<unsigned>(hr));
        pPP->SwapEffect = D3D8SWAPEFFECT_DISCARD;
        hr = g_origReset(self, pPP);
        if (SUCCEEDED(hr)) {
            g_useDwmFlushVSync = true;
        }
    } else if (FAILED(hr) && pPP && ovr.triedFullscreenIntervalOne) {
        LogWarn("[Display] Device::Reset with INTERVAL_ONE failed (hr=0x%08X) - retrying with original interval.",
                static_cast<unsigned>(hr));
        pPP->FullScreen_PresentationInterval = origPP.FullScreen_PresentationInterval;
        hr = g_origReset(self, pPP);
    }

    if (FAILED(hr) && pPP && ovr.appliedBorderless) {
        LogWarn("[Display] Device::Reset borderless failed (hr=0x%08X) - falling back to original game parameters.",
                static_cast<unsigned>(hr));
        g_borderlessActive = false;
        g_useDwmFlushVSync = false;
        *pPP = origPP;
        hr = g_origReset(self, pPP);
    }

    if (SUCCEEDED(hr) && pPP) {
        if (pPP->BackBufferWidth > 0)  g_bbWidth = pPP->BackBufferWidth;
        if (pPP->BackBufferHeight > 0) g_bbHeight = pPP->BackBufferHeight;
        if (pPP->hDeviceWindow) g_deviceHwnd = pPP->hDeviceWindow;
        const char* vsyncStr = !g_config.enableVSync ? "OFF"
                             : g_useDwmFlushVSync    ? "DWM_FLUSH"
                             : (pPP->Windowed ? "COPY_VSYNC" : "INTERVAL_ONE");
        LogInfo("[D3D8] Device::Reset OK (%ux%u, Windowed=%d, Borderless=%d, SwapEffect=%lu, Interval=0x%08X, VSync=%s)",
                g_bbWidth, g_bbHeight, pPP->Windowed, ovr.appliedBorderless ? 1 : 0,
                pPP->SwapEffect, pPP->FullScreen_PresentationInterval, vsyncStr);
        GraphicsEnhancementsOnAfterReset(self, g_bbWidth, g_bbHeight);
    } else if (FAILED(hr)) {
        LogError("[D3D8] Device::Reset FAILED hr=0x%08X", static_cast<unsigned>(hr));
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookedBeginScene(void* self) {
    CameraZoomOnBeginScene();
    return g_origBeginScene(self);
}

static HRESULT STDMETHODCALLTYPE HookedEndScene(void* self) {
    // Only render HUD if the active render target is the main backbuffer (skip internal RTT passes!)
    if (g_origGetBackBuffer && g_origGetRenderTarget && g_origClear) {
        void* pBB = nullptr;
        void* pRT = nullptr;
        bool isBackBuffer = true;
        if (SUCCEEDED(g_origGetBackBuffer(self, 0, 0, &pBB)) && SUCCEEDED(g_origGetRenderTarget(self, &pRT))) {
            isBackBuffer = (pBB == pRT);
        }
        if (pBB) {
            auto fnRel = reinterpret_cast<PFN_IUnknown_Release>((*reinterpret_cast<void***>(pBB))[2]);
            fnRel(pBB);
        }
        if (pRT) {
            auto fnRel = reinterpret_cast<PFN_IUnknown_Release>((*reinterpret_cast<void***>(pRT))[2]);
            fnRel(pRT);
        }
        if (isBackBuffer) {
            MemoryHealthSnapshot mem = MemoryGuardGetLastHealth();
            D3D8StatsSnapshot d3d = D3D8HooksGetStats();
            HudRenderOnBackBuffer(self, g_origClear, g_bbWidth, g_bbHeight, mem, d3d);
        }
    }
    return g_origEndScene(self);
}

static HRESULT STDMETHODCALLTYPE HookedPresent(
    void* self, const RECT* pSourceRect, const RECT* pDestRect, HWND hDestWindowOverride, const RGNDATA* pDirtyRegion) {
    DWORD now = GetTickCount();

    // Poll hotkeys (edge-triggered)
    bool f9Down = (GetAsyncKeyState(static_cast<int>(g_config.hudToggleKey)) & 0x8000) != 0;
    if (f9Down && !g_f9WasDown) {
        HudToggleVisible();
    }
    g_f9WasDown = f9Down;

    bool f10Down = (GetAsyncKeyState(static_cast<int>(g_config.manualDumpAndEvictKey)) & 0x8000) != 0;
    if (f10Down && !g_f10WasDown) {
        TryEvictManaged(self, "Manual F11");
        D3D8HooksDumpFullReport("Manual F11 Hotkey");
        MemoryGuardTriggerAlertBanner("F11: LEAK REPORT SAVED + D3D8 EVICT EXECUTED", 5000, false);
    }
    g_f10WasDown = f10Down;
    EnsureBorderlessWindowAligned();
    UIScalingOnPresent(self);
    PotionHotkeysOnPresent(g_deviceHwnd);
    GraphicsEnhancementsOnPresent(g_deviceHwnd);

    // Refresh virtual memory health once per second
    if ((now - g_lastHealthTick) >= 1000) {
        g_lastHealthTick = now;
        MemoryHealthSnapshot snap;
        MemoryGuardRefreshHealth(&snap);

        uint64_t freeMB = snap.freeVirtualBytes / (1024 * 1024);
        if (freeMB <= g_config.autoEvictFreeVirtualMB &&
            (now - g_lastEvictTick) >= g_config.autoEvictCooldownMs) {
            TryEvictManaged(self, "Low Free Virtual Memory Threshold");
        }
    }

    // Periodic telemetry log
    if (g_config.telemetryIntervalSec > 0 &&
        (now - g_lastTelemetryTick) >= (g_config.telemetryIntervalSec * 1000)) {
        g_lastTelemetryTick = now;
        MemoryHealthSnapshot snap = MemoryGuardGetLastHealth();
        D3D8StatsSnapshot d3d = D3D8HooksGetStats();
        EngineCacheStats ec = EnginePatchesReadCacheStats();
        if (ec.valid) {
            LogInfo("[TELEMETRY] VirtUsed=%llu/%lluMB Free=%lluMB MaxBlk=%lluMB | HeapLive=%lluMB | D3D Tex=%u(%lluMB) Buf=%u | CharCache=%u/%uMB (C2=%uMB C3=%uMB) | OOM=%u Rec=%u Evict=%u Bkp=%u",
                    snap.usedVirtualBytes / (1024 * 1024),
                    snap.totalVirtualBytes / (1024 * 1024),
                    snap.freeVirtualBytes / (1024 * 1024),
                    snap.largestFreeBlockBytes / (1024 * 1024),
                    snap.trackedHeapLiveBytes / (1024 * 1024),
                    d3d.liveTextures, d3d.liveTextureBytes / (1024 * 1024),
                    d3d.liveBuffers,
                    ec.charGfxCurrentBytes / (1024 * 1024), ec.charGfxLimitBytes / (1024 * 1024),
                    ec.cache2LimitBytes / (1024 * 1024), ec.cache3LimitBytes / (1024 * 1024),
                    snap.textureAllocFailures, snap.oomRecoveredCount, d3d.totalEvictions, snap.saveBackupsCreated);
        } else {
            LogInfo("[TELEMETRY] VirtUsed=%llu/%lluMB Free=%lluMB MaxBlk=%lluMB | HeapLive=%lluMB | D3D Tex=%u(%lluMB) Buf=%u(%lluKB) Surf=%u(%lluKB) | OOM=%u Rec=%u Evict=%u Bkp=%u",
                    snap.usedVirtualBytes / (1024 * 1024),
                    snap.totalVirtualBytes / (1024 * 1024),
                    snap.freeVirtualBytes / (1024 * 1024),
                    snap.largestFreeBlockBytes / (1024 * 1024),
                    snap.trackedHeapLiveBytes / (1024 * 1024),
                    d3d.liveTextures, d3d.liveTextureBytes / (1024 * 1024),
                    d3d.liveBuffers, d3d.liveBufferBytes / 1024,
                    d3d.liveSurfaces, d3d.liveSurfaceBytes / 1024,
                    snap.textureAllocFailures, snap.oomRecoveredCount, d3d.totalEvictions, snap.saveBackupsCreated);
        }
        D3D8HooksDumpFullReport("Periodic Telemetry Snapshot", false);
    }

    HRESULT hr = g_origPresent(self, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
    if (SUCCEEDED(hr) && g_useDwmFlushVSync && g_config.enableVSync) {
        CallDwmFlush();
    }
    return hr;
}

static ULONG STDMETHODCALLTYPE HookedDeviceRelease(void* self) {
    if (self == g_activeDevice) {
        // Check if this Release is about to destroy our active device (refCount == 1 before Release):
        // Note: GraphicsEnhancements holds D3DPOOL_DEFAULT render targets which themselves addRef the device,
        // so we release graphics resources only during Shutdown / BeforeReset, or on refcount drop below internal count.
    }
    ULONG refCount = g_origDeviceRelease(self);
    if (refCount == 0 && self == g_activeDevice) {
        GraphicsEnhancementsOnDeviceRelease(self);
        D3D8HooksDumpFullReport("Device Release / Exit", true);
        g_activeDevice = nullptr;
    }
    return refCount;
}

static void AttachDeviceHooks(void* pDevice) {
    if (!pDevice) return;
    g_activeDevice = pDevice;

    void** vt = *reinterpret_cast<void***>(pDevice);
    if (!vt) return;

    // Save read-only helpers we call directly
    if (!g_origDiscardBytes)    g_origDiscardBytes    = reinterpret_cast<PFN_Device_ResourceManagerDiscardBytes>(vt[D3D8VTable::Device_ResourceManagerDiscardBytes]);
    if (!g_origGetBackBuffer)   g_origGetBackBuffer   = reinterpret_cast<PFN_Device_GetBackBuffer>(vt[D3D8VTable::Device_GetBackBuffer]);
    if (!g_origGetRenderTarget) g_origGetRenderTarget = reinterpret_cast<PFN_Device_GetRenderTarget>(vt[D3D8VTable::Device_GetRenderTarget]);
    if (!g_origClear)           g_origClear           = reinterpret_cast<PFN_Device_Clear>(vt[D3D8VTable::Device_Clear]);

    PatchVTableSlot(pDevice, D3D8VTable::Device_Release,               reinterpret_cast<void*>(&HookedDeviceRelease),      reinterpret_cast<void**>(&g_origDeviceRelease));
    PatchVTableSlot(pDevice, D3D8VTable::Device_GetAvailableTextureMem,reinterpret_cast<void*>(&HookedGetAvailableTextureMem), reinterpret_cast<void**>(&g_origGetAvailTexMem));
    PatchVTableSlot(pDevice, D3D8VTable::Device_Reset,                 reinterpret_cast<void*>(&HookedReset),              reinterpret_cast<void**>(&g_origReset));
    PatchVTableSlot(pDevice, D3D8VTable::Device_Present,               reinterpret_cast<void*>(&HookedPresent),            reinterpret_cast<void**>(&g_origPresent));
    PatchVTableSlot(pDevice, D3D8VTable::Device_CreateTexture,         reinterpret_cast<void*>(&HookedCreateTexture),      reinterpret_cast<void**>(&g_origCreateTexture));
    PatchVTableSlot(pDevice, D3D8VTable::Device_CreateVertexBuffer,    reinterpret_cast<void*>(&HookedCreateVertexBuffer), reinterpret_cast<void**>(&g_origCreateVB));
    PatchVTableSlot(pDevice, D3D8VTable::Device_CreateIndexBuffer,     reinterpret_cast<void*>(&HookedCreateIndexBuffer),  reinterpret_cast<void**>(&g_origCreateIB));
    PatchVTableSlot(pDevice, D3D8VTable::Device_CreateImageSurface,    reinterpret_cast<void*>(&HookedCreateImageSurface), reinterpret_cast<void**>(&g_origCreateImageSurface));
    PatchVTableSlot(pDevice, D3D8VTable::Device_BeginScene,            reinterpret_cast<void*>(&HookedBeginScene),         reinterpret_cast<void**>(&g_origBeginScene));
    PatchVTableSlot(pDevice, D3D8VTable::Device_EndScene,              reinterpret_cast<void*>(&HookedEndScene),           reinterpret_cast<void**>(&g_origEndScene));

    LogInfo("[D3D8] Device vtable hooks attached successfully (BackBuffer=%ux%u).", g_bbWidth, g_bbHeight);
}

static HRESULT STDMETHODCALLTYPE HookedCreateDevice(
    void* self,
    UINT Adapter,
    DWORD DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3D8PRESENT_PARAMETERS* pPresentationParameters,
    void** ppReturnedDeviceInterface) {
    g_d3d8Obj = self;
    g_adapterIdx = Adapter;

    HWND targetWnd = hFocusWindow ? hFocusWindow : (pPresentationParameters ? pPresentationParameters->hDeviceWindow : nullptr);
    g_deviceHwnd = targetWnd;

    D3D8PRESENT_PARAMETERS origPP = {};
    DisplayOverrideResult ovr = {false, false, false};
    if (pPresentationParameters) {
        origPP = *pPresentationParameters;
        LogInfo("[D3D8] CreateDevice requested (Adapter=%u, Type=%lu, Flags=0x%08X, %ux%u, Windowed=%d, BackBufFmt=%lu, SwapEffect=%lu, Interval=0x%08X)",
                Adapter, DeviceType, BehaviorFlags,
                pPresentationParameters->BackBufferWidth, pPresentationParameters->BackBufferHeight,
                pPresentationParameters->Windowed, pPresentationParameters->BackBufferFormat,
                pPresentationParameters->SwapEffect, pPresentationParameters->FullScreen_PresentationInterval);

        ovr = PrepareDisplayPresentParams(self, Adapter, targetWnd, pPresentationParameters);
        if (pPresentationParameters->BackBufferWidth > 0)  g_bbWidth = pPresentationParameters->BackBufferWidth;
        if (pPresentationParameters->BackBufferHeight > 0) g_bbHeight = pPresentationParameters->BackBufferHeight;
    }

    g_useDwmFlushVSync = false;
    HRESULT hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                    pPresentationParameters, ppReturnedDeviceInterface);

    if (FAILED(hr) && pPresentationParameters && ovr.triedCopyVSync) {
        LogWarn("[Display] CreateDevice with COPY_VSYNC failed (hr=0x%08X) - retrying with DISCARD + DwmFlush VSync.",
                static_cast<unsigned>(hr));
        pPresentationParameters->SwapEffect = D3D8SWAPEFFECT_DISCARD;
        hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                pPresentationParameters, ppReturnedDeviceInterface);
        if (SUCCEEDED(hr)) {
            g_useDwmFlushVSync = true;
        }
    } else if (FAILED(hr) && pPresentationParameters && ovr.triedFullscreenIntervalOne) {
        LogWarn("[Display] CreateDevice with INTERVAL_ONE failed (hr=0x%08X) - retrying with original interval.",
                static_cast<unsigned>(hr));
        pPresentationParameters->FullScreen_PresentationInterval = origPP.FullScreen_PresentationInterval;
        hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                pPresentationParameters, ppReturnedDeviceInterface);
    }

    if (FAILED(hr) && pPresentationParameters && ovr.appliedBorderless) {
        LogWarn("[Display] CreateDevice borderless failed (hr=0x%08X) - falling back to original game parameters.",
                static_cast<unsigned>(hr));
        g_borderlessActive = false;
        g_useDwmFlushVSync = false;
        *pPresentationParameters = origPP;
        hr = g_origCreateDevice(self, Adapter, DeviceType, hFocusWindow, BehaviorFlags,
                                pPresentationParameters, ppReturnedDeviceInterface);
    }

    if (SUCCEEDED(hr) && ppReturnedDeviceInterface && *ppReturnedDeviceInterface) {
        if (pPresentationParameters) {
            if (pPresentationParameters->BackBufferWidth > 0)  g_bbWidth = pPresentationParameters->BackBufferWidth;
            if (pPresentationParameters->BackBufferHeight > 0) g_bbHeight = pPresentationParameters->BackBufferHeight;
            const char* vsyncStr = !g_config.enableVSync ? "OFF"
                                 : g_useDwmFlushVSync    ? "DWM_FLUSH"
                                 : (pPresentationParameters->Windowed ? "COPY_VSYNC" : "INTERVAL_ONE");
            LogInfo("[Display] Active mode: %ux%u | Windowed=%d | Borderless=%d (NativeRes=%d) | SwapEffect=%lu | Interval=0x%08X | VSync=%s",
                    g_bbWidth, g_bbHeight,
                    pPresentationParameters->Windowed,
                    ovr.appliedBorderless ? 1 : 0,
                    g_config.borderlessUseNativeResolution ? 1 : 0,
                    pPresentationParameters->SwapEffect,
                    pPresentationParameters->FullScreen_PresentationInterval,
                    vsyncStr);
        }
        AttachDeviceHooks(*ppReturnedDeviceInterface);
        GraphicsEnhancementsOnDeviceCreated(*ppReturnedDeviceInterface, g_bbWidth, g_bbHeight);
        CameraZoomAttachWindow(targetWnd);
    } else {
        LogError("[D3D8] CreateDevice FAILED hr=0x%08X", static_cast<unsigned>(hr));
    }
    return hr;
}

void D3D8HooksInit() {
    if (g_d3dInit) return;
    InitializeCriticalSection(&g_d3dCs);
    g_d3dInit = true;
    TryEnableDpiAwareness();
    g_lastHealthTick = GetTickCount();
    g_lastTelemetryTick = g_lastHealthTick;
    g_resTable = static_cast<D3DResRecord*>(
        VirtualAlloc(nullptr, RES_TABLE_CAP * sizeof(D3DResRecord), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    HudInit();
    CameraZoomInit();
}

void D3D8HooksShutdown() {
    if (!g_d3dInit) return;
    CameraZoomShutdown();
    D3D8HooksDumpFullReport("DLL Process Detach", true);
    if (g_resTable) {
        VirtualFree(g_resTable, 0, MEM_RELEASE);
        g_resTable = nullptr;
    }
    DeleteCriticalSection(&g_d3dCs);
    g_d3dInit = false;
}

void D3D8HooksAttachToInterface(void* pD3D8) {
    if (!pD3D8 || !g_d3dInit) return;
    bool ok = PatchVTableSlot(pD3D8, D3D8VTable::IDirect3D8_CreateDevice,
                              reinterpret_cast<void*>(&HookedCreateDevice),
                              reinterpret_cast<void**>(&g_origCreateDevice));
    LogInfo("[D3D8] Attached CreateDevice vtable hook on IDirect3D8=%p (ok=%d)", pD3D8, ok);
}

D3D8StatsSnapshot D3D8HooksGetStats() {
    D3D8StatsSnapshot snap = {};
    if (!g_d3dInit) return snap;
    EnterCriticalSection(&g_d3dCs);
    snap = g_d3dStats;
    LeaveCriticalSection(&g_d3dCs);
    return snap;
}

void D3D8HooksDumpFullReport(const char* reason, bool isExitReport) {
    HANDLE hFile = OpenLeakReportFile(isExitReport);
    if (hFile == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    WriteRawText(hFile, "Timestamp: %04u-%02u-%02u %02u:%02u:%02u | Trigger: %s\r\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, reason ? reason : "unknown");
    WriteRawText(hFile, "Engine Fixes: ZCombine2RefCountPatch=%s | UncachedCharGfxPatch=%s | CacheBudgetRAM=%uMB (%s)\r\n",
                 EnginePatchesIsZCombine2Patched() ? "APPLIED" : "OFF/NOT_MATCHED",
                 EnginePatchesIsUncachedCharGfxPatched() ? "APPLIED" : "OFF/NOT_MATCHED",
                 g_config.cacheBudgetRAM_MB,
                 g_config.fixCacheBudgetFromRAM ? "ON" : "OFF");
    EngineCacheStats ec = EnginePatchesReadCacheStats();
    if (ec.valid) {
        WriteRawText(hFile, "Engine Internal Caches: CharGfxType=%u/%u MB | Cache2Limit=%u MB | Cache3Limit=%u MB\r\n",
                     ec.charGfxCurrentBytes / (1024 * 1024), ec.charGfxLimitBytes / (1024 * 1024),
                     ec.cache2LimitBytes / (1024 * 1024), ec.cache3LimitBytes / (1024 * 1024));
    }

    // 1. Heap / VirtualAlloc summary
    MemoryGuardDumpLeakReport(hFile);

    // 2. D3D8 Live Resources aggregated by callsite
    if (g_d3dInit && g_resTable) {
        D3D8StatsSnapshot stSnap = D3D8HooksGetStats();
        WriteRawText(hFile, "--- D3D8 LIVE RESOURCES SUMMARY ---\r\n");
        WriteRawText(hFile, "Live Textures:      %u (%llu KB, %llu MB) | TotalCreated=%u | Evictions=%u\r\n",
                     stSnap.liveTextures, stSnap.liveTextureBytes / 1024, stSnap.liveTextureBytes / (1024 * 1024),
                     stSnap.totalTexturesCreated, stSnap.totalEvictions);
        WriteRawText(hFile, "Live VB/IB Buffers: %u (%llu KB)\r\n",
                     stSnap.liveBuffers, stSnap.liveBufferBytes / 1024);
        WriteRawText(hFile, "Live ImageSurfaces: %u (%llu KB)\r\n\r\n",
                     stSnap.liveSurfaces, stSnap.liveSurfaceBytes / 1024);

        static constexpr uint32_t MAX_AGG = 2048;
        D3DCallsiteAgg* aggs = static_cast<D3DCallsiteAgg*>(
            VirtualAlloc(nullptr, MAX_AGG * sizeof(D3DCallsiteAgg), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (aggs) {
            uint32_t aggCount = 0;
            EnterCriticalSection(&g_d3dCs);
            for (uint32_t i = 0; i < RES_TABLE_CAP; ++i) {
                const D3DResRecord& r = g_resTable[i];
                if (r.ptr <= 1) continue;
                uint32_t found = UINT32_MAX;
                for (uint32_t j = 0; j < aggCount; ++j) {
                    if (aggs[j].callerIp == r.callerFrames[0] &&
                        aggs[j].frame1 == r.callerFrames[1] &&
                        aggs[j].kind == r.kind &&
                        aggs[j].pool == r.pool) {
                        found = j;
                        break;
                    }
                }
                if (found != UINT32_MAX) {
                    aggs[found].liveCount++;
                    aggs[found].liveBytes += r.bytes;
                } else if (aggCount < MAX_AGG) {
                    aggs[aggCount].callerIp = r.callerFrames[0];
                    aggs[aggCount].frame1 = r.callerFrames[1];
                    aggs[aggCount].kind = r.kind;
                    aggs[aggCount].pool = r.pool;
                    aggs[aggCount].liveCount = 1;
                    aggs[aggCount].liveBytes = r.bytes;
                    aggs[aggCount].sampleW = r.width;
                    aggs[aggCount].sampleH = r.height;
                    aggCount++;
                }
            }
            LeaveCriticalSection(&g_d3dCs);

            std::sort(aggs, aggs + aggCount, [](const D3DCallsiteAgg& a, const D3DCallsiteAgg& b) {
                return a.liveBytes > b.liveBytes;
            });

            WriteRawText(hFile, "--- TOP 30 D3D8 RESOURCE CALLSITES BY LIVE BYTES ---\r\n");
            WriteRawText(hFile, "%-36s | %-4s | %-9s | %7s | %10s | %s\r\n",
                         "CallerFrame0", "Kind", "Pool", "LiveCnt", "Live(KB)", "SampleDim / Frame1");
            WriteRawText(hFile, "-------------------------------------+------+-----------+---------+------------+-----------------------------\r\n");
            uint32_t lim = (aggCount < 30) ? aggCount : 30;
            for (uint32_t i = 0; i < lim; ++i) {
                char a0[64], a1[64];
                FormatExeAddress(aggs[i].callerIp, a0, sizeof(a0));
                FormatExeAddress(aggs[i].frame1, a1, sizeof(a1));
                const char* kstr = "TEX";
                if (aggs[i].kind == D3DResKind::VertexBuffer) kstr = "VB";
                else if (aggs[i].kind == D3DResKind::IndexBuffer) kstr = "IB";
                else if (aggs[i].kind == D3DResKind::ImageSurface) kstr = "SURF";
                WriteRawText(hFile, "%-36s | %-4s | %-9s | %7u | %10llu | %ux%u | %s\r\n",
                             a0, kstr, D3D8PoolToString(aggs[i].pool),
                             aggs[i].liveCount, aggs[i].liveBytes / 1024,
                             aggs[i].sampleW, aggs[i].sampleH, a1);
            }
            VirtualFree(aggs, 0, MEM_RELEASE);
        }
    }

    FlushFileBuffers(hFile);
    CloseHandle(hFile);
}
