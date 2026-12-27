#include "camera_zoom.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cmath>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 static addresses (ImageBase 0x00400000, NO ASLR)
// Confirmed via Ghidra 12.2:
//   - FUN_004cd0d0 (frame render), FUN_004e0bc0 (current level index)
//   - FUN_005a3710 (MapView::Render), FUN_005a3290 (MapView::SetViewSize)
//   - FUN_0040f2e0 / FUN_0040f3a0 (SetProjectionMatrixToMatchViewport)
//   - FUN_0045eb20 (MapView::ScreenToWorld - natively scales mouse picking by camRect/screenSize!)
//   - FUN_0045cb60 @ 0x0045D0DD (floating ground item-label hit-test -> CALL 0x004FE450)
//   - FUN_0050a5e0 @ 0x0050AA71 (DirectInput8 buffered mouse wheel -> CALL 0x0050B370)
static constexpr uintptr_t ADDR_ROOT_PTR            = 0x006FFA50; // DAT_006ffa50 -> *pRoot = GameEngine*
static constexpr uintptr_t ADDR_SCREEN_W            = 0x0085D400; // DAT_0085d400 (int)
static constexpr uintptr_t ADDR_SCREEN_H            = 0x0085D368; // DAT_0085d368 (int)
static constexpr uintptr_t ADDR_BG_CACHE_FLAG       = 0x0085E108; // DAT_0085e108 (UseBackgroundBuffer)
static constexpr uintptr_t ADDR_BG_CACHE_RECT       = 0x0085E118; // DAT_0085e118 (int[4] cached rect)

// Ground item-label hit-test hook in FUN_0045cb60 (fixes clicking ground item labels at any zoom!)
static constexpr uintptr_t ADDR_LABEL_PICK_SIG      = 0x0045D0CE;
static constexpr uintptr_t ADDR_LABEL_PICK_CALL     = 0x0045D0DD; // E8 6E 13 0A 00 -> CALL 0x004FE450
static constexpr uintptr_t ADDR_ORIG_SCREEN2UI      = 0x004FE450;

static const uint8_t kSigLabelPick[20] = {
    0x8D, 0x4D, 0xC8, 0x51,             // lea ecx, [ebp-38h]; push ecx
    0x8D, 0x55, 0xBC, 0x52,             // lea edx, [ebp-44h]; push edx
    0xA1, 0x50, 0xFA, 0x6F, 0x00,       // mov eax, [006FFA50h]
    0x8B, 0x08,                         // mov ecx, [eax]
    0xE8, 0x6E, 0x13, 0x0A, 0x00        // call 004FE450h
};

// DirectInput8 mouse wheel dispatch hook in FUN_0050a5e0 (fixes Ctrl+Wheel in exclusive fullscreen!)
static constexpr uintptr_t ADDR_DI_WHEEL_SIG        = 0x0050AA60;
static constexpr uintptr_t ADDR_DI_WHEEL_CALL       = 0x0050AA71; // E8 FA 08 00 00 -> CALL 0x0050B370
static constexpr uintptr_t ADDR_ORIG_INPUT_DISPATCH = 0x0050B370;

static const uint8_t kSigDIWheelCall[22] = {
    0x83, 0x7D, 0xFC, 0x00,             // cmp dword ptr [ebp-4], 0
    0x74, 0x10,                         // jz 0050aa76h
    0x8A, 0x4D, 0xE3,                   // mov cl, byte ptr [ebp-1dh]
    0x51,                               // push ecx
    0x8B, 0x55, 0xFC,                   // mov edx, dword ptr [ebp-4]
    0x52,                               // push edx
    0x8B, 0x4D, 0xA8,                   // mov ecx, dword ptr [ebp-58h]
    0xE8, 0xFA, 0x08, 0x00, 0x00        // call 0050b370h
};

using PFN_ScreenToUI    = void     (__fastcall*)(void* pGame, void* unusedEdx, int* pX, int* pY);
using PFN_InputDispatch = uint32_t (__fastcall*)(void* inputMgr, void* unusedEdx, int actionCode, uint32_t flagsByte);

