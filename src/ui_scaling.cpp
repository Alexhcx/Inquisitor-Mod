#include "ui_scaling.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstring>
#include <cmath>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_SCREEN_W      = 0x0085D400; // DAT_0085d400
static constexpr uintptr_t ADDR_SCREEN_H      = 0x0085D368; // DAT_0085d368
static constexpr uintptr_t ADDR_CLIENT_W      = 0x0085D330; // DAT_0085d330
static constexpr uintptr_t ADDR_CLIENT_H      = 0x0085D334; // DAT_0085d334

static constexpr uintptr_t ADDR_UI_ONRESIZE   = 0x00568A10; // FUN_00568a10 (UI::OnResize)
static constexpr uintptr_t ADDR_S2UI_SIG      = 0x0056FC90; // Inside FUN_0056fc00 (UI::ScreenToUI)
static constexpr uintptr_t ADDR_S2UI_JZ       = 0x0056FCA2; // 0F 84 BE 00 00 00 (JZ 0x0056FD66)
static constexpr uintptr_t ADDR_S2UI_EPILOGUE = 0x0056FD66; // MOV ESP, EBP; POP EBP; RET 0xC

// Sprite UV sub-texel alignment fix (fixes 1px magenta/red placeholder bleed on scaled UI)
// Verified in Ghidra: FUN_0040d390 builds all 2D sprite quads (called only from 0x0040EAD0 & 0x0040ED99)
static constexpr uintptr_t ADDR_SCALE_X           = 0x006FE6F4; // _DAT_006fe6f4 (float)
static constexpr uintptr_t ADDR_SCALE_Y           = 0x006FE6F8; // _DAT_006fe6f8 (float)
static constexpr uintptr_t ADDR_D3D_DEVICE        = 0x0085E0DC; // DAT_0085e0dc (IDirect3DDevice8*)
static constexpr uintptr_t ADDR_VP_X              = 0x0085D500; // DAT_0085d500 (D3DVIEWPORT8.X)
static constexpr uintptr_t ADDR_VP_Y              = 0x0085D504; // DAT_0085d504 (D3DVIEWPORT8.Y)
static constexpr uintptr_t ADDR_VP_W              = 0x0085D508; // DAT_0085d508 (D3DVIEWPORT8.Width)
static constexpr uintptr_t ADDR_VP_H              = 0x0085D50C; // DAT_0085d50c (D3DVIEWPORT8.Height)
static constexpr uintptr_t ADDR_ORIG_BUILD_VERTS  = 0x0040D390; // FUN_0040d390
static constexpr uintptr_t ADDR_DRAW_IMM_SIG      = 0x0040EAC6; // Inside FUN_0040ea80
static constexpr uintptr_t ADDR_DRAW_IMM_CALL     = 0x0040EAD0; // E8 BB E8 FF FF -> CALL 0x0040D390
static constexpr uintptr_t ADDR_DRAW_BATCH_SIG    = 0x0040ED8E; // Inside FUN_0040ed50
static constexpr uintptr_t ADDR_DRAW_BATCH_CALL   = 0x0040ED99; // E8 F2 E5 FF FF -> CALL 0x0040D390

// Exact 24-byte signatures verified from Inquisitor.exe v1.10.18
static const uint8_t kSigUIOnResize[24] = {
    0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B,
    0x45, 0xFC, 0x8B, 0x0D, 0x00, 0xD4, 0x85, 0x00,
    0x3B, 0x88, 0xB0, 0x0F, 0x00, 0x00, 0x75, 0x17
};

static const uint8_t kSigScreenToUI[24] = {
    0x8B, 0x4D, 0xDC, 0x8A, 0x91, 0xBC, 0x08, 0x00,
    0x00, 0x88, 0x55, 0xE3, 0x0F, 0xB6, 0x45, 0xE3,
    0x85, 0xC0, 0x0F, 0x84, 0xBE, 0x00, 0x00, 0x00
};

static const uint8_t kSigDrawImmCall[18] = {
    0x56, 0x8B, 0x74, 0x24, 0x14,
    0x52, 0x8B, 0x54, 0x24, 0x1C,
    0xE8, 0xBB, 0xE8, 0xFF, 0xFF,
    0x83, 0xC4, 0x04
};

static const uint8_t kSigDrawBatchCall[16] = {
    0x8D, 0x0C, 0xD0,
    0x8B, 0x54, 0x24, 0x10,
    0x8B, 0x44, 0x24, 0x0C,
    0xE8, 0xF2, 0xE5, 0xFF, 0xFF
};

using PFN_UIOnResize = uint32_t (__fastcall*)(void* uiThis, void* unusedEdx);

static bool            g_uiScaleInit = false;
static bool            g_hooksActive = false;
static bool            g_uvClampHookActive = false;
static uint8_t*        g_execPage = nullptr;
static PFN_UIOnResize  g_origUIOnResize = nullptr;
static uint8_t         g_savedOnResizeBytes[7] = {0};
static uint8_t         g_savedS2UIBytes[6] = {0};
static uint8_t         g_savedDrawImmRel[4] = {0};
static uint8_t         g_savedDrawBatchRel[4] = {0};
static const uintptr_t g_origBuildVertsPtr = ADDR_ORIG_BUILD_VERTS;

static CRITICAL_SECTION g_uiCs;
static UIScalingState   g_uiState = {};
static int              g_lastLoggedW = 0;
static int              g_lastLoggedH = 0;

static void ComputeLogicalUISize(int realW, int realH, int* outW, int* outH) {
    if (realW < 1024 || realH < 768) {
        *outW = realW;
        *outH = realH;
        return;
    }

    float scale = 1.0f;
    if (g_config.uiScaleFixed > 0.01f) {
        scale = g_config.uiScaleFixed;
    } else {
        // Automatic mode: scale proportionally so logical UI height ~= uiAutoTargetHeight
        float targetH = static_cast<float>(g_config.uiAutoTargetHeight);
        if (targetH < 768.0f) targetH = 768.0f;
        if (static_cast<float>(realH) > targetH) {
            scale = static_cast<float>(realH) / targetH;
        }
    }

    if (scale < 1.0f) scale = 1.0f;
    if (scale > 3.5f) scale = 3.5f;

    // Never shrink logical UI below the engine's native 1024x768 baseline, preserving aspect ratio
    float maxScaleW = static_cast<float>(realW) / 1024.0f;
    float maxScaleH = static_cast<float>(realH) / 768.0f;
    float maxSafeScale = (maxScaleW < maxScaleH) ? maxScaleW : maxScaleH;
    if (maxSafeScale < 1.0f) maxSafeScale = 1.0f;
    if (scale > maxSafeScale) scale = maxSafeScale;

    int uiW = static_cast<int>(static_cast<float>(realW) / scale + 0.5f);
    int uiH = static_cast<int>(static_cast<float>(realH) / scale + 0.5f);

    if (uiW < 1024) uiW = 1024;
    if (uiH < 768)  uiH = 768;
    if (uiW > realW) uiW = realW;
    if (uiH > realH) uiH = realH;

    *outW = uiW;
    *outH = uiH;
}