static constexpr DWORD ZOOM_TOAST_DURATION_MS = 2200;
static constexpr DWORD ZOOM_SAVE_DEBOUNCE_MS  = 350;

static bool    g_zoomInit = false;
static HWND    g_gameHwnd = nullptr;
static WNDPROC g_origWndProc = nullptr;

static bool    g_labelPickHookActive = false;
static uint8_t g_savedLabelPickRel[4] = {0};

static bool    g_diWheelHookActive = false;
static uint8_t g_savedDIWheelRel[4] = {0};

static CRITICAL_SECTION g_zoomCs;
static float   g_targetZoom = 1.0f;
static float   g_effectiveZoom = 1.0f;
static int     g_lastViewW = 0;
static int     g_lastViewH = 0;
static int     g_lastScreenW = 0;
static int     g_lastScreenH = 0;
static bool    g_inGameplay = false;
static bool    g_modalUiOpen = false;
static DWORD   g_toastUntilTick = 0;
static bool    g_zoomDirty = false;
static DWORD   g_zoomDirtyTick = 0;
static bool    g_loggedFirstWheel = false;

static bool    g_bgCacheDisabledByUs = false;
static int     g_savedBgCacheFlag = 0;

// Edge-trigger key state
static bool    g_plusWasDown = false;
static bool    g_minusWasDown = false;
static bool    g_resetWasDown = false;

static float ClampZoom(float z) {
    float minZ = g_config.minZoom;
    float maxZ = g_config.maxZoom;
    if (minZ < 0.50f) minZ = 0.50f;
    if (maxZ > 4.00f) maxZ = 4.00f;
    if (maxZ < minZ)  maxZ = minZ;
    if (z < minZ) return minZ;
    if (z > maxZ) return maxZ;
    // Snap cleanly to 1.00x when very close
    if (fabsf(z - 1.0f) < 0.02f) return 1.0f;
    return z;
}

static bool IsZoomActive() {
    return g_zoomInit && g_config.enableCameraZoom && EnginePatchesIsVerifiedInquisitor();
}

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void CameraZoomAdjust(float delta) {
    if (!IsZoomActive()) return;
    EnterCriticalSection(&g_zoomCs);
    float oldZ = g_targetZoom;
    g_targetZoom = ClampZoom(g_targetZoom + delta);
    if (fabsf(g_targetZoom - oldZ) > 0.0001f) {
        g_zoomDirty = true;
        g_zoomDirtyTick = GetTickCount();
        g_toastUntilTick = g_zoomDirtyTick + ZOOM_TOAST_DURATION_MS;
    } else if (g_config.showZoomToast) {
        g_toastUntilTick = GetTickCount() + ZOOM_TOAST_DURATION_MS;
    }
    LeaveCriticalSection(&g_zoomCs);
}

void CameraZoomReset() {
    if (!IsZoomActive()) return;
    EnterCriticalSection(&g_zoomCs);
    float oldZ = g_targetZoom;
    g_targetZoom = ClampZoom(1.0f);
    if (fabsf(g_targetZoom - oldZ) > 0.0001f) {
        g_zoomDirty = true;
        g_zoomDirtyTick = GetTickCount();
    }
    if (g_config.showZoomToast) {
        g_toastUntilTick = GetTickCount() + ZOOM_TOAST_DURATION_MS;
    }
    LeaveCriticalSection(&g_zoomCs);
    LogInfo("[CameraZoom] Zoom reset to %.2fx via hotkey.", g_targetZoom);
}

void CameraZoomFlushPersist() {
    if (!g_zoomInit || !g_config.rememberLastZoom) return;
    float toSave = 0.0f;
    bool needSave = false;
    EnterCriticalSection(&g_zoomCs);
    if (g_zoomDirty) {
        toSave = g_targetZoom;
        g_zoomDirty = false;
        needSave = true;
    }
    LeaveCriticalSection(&g_zoomCs);
    if (needSave) {
        SaveLastZoomToIni(toSave);
    }
}