static uint32_t __fastcall HookedUIOnResize(void* uiThis, void* unusedEdx) {
    int* pScreenW = reinterpret_cast<int*>(ADDR_SCREEN_W);
    int* pScreenH = reinterpret_cast<int*>(ADDR_SCREEN_H);

    int realW = *pScreenW;
    int realH = *pScreenH;
    int uiW = realW;
    int uiH = realH;

    if (g_config.enableUIScaling && realW > 0 && realH > 0) {
        ComputeLogicalUISize(realW, realH, &uiW, &uiH);
    }

    *pScreenW = uiW;
    *pScreenH = uiH;
    uint32_t ret = g_origUIOnResize(uiThis, unusedEdx);
    *pScreenW = realW;
    *pScreenH = realH;

    if (realW > 0 && realH > 0 && uiW > 0 && uiH > 0) {
        float effScale = static_cast<float>(realW) / static_cast<float>(uiW);
        EnterCriticalSection(&g_uiCs);
        g_uiState.active = true;
        g_uiState.screenWidth = realW;
        g_uiState.screenHeight = realH;
        g_uiState.logicalWidth = uiW;
        g_uiState.logicalHeight = uiH;
        g_uiState.scaleFactor = effScale;
        LeaveCriticalSection(&g_uiCs);

        if (realW != g_lastLoggedW || realH != g_lastLoggedH) {
            g_lastLoggedW = realW;
            g_lastLoggedH = realH;
            LogInfo("[UIScaling] Applied UI layout: Screen=%dx%d -> LogicalUI=%dx%d (%.2fx)",
                    realW, realH, uiW, uiH, effScale);
        }
    }

    return ret;
}

static void __stdcall ScaleGameplayUICoord(void* uiThis, int* pX, int* pY) {
    if (!uiThis || !pX || !pY) return;
    const int uiW = *reinterpret_cast<const int*>(reinterpret_cast<const BYTE*>(uiThis) + 0xFB0);
    const int uiH = *reinterpret_cast<const int*>(reinterpret_cast<const BYTE*>(uiThis) + 0xFB4);
    const int clientW = *reinterpret_cast<const int*>(ADDR_CLIENT_W);
    const int clientH = *reinterpret_cast<const int*>(ADDR_CLIENT_H);

    if (uiW <= 0 || uiH <= 0 || clientW <= 0 || clientH <= 0) return;
    if (uiW == clientW && uiH == clientH) return;

    const double fx = static_cast<double>(*pX) * static_cast<double>(uiW) / static_cast<double>(clientW);
    const double fy = static_cast<double>(*pY) * static_cast<double>(uiH) / static_cast<double>(clientH);
    *pX = static_cast<int>(fx >= 0.0 ? (fx + 0.5) : (fx - 0.5));
    *pY = static_cast<int>(fy >= 0.0 ? (fy + 0.5) : (fy - 0.5));
}

using PFN_Dev_SetTextureStageState = HRESULT (STDMETHODCALLTYPE*)(void* self, DWORD Stage, DWORD Type, DWORD Value);

static DWORD g_addrModeApplied = 0; // 0 = unknown, 1 = WRAP, 3 = CLAMP

static void EnsureAddressModeSEH(DWORD desiredMode) {
    if (g_addrModeApplied == desiredMode) return;
    void* dev = *reinterpret_cast<void**>(ADDR_D3D_DEVICE);
    if (!dev) return;
    __try {
        void** vt = *reinterpret_cast<void***>(dev);
        if (!vt) return;
        auto fnSetTSS = reinterpret_cast<PFN_Dev_SetTextureStageState>(vt[63]); // +0xFC SetTextureStageState
        fnSetTSS(dev, 0, 13 /* D3DTSS_ADDRESSU */, desiredMode);
        fnSetTSS(dev, 0, 14 /* D3DTSS_ADDRESSV */, desiredMode);
        g_addrModeApplied = desiredMode;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void __stdcall ComputeAlignedSpriteQuadAndUV(
    const float* quadIn, const float* uvIn, float* quadOut, float* uvOut, uint32_t rotatedFlag)
{
    for (int i = 0; i < 8; ++i) quadOut[i] = quadIn[i];
    float u0 = uvIn[0];
    float v0 = uvIn[1];
    float u1 = uvIn[2];
    float v1 = uvIn[3];

    if (g_hooksActive && g_uiState.scaleFactor > 1.01f && (rotatedFlag & 0xFFu) == 0u) {
        const float scaleX = *reinterpret_cast<const float*>(ADDR_SCALE_X);
        const float scaleY = *reinterpret_cast<const float*>(ADDR_SCALE_Y);
        const float uiScale = g_uiState.scaleFactor;

        // Only adjust UI-scaled full-texture child widget sprites ([0,0..1,1]).
        // Large parent background panels (e.g., 414x492 status sheet), fonts, and world sprites stay 100% untouched.
        if (fabsf(scaleX - uiScale) < 0.01f && fabsf(scaleY - uiScale) < 0.01f &&
            fabsf(u0) < 0.001f && fabsf(v0) < 0.001f &&
            fabsf(u1 - 1.0f) < 0.001f && fabsf(v1 - 1.0f) < 0.001f)
        {
            float xMin = quadIn[0], xMax = quadIn[0];
            float yMin = quadIn[1], yMax = quadIn[1];
            for (int i = 1; i < 4; ++i) {
                const float x = quadIn[2 * i];
                const float y = quadIn[2 * i + 1];
                if (x < xMin) xMin = x;
                if (x > xMax) xMax = x;
                if (y < yMin) yMin = y;
                if (y > yMax) yMax = y;
            }
            const float wLog = (xMax - xMin) + 1.0f;
            const float hLog = (yMax - yMin) + 1.0f;

            // Target child UI controls (labels, stat fields, alignment bar, +/- buttons, skill rows),
            // never full parent background panels (>320px wide or >80px tall).
            if (wLog >= 8.0f && hLog >= 8.0f && wLog <= 320.0f && hLog <= 80.0f) {
                EnsureAddressModeSEH(3u /* D3DTADDRESS_CLAMP */);

                const float vpX = static_cast<float>(*reinterpret_cast<const int*>(ADDR_VP_X));
                const float vpY = static_cast<float>(*reinterpret_cast<const int*>(ADDR_VP_Y));
                const float vpW = static_cast<float>(*reinterpret_cast<const int*>(ADDR_VP_W));
                const float vpH = static_cast<float>(*reinterpret_cast<const int*>(ADDR_VP_H));

                const float sx0 = xMin * scaleX;
                const float sx1 = (xMax + 1.0f) * scaleX;
                const float sy0 = yMin * scaleY;
                const float sy1 = (yMax + 1.0f) * scaleY;

                const bool tightViewport =
                    (vpW > 0.0f && vpH > 0.0f &&
                     fabsf(sx0 - vpX) <= 3.5f && fabsf(sx1 - (vpX + vpW)) <= 3.5f &&
                     fabsf(sy0 - vpY) <= 3.5f && fabsf(sy1 - (vpY + vpH)) <= 3.5f);

                // If hardware SetViewport tightly clips this control, overfill by 1.5 screen px on all
                // 4 edges (SetViewport clips the overhang to the exact pixel!). Otherwise pad right/bottom
                // by +0.5 logical px to cancel FUN_0040d390's -0.5*scale shortfall so parent magenta/red
                // placeholder rectangles behind child controls can never peek out at high resolutions.
                const float padL = tightViewport ? (1.5f / scaleX) : 0.0f;
                const float padR = tightViewport ? (1.5f / scaleX) : 0.5f;
                const float padT = tightViewport ? (1.5f / scaleY) : 0.0f;
                const float padB = tightViewport ? (1.5f / scaleY) : 0.5f;

                const float xMid = (xMin + xMax) * 0.5f;
                const float yMid = (yMin + yMax) * 0.5f;
                for (int i = 0; i < 4; ++i) {
                    if (quadOut[2 * i] < xMid) quadOut[2 * i] -= padL;
                    else                       quadOut[2 * i] += padR;
                    if (quadOut[2 * i + 1] < yMid) quadOut[2 * i + 1] -= padT;
                    else                           quadOut[2 * i + 1] += padB;
                }

                // Expand UV proportionally so interior texels stay 100% unshifted and unstretched;
                // D3DTADDRESS_CLAMP cleanly repeats the edge texel inside the hardware-clipped border.
                u0 -= padL / wLog;
                u1 += padR / wLog;
                v0 -= padT / hLog;
                v1 += padB / hLog;
            }
        }
    }

    uvOut[0] = u0;
    uvOut[1] = v0;
    uvOut[2] = u1;
    uvOut[3] = v1;
}

static void __declspec(naked) HookedBuildSpriteVertsThunk() {
    __asm {
        // Custom register convention of FUN_0040d390:
        //   EAX = quadXY, ECX = outVerts, EDX = colors, ESI = uvRect, [esp+4] = rotatedFlag
        push esi
        push eax
        push ecx
        push edx
        sub  esp, 48                // [esp+0x00..0x0F] = adjUV[4], [esp+0x10..0x2F] = adjQuad[8]

        lea  ecx, [esp + 0x10]      // ecx = adjQuad
        mov  edx, esp               // edx = adjUV
        push dword ptr [esp + 0x44] // arg5: rotatedFlag
        push edx                    // arg4: float* uvOut (adjUV)
        push ecx                    // arg3: float* quadOut (adjQuad)
        push esi                    // arg2: const float* uvIn
        push eax                    // arg1: const float* quadIn
        call ComputeAlignedSpriteQuadAndUV // __stdcall cleans 20 bytes

        mov  esi, esp               // esi = adjUV
        lea  eax, [esp + 0x10]      // eax = adjQuad
        mov  edx, [esp + 0x30]      // edx = colors
        mov  ecx, [esp + 0x34]      // ecx = outVerts
        push dword ptr [esp + 0x44] // rotatedFlag
        call dword ptr [g_origBuildVertsPtr]
        add  esp, 4                 // clean rotatedFlag

        add  esp, 48
        pop  edx
        pop  ecx
        pop  eax
        pop  esi
        ret
    }
}

void UIScalingOnPresent(void* /*pDevice*/) {
    // Re-sync D3DTADDRESS_CLAMP on the next frame (handles Device::Reset / video playback safely)
    g_addrModeApplied = 0;
}

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void InstallSpriteUVClampHook() {
    if (g_uvClampHookActive) return;
    if (!VerifySignatureSEH(ADDR_DRAW_IMM_SIG, kSigDrawImmCall, sizeof(kSigDrawImmCall)) ||
        !VerifySignatureSEH(ADDR_DRAW_BATCH_SIG, kSigDrawBatchCall, sizeof(kSigDrawBatchCall))) {
        LogWarn("[UIScaling] Sprite draw call signature mismatch — skipping UV edge-bleed fix.");
        return;
    }

    uint8_t* pRelImm   = reinterpret_cast<uint8_t*>(ADDR_DRAW_IMM_CALL + 1);
    uint8_t* pRelBatch = reinterpret_cast<uint8_t*>(ADDR_DRAW_BATCH_CALL + 1);
    memcpy(g_savedDrawImmRel, pRelImm, 4);
    memcpy(g_savedDrawBatchRel, pRelBatch, 4);

    DWORD oldProt1 = 0, oldProt2 = 0;
    if (!VirtualProtect(pRelImm, 4, PAGE_EXECUTE_READWRITE, &oldProt1)) return;
    if (!VirtualProtect(pRelBatch, 4, PAGE_EXECUTE_READWRITE, &oldProt2)) {
        VirtualProtect(pRelImm, 4, oldProt1, &oldProt1);
        return;
    }

    int32_t newRelImm = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedBuildSpriteVertsThunk) - (ADDR_DRAW_IMM_CALL + 5));
    int32_t newRelBatch = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedBuildSpriteVertsThunk) - (ADDR_DRAW_BATCH_CALL + 5));

    memcpy(pRelImm, &newRelImm, 4);
    memcpy(pRelBatch, &newRelBatch, 4);

    VirtualProtect(pRelBatch, 4, oldProt2, &oldProt2);
    VirtualProtect(pRelImm, 4, oldProt1, &oldProt1);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DRAW_IMM_CALL), 5);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DRAW_BATCH_CALL), 5);

    g_uvClampHookActive = true;
    LogInfo("[UIScaling] Sprite D3D8 sub-texel alignment fix installed at 0x%08X & 0x%08X.",
            static_cast<unsigned>(ADDR_DRAW_IMM_CALL), static_cast<unsigned>(ADDR_DRAW_BATCH_CALL));
}