// ---------- Hook #1: Fix ground item-label clicking at any zoom level ----------
// In FUN_0045cb60 (0x0045D09A..0x0045D0DD), the engine computes:
//   local_48 = worldX - camLeft;
//   local_3c = worldY - camTop;
//   FUN_004fe450(&local_48, &local_3c); // ScreenToUI
// It assumed 1:1 world-to-screen scale (screenW == camW). When zoomed, floating
// item labels are projected via FUN_00418160 using (world - camOrigin) * (screen / cam),
// so we apply that exact scale factor here before FUN_004fe450 converts to UI coords!
static void ScaleLabelPickCoordsSEH(void* pGame, int* pX, int* pY) {
    __try {
        if (!pGame || !pX || !pY) return;

        const int screenW = *reinterpret_cast<const int*>(ADDR_SCREEN_W);
        const int screenH = *reinterpret_cast<const int*>(ADDR_SCREEN_H);
        if (screenW < 320 || screenW > 16384 || screenH < 240 || screenH > 16384) return;

        const int* pGameInt = reinterpret_cast<const int*>(pGame);
        if (pGameInt[0x16] != 2) return; // Only active during map gameplay

        const int heroIdx = pGameInt[0];
        if (heroIdx < 0 || heroIdx > 64) return;

        const int levelIdx = pGameInt[heroIdx * 0x48C + 0x2D];
        if (levelIdx < 0 || levelIdx >= 256) return;

        const int* pLevel = *reinterpret_cast<int* const*>(reinterpret_cast<const BYTE*>(pGame) + 0x60 + levelIdx * 4);
        if (!pLevel) return;

        const int* pMapView = *reinterpret_cast<int* const*>(pLevel);
        if (!pMapView) return;

        const int camW = pMapView[4] - pMapView[2];
        const int camH = pMapView[5] - pMapView[3];
        if (camW < 320 || camH < 240) return;
        if (camW == screenW && camH == screenH) return;

        const double sx = static_cast<double>(*pX) * static_cast<double>(screenW) / static_cast<double>(camW);
        const double sy = static_cast<double>(*pY) * static_cast<double>(screenH) / static_cast<double>(camH);
        *pX = static_cast<int>(sx >= 0.0 ? (sx + 0.5) : (sx - 0.5));
        *pY = static_cast<int>(sy >= 0.0 ? (sy + 0.5) : (sy - 0.5));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Leave coordinates untouched on any unexpected pointer state
    }
}

static void __fastcall HookedLabelPickScreenToUI(void* pGame, void* /*unusedEdx*/, int* pX, int* pY) {
    if (IsZoomActive()) {
        ScaleLabelPickCoordsSEH(pGame, pX, pY);
    }
    auto origFn = reinterpret_cast<PFN_ScreenToUI>(ADDR_ORIG_SCREEN2UI);
    origFn(pGame, nullptr, pX, pY);
}

static void InstallLabelPickHook() {
    if (g_labelPickHookActive) return;
    if (!VerifySignatureSEH(ADDR_LABEL_PICK_SIG, kSigLabelPick, sizeof(kSigLabelPick))) {
        LogWarn("[CameraZoom] Label-pick signature mismatch at 0x%08X — skipping item-label zoom fix.",
                static_cast<unsigned>(ADDR_LABEL_PICK_SIG));
        return;
    }

    uint8_t* pRel = reinterpret_cast<uint8_t*>(ADDR_LABEL_PICK_CALL + 1);
    memcpy(g_savedLabelPickRel, pRel, 4);

    DWORD oldProt = 0;
    if (!VirtualProtect(pRel, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[CameraZoom] VirtualProtect failed on label-pick call site.");
        return;
    }
    int32_t newRel = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedLabelPickScreenToUI) - (ADDR_LABEL_PICK_CALL + 5));
    memcpy(pRel, &newRel, 4);
    VirtualProtect(pRel, 4, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_LABEL_PICK_CALL), 5);

    g_labelPickHookActive = true;
    LogInfo("[CameraZoom] Ground item-label zoom hit-test fix installed at 0x%08X.",
            static_cast<unsigned>(ADDR_LABEL_PICK_CALL));
}