static void RemoveSpriteUVClampHook() {
    if (!g_uvClampHookActive) return;
    uint8_t* pRelImm   = reinterpret_cast<uint8_t*>(ADDR_DRAW_IMM_CALL + 1);
    uint8_t* pRelBatch = reinterpret_cast<uint8_t*>(ADDR_DRAW_BATCH_CALL + 1);
    DWORD oldProt = 0;
    if (VirtualProtect(pRelImm, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(pRelImm, g_savedDrawImmRel, 4);
        VirtualProtect(pRelImm, 4, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DRAW_IMM_CALL), 5);
    }
    if (VirtualProtect(pRelBatch, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(pRelBatch, g_savedDrawBatchRel, 4);
        VirtualProtect(pRelBatch, 4, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DRAW_BATCH_CALL), 5);
    }
    g_uvClampHookActive = false;
}

void UIScalingInit() {
    if (g_uiScaleInit) return;
    InitializeCriticalSection(&g_uiCs);
    g_uiScaleInit = true;

    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    // Install sprite UV edge-bleed fix whenever either UI scaling or camera zoom is enabled
    if (g_config.enableUIScaling || g_config.enableCameraZoom) {
        InstallSpriteUVClampHook();
    }

    if (!g_config.enableUIScaling) {
        LogInfo("[UIScaling] Disabled by config.");
        return;
    }

    if (!VerifySignatureSEH(ADDR_UI_ONRESIZE, kSigUIOnResize, sizeof(kSigUIOnResize)) ||
        !VerifySignatureSEH(ADDR_S2UI_SIG, kSigScreenToUI, sizeof(kSigScreenToUI))) {
        LogWarn("[UIScaling] Signature mismatch for UI::OnResize or UI::ScreenToUI — skipping UI scaling hooks.");
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[UIScaling] Failed to allocate executable trampoline page.");
        return;
    }

    // 1. Build trampoline for UI::OnResize (7-byte prologue + JMP back to 0x00568A17)
    uint8_t* trampOnResize = g_execPage;
    memcpy(g_savedOnResizeBytes, reinterpret_cast<const void*>(ADDR_UI_ONRESIZE), 7);
    memcpy(trampOnResize, g_savedOnResizeBytes, 7);
    trampOnResize[7] = 0xE9;
    int32_t relBack = static_cast<int32_t>((ADDR_UI_ONRESIZE + 7) - (reinterpret_cast<uintptr_t>(trampOnResize + 7) + 5));
    memcpy(trampOnResize + 8, &relBack, 4);
    g_origUIOnResize = reinterpret_cast<PFN_UIOnResize>(trampOnResize);

    // 2. Build gameplay-branch stub for UI::ScreenToUI (reached via JZ at 0x0056FCA2)
    //    PUSH [EBP+0x0C]; PUSH [EBP+0x08]; PUSH [EBP-0x24]; CALL ScaleGameplayUICoord; JMP 0x0056FD66
    uint8_t* stubS2UI = g_execPage + 64;
    stubS2UI[0] = 0xFF; stubS2UI[1] = 0x75; stubS2UI[2] = 0x0C; // push dword ptr [ebp+0Ch] (pY)
    stubS2UI[3] = 0xFF; stubS2UI[4] = 0x75; stubS2UI[5] = 0x08; // push dword ptr [ebp+08h] (pX)
    stubS2UI[6] = 0xFF; stubS2UI[7] = 0x75; stubS2UI[8] = 0xDC; // push dword ptr [ebp-24h] (uiThis)
    stubS2UI[9] = 0xE8;                                         // call ScaleGameplayUICoord
    int32_t relCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&ScaleGameplayUICoord) - (reinterpret_cast<uintptr_t>(stubS2UI + 9) + 5));
    memcpy(stubS2UI + 10, &relCall, 4);
    stubS2UI[14] = 0xE9;                                        // jmp 0x0056FD66 (epilogue)
    int32_t relEpilogue = static_cast<int32_t>(
        ADDR_S2UI_EPILOGUE - (reinterpret_cast<uintptr_t>(stubS2UI + 14) + 5));
    memcpy(stubS2UI + 15, &relEpilogue, 4);

    // 3. Patch UI::OnResize entry (0x00568A10: JMP HookedUIOnResize + NOP NOP)
    DWORD oldProt1 = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, PAGE_EXECUTE_READWRITE, &oldProt1)) {
        LogError("[UIScaling] VirtualProtect failed on UI::OnResize.");
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pOnResize = reinterpret_cast<uint8_t*>(ADDR_UI_ONRESIZE);
    pOnResize[0] = 0xE9;
    int32_t relHook = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedUIOnResize) - (ADDR_UI_ONRESIZE + 5));
    memcpy(pOnResize + 1, &relHook, 4);
    pOnResize[5] = 0x90;
    pOnResize[6] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, oldProt1, &oldProt1);

    // 4. Patch UI::ScreenToUI gameplay JZ target (0x0056FCA2: 0F 84 <rel32 to stubS2UI>)
    memcpy(g_savedS2UIBytes, reinterpret_cast<const void*>(ADDR_S2UI_JZ), 6);
    DWORD oldProt2 = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_S2UI_JZ), 6, PAGE_EXECUTE_READWRITE, &oldProt2)) {
        // Roll back hook #1 on failure
        DWORD dummy = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, PAGE_EXECUTE_READWRITE, &dummy)) {
            memcpy(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), g_savedOnResizeBytes, 7);
            VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, dummy, &dummy);
        }
        LogError("[UIScaling] VirtualProtect failed on UI::ScreenToUI.");
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pJz = reinterpret_cast<uint8_t*>(ADDR_S2UI_JZ);
    int32_t relStub = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stubS2UI) - (ADDR_S2UI_JZ + 6));
    memcpy(pJz + 2, &relStub, 4);
    VirtualProtect(reinterpret_cast<void*>(ADDR_S2UI_JZ), 6, oldProt2, &oldProt2);

    FlushInstructionCache(GetCurrentProcess(), g_execPage, 128);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_S2UI_JZ), 6);

    g_hooksActive = true;
    if (g_config.uiScaleFixed > 0.01f) {
        LogInfo("[UIScaling] Hooks installed! Mode=Fixed (UIScale=%.2fx)", g_config.uiScaleFixed);
    } else {
        LogInfo("[UIScaling] Hooks installed! Mode=Auto (AutoTargetHeight=%upx)", g_config.uiAutoTargetHeight);
    }
}

void UIScalingShutdown() {
    if (!g_uiScaleInit) return;
    RemoveSpriteUVClampHook();
    if (g_hooksActive) {
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), g_savedOnResizeBytes, 7);
            VirtualProtect(reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_UI_ONRESIZE), 7);
        }
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_S2UI_JZ), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_S2UI_JZ), g_savedS2UIBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_S2UI_JZ), 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_S2UI_JZ), 6);
        }
        g_hooksActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    DeleteCriticalSection(&g_uiCs);
    g_uiScaleInit = false;
}

bool UIScalingIsActive() {
    return g_hooksActive;
}

UIScalingState UIScalingGetState() {
    UIScalingState st = {};
    if (!g_uiScaleInit) return st;
    EnterCriticalSection(&g_uiCs);
    st = g_uiState;
    LeaveCriticalSection(&g_uiCs);
    return st;
}