static void RemoveLabelPickHook() {
    if (!g_labelPickHookActive) return;
    uint8_t* pRel = reinterpret_cast<uint8_t*>(ADDR_LABEL_PICK_CALL + 1);
    DWORD oldProt = 0;
    if (VirtualProtect(pRel, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(pRel, g_savedLabelPickRel, 4);
        VirtualProtect(pRel, 4, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_LABEL_PICK_CALL), 5);
    }
    g_labelPickHookActive = false;
}

// ---------- Hook #2: DirectInput8 Ctrl + Mouse Wheel support ----------
// Inquisitor reads buffered mouse wheel events (DIMOFS_Z -> actionCode 0x100 up / 0x101 down)
// via IDirectInputDevice8::GetDeviceData inside FUN_0050a5e0. In exclusive fullscreen mode,
// Windows does not deliver WM_MOUSEWHEEL to WndProc, so hooking the DirectInput dispatch
// makes Ctrl + Mouse Wheel work reliably in both fullscreen and windowed modes!
static bool IsDirectInputCtrlDownSEH(void* inputMgr) {
    __try {
        if (!inputMgr) return false;
        const BYTE* base = reinterpret_cast<const BYTE*>(inputMgr);
        // Verified in FUN_0045cb60: InputMgr+0x6B5 = DIK_LCONTROL, InputMgr+0x735 = DIK_RCONTROL
        return ((base[0x6B5] & 0x80) != 0) || ((base[0x735] & 0x80) != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint32_t __fastcall HookedDirectInputMouseDispatch(void* inputMgr, void* /*unusedEdx*/,
                                                          int actionCode, uint32_t flagsByte) {
    if ((actionCode == 0x100 || actionCode == 0x101) &&
        IsZoomActive() && g_config.enableCtrlMouseWheel) {
        bool ctrlDown = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
                        IsDirectInputCtrlDownSEH(inputMgr);
        if (ctrlDown) {
            bool inGame = false;
            bool modalOpen = false;
            EnterCriticalSection(&g_zoomCs);
            inGame = g_inGameplay;
            modalOpen = g_modalUiOpen;
            LeaveCriticalSection(&g_zoomCs);

            if (inGame && !modalOpen) {
                float step = (g_config.zoomStep > 0.01f) ? g_config.zoomStep : 0.125f;
                CameraZoomAdjust(actionCode == 0x100 ? step : -step);
                if (!g_loggedFirstWheel) {
                    g_loggedFirstWheel = true;
                    LogInfo("[CameraZoom] DirectInput Ctrl+MouseWheel input active (code=0x%X).", actionCode);
                }
                return 1; // Consume wheel event while Ctrl is held during gameplay
            }
        }
    }

    auto origFn = reinterpret_cast<PFN_InputDispatch>(ADDR_ORIG_INPUT_DISPATCH);
    return origFn(inputMgr, nullptr, actionCode, flagsByte);
}

static void InstallDirectInputWheelHook() {
    if (g_diWheelHookActive) return;
    if (!VerifySignatureSEH(ADDR_DI_WHEEL_SIG, kSigDIWheelCall, sizeof(kSigDIWheelCall))) {
        LogWarn("[CameraZoom] DirectInput wheel signature mismatch at 0x%08X — falling back to WM_MOUSEWHEEL.",
                static_cast<unsigned>(ADDR_DI_WHEEL_SIG));
        return;
    }

    uint8_t* pRel = reinterpret_cast<uint8_t*>(ADDR_DI_WHEEL_CALL + 1);
    memcpy(g_savedDIWheelRel, pRel, 4);

    DWORD oldProt = 0;
    if (!VirtualProtect(pRel, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[CameraZoom] VirtualProtect failed on DirectInput wheel call site.");
        return;
    }
    int32_t newRel = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedDirectInputMouseDispatch) - (ADDR_DI_WHEEL_CALL + 5));
    memcpy(pRel, &newRel, 4);
    VirtualProtect(pRel, 4, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DI_WHEEL_CALL), 5);

    g_diWheelHookActive = true;
    LogInfo("[CameraZoom] DirectInput8 Ctrl+MouseWheel hook installed at 0x%08X.",
            static_cast<unsigned>(ADDR_DI_WHEEL_CALL));
}

static void RemoveDirectInputWheelHook() {
    if (!g_diWheelHookActive) return;
    uint8_t* pRel = reinterpret_cast<uint8_t*>(ADDR_DI_WHEEL_CALL + 1);
    DWORD oldProt = 0;
    if (VirtualProtect(pRel, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(pRel, g_savedDIWheelRel, 4);
        VirtualProtect(pRel, 4, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DI_WHEEL_CALL), 5);
    }
    g_diWheelHookActive = false;
}

// Fallback WndProc handler (only active if DirectInput wheel hook was not installed)
static LRESULT CALLBACK ZoomWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEWHEEL && !g_diWheelHookActive && IsZoomActive() && g_config.enableCtrlMouseWheel) {
        bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        if (ctrlDown) {
            bool inGame = false;
            bool modalOpen = false;
            EnterCriticalSection(&g_zoomCs);
            inGame = g_inGameplay;
            modalOpen = g_modalUiOpen;
            LeaveCriticalSection(&g_zoomCs);

            if (inGame && !modalOpen) {
                short wheelDelta = static_cast<short>(HIWORD(wParam));
                if (wheelDelta != 0) {
                    float step = (g_config.zoomStep > 0.01f) ? g_config.zoomStep : 0.125f;
                    int notches = wheelDelta / WHEEL_DELTA;
                    if (notches == 0) notches = (wheelDelta > 0) ? 1 : -1;
                    CameraZoomAdjust(step * static_cast<float>(notches));
                    if (!g_loggedFirstWheel) {
                        g_loggedFirstWheel = true;
                        LogInfo("[CameraZoom] WM_MOUSEWHEEL Ctrl+Wheel input active (delta=%d).", static_cast<int>(wheelDelta));
                    }
                    return 0;
                }
            }
        }
    } else if (msg == WM_NCDESTROY && hwnd == g_gameHwnd && g_origWndProc) {
        WNDPROC orig = g_origWndProc;
        SetWindowLongA(hwnd, GWL_WNDPROC, reinterpret_cast<LONG>(orig));
        g_origWndProc = nullptr;
        g_gameHwnd = nullptr;
        return CallWindowProcA(orig, hwnd, msg, wParam, lParam);
    }

    if (g_origWndProc) {
        return CallWindowProcA(g_origWndProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void CameraZoomInit() {
    if (g_zoomInit) return;
    InitializeCriticalSection(&g_zoomCs);
    g_zoomInit = true;

    float initialZoom = g_config.defaultZoom;
    if (g_config.rememberLastZoom && g_config.lastZoom > 0.01f) {
        initialZoom = g_config.lastZoom;
    }
    g_targetZoom = ClampZoom(initialZoom);
    g_effectiveZoom = 1.0f;
    g_toastUntilTick = 0;
    g_zoomDirty = false;

    if (g_config.enableCameraZoom && EnginePatchesIsVerifiedInquisitor()) {
        LogInfo("[CameraZoom] Enabled! Initial=%.2fx (Default=%.2fx Last=%.2fx Remember=%d) Range=[%.2fx..%.2fx] Step=%.3f CtrlWheel=%d",
                g_targetZoom, g_config.defaultZoom, g_config.lastZoom,
                g_config.rememberLastZoom ? 1 : 0,
                g_config.minZoom, g_config.maxZoom, g_config.zoomStep,
                g_config.enableCtrlMouseWheel ? 1 : 0);
        InstallLabelPickHook();
        InstallDirectInputWheelHook();
    }
}

void CameraZoomShutdown() {
    if (!g_zoomInit) return;
    CameraZoomFlushPersist();
    RemoveDirectInputWheelHook();
    RemoveLabelPickHook();
    CameraZoomDetachWindow();
    DeleteCriticalSection(&g_zoomCs);
    g_zoomInit = false;
}

void CameraZoomAttachWindow(HWND hwnd) {
    if (!IsZoomActive() || !hwnd || !IsWindow(hwnd)) return;
    if (g_gameHwnd == hwnd && g_origWndProc != nullptr) return;

    CameraZoomDetachWindow();
    LONG prev = SetWindowLongA(hwnd, GWL_WNDPROC, reinterpret_cast<LONG>(&ZoomWndProc));
    if (prev != 0) {
        g_gameHwnd = hwnd;
        g_origWndProc = reinterpret_cast<WNDPROC>(prev);
        LogInfo("[CameraZoom] Attached to game window HWND=%p.", hwnd);
    }
}

void CameraZoomDetachWindow() {
    if (g_gameHwnd && g_origWndProc && IsWindow(g_gameHwnd)) {
        LONG cur = GetWindowLongA(g_gameHwnd, GWL_WNDPROC);
        if (cur == reinterpret_cast<LONG>(&ZoomWndProc)) {
            SetWindowLongA(g_gameHwnd, GWL_WNDPROC, reinterpret_cast<LONG>(g_origWndProc));
        }
    }
    g_gameHwnd = nullptr;
    g_origWndProc = nullptr;
}

static void PollKeyboardHotkeys(bool inGameplay, bool modalUiOpen) {
    // Never fire zoom hotkeys while in menus, loading screens, or modal Save/Load dialogs
    // (prevents typing '0' on Numpad or pressing Home in save-name boxes from resetting zoom!)
    if (!inGameplay || modalUiOpen) {
        g_plusWasDown = false;
        g_minusWasDown = false;
        g_resetWasDown = false;
        return;
    }

    // Only react when the game window is focused (if known)
    if (g_gameHwnd && GetForegroundWindow() != g_gameHwnd) {
        g_plusWasDown = false;
        g_minusWasDown = false;
        g_resetWasDown = false;
        return;
    }

    float step = (g_config.zoomStep > 0.01f) ? g_config.zoomStep : 0.125f;

    bool plusDown  = ((GetAsyncKeyState(VK_ADD) & 0x8000) != 0) ||
                     ((GetAsyncKeyState(VK_OEM_PLUS) & 0x8000) != 0);
    bool minusDown = ((GetAsyncKeyState(VK_SUBTRACT) & 0x8000) != 0) ||
                     ((GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) != 0);
    bool resetDown = ((GetAsyncKeyState(VK_HOME) & 0x8000) != 0) ||
                     ((GetAsyncKeyState(VK_NUMPAD0) & 0x8000) != 0);

    if (plusDown && !g_plusWasDown) {
        CameraZoomAdjust(step);
    }
    if (minusDown && !g_minusWasDown) {
        CameraZoomAdjust(-step);
    }
    if (resetDown && !g_resetWasDown) {
        CameraZoomReset();
    }

    g_plusWasDown  = plusDown;
    g_minusWasDown = minusDown;
    g_resetWasDown = resetDown;
}

struct ApplyResult {
    bool  inGameplay = false;
    bool  modalUiOpen = false;
    int   screenW = 0;
    int   screenH = 0;
    int   viewW = 0;
    int   viewH = 0;
    float effectiveZoom = 1.0f;
    bool  appliedChange = false;
};

// Isolated SEH helper (no C++ objects with destructors inside __try)
static void ApplyZoomSEH(float targetZoom, ApplyResult* outRes) {
    __try {
        int screenW = *reinterpret_cast<const int*>(ADDR_SCREEN_W);
        int screenH = *reinterpret_cast<const int*>(ADDR_SCREEN_H);
        if (screenW < 320 || screenW > 16384 || screenH < 240 || screenH > 16384) {
            return;
        }
        outRes->screenW = screenW;
        outRes->screenH = screenH;

        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return;
        int* pGame = *reinterpret_cast<int* const*>(pRoot);
        if (!pGame) return;

        // Check modal/menu overlay flag (pGame+0xA8 -> pUI, pUI+0x8BC != 0 when Save/Load/Menu dialog open)
        const BYTE* pUI = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pGame) + 0xA8);
        if (pUI && pUI[0x8BC] != 0) {
            outRes->modalUiOpen = true;
        }

        // Game state: 2 == normal map gameplay (4=menu, 8=cutscene, 9=automap, 10=video)
        int gameState = pGame[0x16];
        if (gameState != 2) return;

        int heroIdx = pGame[0];
        if (heroIdx < 0 || heroIdx > 64) return;

        int levelIdx = pGame[heroIdx * 0x48C + 0x2D];
        if (levelIdx < 0 || levelIdx >= 256) return;

        int* pLevel = *reinterpret_cast<int* const*>(reinterpret_cast<const BYTE*>(pGame) + 0x60 + levelIdx * 4);
        if (!pLevel) return;

        int* pMapView = *reinterpret_cast<int* const*>(pLevel);
        if (!pMapView) return;

        // MapView+0x18 = LevelGfx*, LevelGfx+0x38 = mapWidth, LevelGfx+0x3C = mapHeight
        int* pLevelGfx = *reinterpret_cast<int* const*>(reinterpret_cast<const BYTE*>(pMapView) + 0x18);
        if (!pLevelGfx) return;

        int mapW = *reinterpret_cast<const int*>(reinterpret_cast<const BYTE*>(pLevelGfx) + 0x38);
        int mapH = *reinterpret_cast<const int*>(reinterpret_cast<const BYTE*>(pLevelGfx) + 0x3C);
        if (mapW < 320 || mapW > 65536 || mapH < 240 || mapH > 65536) return;

        outRes->inGameplay = true;

        // Protect against UseBackgroundBuffer (DAT_0085e108) pixel-scroll mismatch when zoom != 1.0
        int* pBgFlag = reinterpret_cast<int*>(ADDR_BG_CACHE_FLAG);
        int* pBgRect = reinterpret_cast<int*>(ADDR_BG_CACHE_RECT);
        bool wantZoom = (fabsf(targetZoom - 1.0f) > 0.001f);
        if (wantZoom) {
            if (*pBgFlag != 0) {
                g_savedBgCacheFlag = *pBgFlag;
                *pBgFlag = 0;
                g_bgCacheDisabledByUs = true;
                pBgRect[0] = pBgRect[1] = pBgRect[2] = pBgRect[3] = 0;
            }
        } else if (g_bgCacheDisabledByUs) {
            *pBgFlag = g_savedBgCacheFlag;
            g_bgCacheDisabledByUs = false;
            pBgRect[0] = pBgRect[1] = pBgRect[2] = pBgRect[3] = 0;
        }

        // Compute desired camera world width/height preserving screen aspect ratio
        int targetW = static_cast<int>(static_cast<float>(screenW) / targetZoom + 0.5f);
        int targetH = static_cast<int>(static_cast<float>(screenH) / targetZoom + 0.5f);
        if (targetW < 320) targetW = 320;
        if (targetH < 240) targetH = 240;

        // Fit inside small interior maps without stretching aspect ratio
        if (targetW > mapW || targetH > mapH) {
            float scaleW = static_cast<float>(mapW) / static_cast<float>(screenW);
            float scaleH = static_cast<float>(mapH) / static_cast<float>(screenH);
            float fit = (scaleW < scaleH) ? scaleW : scaleH;
            if (fit > 0.0f) {
                targetW = static_cast<int>(static_cast<float>(screenW) * fit);
                targetH = static_cast<int>(static_cast<float>(screenH) * fit);
            }
            if (targetW > mapW) targetW = mapW;
            if (targetH > mapH) targetH = mapH;
            if (targetW < 320)  targetW = (mapW < 320) ? mapW : 320;
            if (targetH < 240)  targetH = (mapH < 240) ? mapH : 240;
        }

        int curLeft   = pMapView[2];
        int curTop    = pMapView[3];
        int curRight  = pMapView[4];
        int curBottom = pMapView[5];
        int curW = curRight - curLeft;
        int curH = curBottom - curTop;

        if (curW != targetW || curH != targetH) {
            int cx = curLeft + (curW / 2);
            int cy = curTop  + (curH / 2);
            int newLeft = cx - (targetW / 2);
            int newTop  = cy - (targetH / 2);

            if (newLeft + targetW > mapW) newLeft = mapW - targetW;
            if (newLeft < 0) newLeft = 0;
            if (newTop + targetH > mapH) newTop = mapH - targetH;
            if (newTop < 0) newTop = 0;

            pMapView[2] = newLeft;
            pMapView[3] = newTop;
            pMapView[4] = newLeft + targetW;
            pMapView[5] = newTop + targetH;
            pBgRect[0] = pBgRect[1] = pBgRect[2] = pBgRect[3] = 0;
            outRes->appliedChange = true;
        }

        outRes->viewW = targetW;
        outRes->viewH = targetH;
        outRes->effectiveZoom = (targetW > 0) ? (static_cast<float>(screenW) / static_cast<float>(targetW)) : 1.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outRes->inGameplay = false;
    }
}

void CameraZoomOnBeginScene() {
    if (!IsZoomActive()) return;

    float curTarget = 1.0f;
    bool wasInGame = false;
    bool wasModal = false;
    bool shouldFlush = false;
    float zoomToFlush = 1.0f;
    DWORD now = GetTickCount();

    EnterCriticalSection(&g_zoomCs);
    curTarget = g_targetZoom;
    wasInGame = g_inGameplay;
    wasModal  = g_modalUiOpen;
    if (g_zoomDirty && g_config.rememberLastZoom &&
        static_cast<DWORD>(now - g_zoomDirtyTick) >= ZOOM_SAVE_DEBOUNCE_MS) {
        shouldFlush = true;
        zoomToFlush = g_targetZoom;
        g_zoomDirty = false;
    }
    LeaveCriticalSection(&g_zoomCs);

    if (shouldFlush) {
        SaveLastZoomToIni(zoomToFlush);
    }

    PollKeyboardHotkeys(wasInGame, wasModal);

    // Re-read target in case hotkeys just changed it
    EnterCriticalSection(&g_zoomCs);
    curTarget = g_targetZoom;
    LeaveCriticalSection(&g_zoomCs);

    ApplyResult res;
    ApplyZoomSEH(curTarget, &res);

    EnterCriticalSection(&g_zoomCs);
    g_inGameplay  = res.inGameplay;
    g_modalUiOpen = res.modalUiOpen;
    if (res.inGameplay) {
        g_lastScreenW = res.screenW;
        g_lastScreenH = res.screenH;
        g_lastViewW   = res.viewW;
        g_lastViewH   = res.viewH;
        g_effectiveZoom = res.effectiveZoom;
    }
    LeaveCriticalSection(&g_zoomCs);

    if (res.inGameplay && !wasInGame) {
        LogInfo("[CameraZoom] Gameplay active: %.2fx (Target=%.2fx, Screen=%dx%d -> WorldView=%dx%d).",
                res.effectiveZoom, curTarget, res.screenW, res.screenH, res.viewW, res.viewH);
    }
}

CameraZoomState CameraZoomGetState() {
    CameraZoomState st;
    if (!IsZoomActive()) return st;

    DWORD now = GetTickCount();
    EnterCriticalSection(&g_zoomCs);
    st.enabled       = true;
    st.inGameplay    = g_inGameplay;
    st.targetZoom    = g_targetZoom;
    st.effectiveZoom = g_effectiveZoom;
    st.viewWidth     = g_lastViewW;
    st.viewHeight    = g_lastViewH;
    st.screenWidth   = g_lastScreenW;
    st.screenHeight  = g_lastScreenH;
    st.showToast     = g_config.showZoomToast && g_inGameplay &&
                       (g_toastUntilTick != 0) &&
                       (static_cast<LONG>(g_toastUntilTick - now) > 0);
    LeaveCriticalSection(&g_zoomCs);
    return st;
}
