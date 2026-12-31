#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cmath>
#include <vector>
#include <cstring>

#include "../src/graphics_enhancements.h"
#include "../src/d3d8_types.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(bool cond, const char* msg) {
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("  [FAIL] %s\n", msg);
    }
}

static void TestDilationA8R8G8B8() {
    printf("[Test 1] Alpha-Edge RGB Dilation (A8R8G8B8)...\n");

    const uint32_t W = 5, H = 5;
    const int pitch = 28;
    std::vector<uint8_t> buf(H * pitch, 0);

    auto pxAt = [&](uint32_t x, uint32_t y) -> uint32_t& {
        return *reinterpret_cast<uint32_t*>(buf.data() + y * pitch + x * 4);
    };

    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            pxAt(x, y) = 0x00FF00FFu;

    pxAt(2, 2) = 0xFF4080C0u;
    pxAt(3, 2) = 0xFF804020u;

    bool changed = GraphicsDilateAlphaEdgesA8R8G8B8(reinterpret_cast<uint32_t*>(buf.data()), W, H, pitch);
    Check(changed, "A8R8G8B8 dilation reports modified=true");
    Check(pxAt(2, 2) == 0xFF4080C0u, "Opaque pixel (2,2) unchanged");
    Check(pxAt(3, 2) == 0xFF804020u, "Opaque pixel (3,2) unchanged");
    Check(pxAt(1, 2) == 0x004080C0u, "4-neighbor (1,2) dilated with A=0");
    Check(pxAt(2, 1) == 0x004080C0u, "4-neighbor (2,1) dilated with A=0");
    Check(pxAt(1, 1) == 0x004080C0u, "Diagonal corner (1,1) dilated with A=0");
    Check(pxAt(0, 0) == 0x00000000u, "Distant magenta cleared to 0x00000000");

    bool anyMagenta = false;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            if ((pxAt(x, y) & 0x00FFFFFFu) == 0x00FF00FFu) anyMagenta = true;
    Check(!anyMagenta, "Zero magenta RGB remains in A8R8G8B8 texture");

    std::vector<uint32_t> opaque(16, 0xFF112233u);
    Check(!GraphicsDilateAlphaEdgesA8R8G8B8(opaque.data(), 4, 4, 16), "Fully opaque A8R8G8B8 returns false");
}

static void TestDilationA1R5G5B5() {
    printf("[Test 2] Alpha-Edge RGB Dilation (A1R5G5B5 / ZCombine2)...\n");

    const uint32_t W = 4, H = 4;
    const int pitch = 12;
    std::vector<uint8_t> buf(H * pitch, 0);
    auto pxAt = [&](uint32_t x, uint32_t y) -> uint16_t& {
        return *reinterpret_cast<uint16_t*>(buf.data() + y * pitch + x * 2);
    };

    const uint16_t kTransMagenta16 = (31u << 10) | (0u << 5) | 31u; // 0x7C1F
    const uint16_t kOpaqueGold16   = 0x8000u | (28u << 10) | (20u << 5) | 4u;
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            pxAt(x, y) = kTransMagenta16;
    pxAt(2, 2) = kOpaqueGold16;

    bool changed = GraphicsDilateAlphaEdgesA1R5G5B5(reinterpret_cast<uint16_t*>(buf.data()), W, H, pitch);
    Check(changed, "A1R5G5B5 dilation reports modified=true");
    Check(pxAt(2, 2) == kOpaqueGold16, "Opaque 16-bit pixel untouched");
    Check(pxAt(1, 2) == (kOpaqueGold16 & 0x7FFFu), "Adjacent 16-bit texel copies gold RGB with A=0");
    Check(pxAt(1, 1) == (kOpaqueGold16 & 0x7FFFu), "Diagonal 16-bit texel copies gold RGB with A=0");
    Check(pxAt(0, 0) == 0x0000u, "Distant 16-bit magenta cleared to 0x0000");

    std::vector<uint16_t> opaque(16, kOpaqueGold16);
    Check(!GraphicsDilateAlphaEdgesA1R5G5B5(opaque.data(), 4, 4, 8), "Fully opaque A1R5G5B5 returns false");
}

static void TestPresetsLanternAndZoomMath() {
    printf("[Test 3] Presets, Dynamic Night/Dungeon Lantern & Zoom-Out Anti-Shimmer Math...\n");

    // Verify all 4 built-in presets
    for (uint32_t i = 0; i < static_cast<uint32_t>(GraphicsPreset::Count); ++i) {
        auto p = GraphicsGetBuiltInPresetParams(i);
        Check(p.name != nullptr && strlen(p.name) > 0, "Preset has valid display name");
        Check(strcmp(p.name, GraphicsPresetToName(i)) == 0, "Preset name matches GraphicsPresetToName");
    }

    // Night factor curve verified against FUN_004c7920 DAT_006fe704 values
    Check(GraphicsComputeNightFactor(1) == 0.0f, "Daytime darkness=1 -> nightFactor=0.0");
    Check(GraphicsComputeNightFactor(25) == 0.0f, "Daytime threshold=25 -> nightFactor=0.0");
    float outdoorNight = GraphicsComputeNightFactor(125);
    Check(outdoorNight > 0.70f && outdoorNight < 0.85f, "Outdoor night darkness=125 -> nightFactor ~0.77");
    Check(GraphicsComputeNightFactor(180) == 1.0f, "Deep dungeon darkness=180 -> nightFactor=1.0");

    // Extreme values stay strictly inside ps_1_4 [-1, +1] constant bounds
    auto cMax = GraphicsComputeShaderConstants(5.0f, 3.0f, 0.05f, 4.0f, 2.5f, 1.5f, 0.9f, 2.0f, 1.0f, 0.1f, 2.0f, 1.0f);
    Check(cMax.sharpen[0] <= 1.0f && cMax.sharpen[0] >= 0.0f, "Sharpen clamped to [0,1]");
    Check(cMax.bloomInt[0] <= 1.0f && cMax.bloomInt[0] >= 0.0f, "Bloom clamped to [0,1]");
    Check(cMax.centerGain[0] <= 1.0f && cMax.centerGain[1] <= 1.0f && cMax.centerGain[2] <= 1.0f, "centerGain (0.5x) fits ps_1_4 [0,1]");
    Check(cMax.radialDrop[0] <= 1.0f && cMax.radialDrop[1] <= 1.0f && cMax.radialDrop[2] <= 1.0f, "radialDrop (0.5x) fits ps_1_4 [0,1]");
    // Guarantee corners (d^2=2.0) never clip negative
    Check(2.0f * (cMax.centerGain[0] - 2.0f * cMax.radialDrop[0]) >= 0.23f, "Corner R gain never crushes below 0.24");
    Check(2.0f * (cMax.centerGain[2] - 2.0f * cMax.radialDrop[2]) >= 0.23f, "Corner B gain never crushes below 0.24");

    // Daytime vs Night/Dungeon lantern boost comparison
    auto cDay   = GraphicsComputeShaderConstants(0.45f, 0.35f, 0.62f, 0.16f, 0.28f, 0.18f, 0.0f, 0.34f, 0.0f, 0.0f, 0.40f, 1.50f);
    auto cNight = GraphicsComputeShaderConstants(0.45f, 0.35f, 0.62f, 0.16f, 0.28f, 0.18f, 0.0f, 0.34f, 1.0f, 0.0f, 0.40f, 1.50f);
    Check(fabsf(cDay.centerGain[0] - 0.50f) < 1e-4f, "Daytime neutral centerGain = 1.0x (0.50 stored)");
    Check(cNight.centerGain[0] > cDay.centerGain[0] + 0.15f, "Night/dungeon lantern boosts warm red center gain");
    Check(cNight.centerGain[0] > cNight.centerGain[2] + 0.10f, "Night/dungeon lantern is warmer than blue channel");

    // Zoom-out anti-shimmering adaptation (0.75x vs 1.50x)
    auto cZoomOut = GraphicsComputeShaderConstants(0.45f, 0.35f, 0.62f, 0.16f, 0.28f, 0.18f, 0.04f, 0.34f, 0.0f, 0.0f, 0.40f, 0.75f);
    Check(cZoomOut.sharpen[0] < cDay.sharpen[0] * 0.5f, "Zoom-out automatically tapers sharpening to prevent shimmer");
    Check(cZoomOut.edgeThresh[0] < cDay.edgeThresh[0] * 0.5f, "Zoom-out lowers EdgeAA threshold to suppress terrain aliasing");
    Check(cZoomOut.edgeScale[0] > cDay.edgeScale[0], "Zoom-out increases EdgeAA smoothing strength");
}

using PFN_ValidatePixelShader = HRESULT (WINAPI*)(const DWORD* pShader, const void* pCaps, BOOL bReturnErrors, char** ppErrors);
using PFN_Dev_CreatePixelShader = HRESULT (STDMETHODCALLTYPE*)(void*, const DWORD*, DWORD*);
using PFN_Dev_DeletePixelShader = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_SetPixelShader = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_SetPSConstant = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, const void*, DWORD);
using PFN_Dev_SetVertexShader = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_SetTexture = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, void*);
using PFN_Dev_SetTSS = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD, DWORD);
using PFN_Dev_SetRenderState = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD);
using PFN_Dev_SetRenderTarget = HRESULT (STDMETHODCALLTYPE*)(void*, void*, void*);
using PFN_Dev_GetRenderTarget = HRESULT (STDMETHODCALLTYPE*)(void*, void**);
using PFN_Dev_SetViewport = HRESULT (STDMETHODCALLTYPE*)(void*, const D3D8VIEWPORT*);
using PFN_Dev_DrawPrimitiveUP = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, UINT, const void*, UINT);
using PFN_Dev_CopyRects = HRESULT (STDMETHODCALLTYPE*)(void*, void*, const RECT*, UINT, void*, const POINT*);
using PFN_Tex_GetSurfaceLevel = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, void**);
using PFN_Tex_LockRect = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, D3D8LOCKED_RECT*, const RECT*, DWORD);
using PFN_Tex_UnlockRect = HRESULT (STDMETHODCALLTYPE*)(void*, UINT);
using PFN_Surf_LockRect = HRESULT (STDMETHODCALLTYPE*)(void*, D3D8LOCKED_RECT*, const RECT*, DWORD);
using PFN_Surf_UnlockRect = HRESULT (STDMETHODCALLTYPE*)(void*);

static void SafeRel(void*& p) {
    if (!p) return;
    auto fnRel = reinterpret_cast<PFN_IUnknown_Release>((*reinterpret_cast<void***>(p))[2]);
    fnRel(p);
    p = nullptr;
}

static void TestRealD3D8ShadersAndPipeline() {
    printf("[Test 4] Real Windows D3D8 ValidatePixelShader (All 4 Shaders) + Full GPU Pipeline...\n");

    wchar_t sysDir[MAX_PATH] = {0};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    wchar_t d3d8Path[MAX_PATH] = {0};
    _snwprintf_s(d3d8Path, MAX_PATH, _TRUNCATE, L"%s\\d3d8.dll", sysDir);

    HMODULE hD3D8 = LoadLibraryW(d3d8Path);
    Check(hD3D8 != nullptr, "Loaded real system d3d8.dll");
    if (!hD3D8) return;

    auto fnValidatePS = reinterpret_cast<PFN_ValidatePixelShader>(GetProcAddress(hD3D8, "ValidatePixelShader"));
    auto fnCreateD3D8 = reinterpret_cast<PFN_Direct3DCreate8>(GetProcAddress(hD3D8, "Direct3DCreate8"));
    Check(fnValidatePS != nullptr && fnCreateD3D8 != nullptr, "Resolved ValidatePixelShader & Direct3DCreate8");
    if (!fnValidatePS || !fnCreateD3D8) {
        FreeLibrary(hD3D8);
        return;
    }

    size_t n1 = 0, n2 = 0, n3 = 0, n4 = 0;
    const DWORD* ps1 = GraphicsGetBrightPassShaderBytecode(&n1);
    const DWORD* ps2 = GraphicsGetBlur5ShaderBytecode(&n2);
    const DWORD* ps3 = GraphicsGetEdgeAAShaderBytecode(&n3);
    const DWORD* ps4 = GraphicsGetCompositeShaderBytecode(&n4);
    Check(n1 > 2 && ps1[0] == 0xFFFF0104u && ps1[n1 - 1] == 0x0000FFFFu, "BrightPass bytecode valid");
    Check(n2 > 2 && ps2[0] == 0xFFFF0104u && ps2[n2 - 1] == 0x0000FFFFu, "Blur5 bytecode valid");
    Check(n3 > 2 && ps3[0] == 0xFFFF0104u && ps3[n3 - 1] == 0x0000FFFFu, "EdgeAA bytecode valid");
    Check(n4 > 2 && ps4[0] == 0xFFFF0104u && ps4[n4 - 1] == 0x0000FFFFu, "Composite bytecode valid");

    auto validateOne = [&](const DWORD* code, const char* name) {
        char* errBuf = nullptr;
        HRESULT hr = fnValidatePS(code, nullptr, TRUE, &errBuf);
        if (FAILED(hr)) {
            printf("    ValidatePixelShader(%s) FAILED hr=0x%08X: %s\n",
                   name, static_cast<unsigned>(hr), errBuf ? errBuf : "(no message)");
        }
        if (errBuf) HeapFree(GetProcessHeap(), 0, errBuf);
        Check(SUCCEEDED(hr), name);
    };

    validateOne(ps1, "ValidatePixelShader(BrightPass ps_1_4)");
    validateOne(ps2, "ValidatePixelShader(Blur5 ps_1_4)");
    validateOne(ps3, "ValidatePixelShader(EdgeAA ps_1_4)");
    validateOne(ps4, "ValidatePixelShader(Composite ps_1_4)");

    WNDCLASSA wc = {};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "InqGfxTestWnd2";
    RegisterClassA(&wc);
    HWND hWnd = CreateWindowA("InqGfxTestWnd2", "GfxTest", WS_OVERLAPPEDWINDOW, 0, 0, 256, 256, nullptr, nullptr, wc.hInstance, nullptr);

    void* pD3D8 = fnCreateD3D8(D3D8_SDK_VERSION);
    Check(pD3D8 != nullptr, "Direct3DCreate8 succeeded");
    if (pD3D8 && hWnd) {
        void** dvt = *reinterpret_cast<void***>(pD3D8);
        auto fnGetMode = reinterpret_cast<PFN_IDirect3D8_GetAdapterDisplayMode>(dvt[D3D8VTable::IDirect3D8_GetAdapterDisplayMode]);
        auto fnCreateDev = reinterpret_cast<PFN_IDirect3D8_CreateDevice>(dvt[D3D8VTable::IDirect3D8_CreateDevice]);

        D3D8DISPLAYMODE dm = {};
        fnGetMode(pD3D8, 0, &dm);

        D3D8PRESENT_PARAMETERS pp = {};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3D8SWAPEFFECT_DISCARD;
        pp.BackBufferWidth = 256;
        pp.BackBufferHeight = 256;
        pp.BackBufferFormat = dm.Format ? dm.Format : D3D8FMT_X8R8G8B8;
        pp.hDeviceWindow = hWnd;

        void* pDev = nullptr;
        HRESULT hrDev = fnCreateDev(pD3D8, 0, 1, hWnd, 0x20, &pp, &pDev);
        if (FAILED(hrDev)) hrDev = fnCreateDev(pD3D8, 0, 1, hWnd, 0x40, &pp, &pDev);
        Check(SUCCEEDED(hrDev) && pDev != nullptr, "IDirect3D8::CreateDevice(HAL) succeeded");

        if (pDev) {
            void** vt = *reinterpret_cast<void***>(pDev);
            auto fnCreatePS = reinterpret_cast<PFN_Dev_CreatePixelShader>(vt[D3D8VTable::Device_CreatePixelShader]);
            auto fnDelPS    = reinterpret_cast<PFN_Dev_DeletePixelShader>(vt[D3D8VTable::Device_DeletePixelShader]);
            auto fnSetPS    = reinterpret_cast<PFN_Dev_SetPixelShader>(vt[D3D8VTable::Device_SetPixelShader]);
            auto fnSetPSC   = reinterpret_cast<PFN_Dev_SetPSConstant>(vt[D3D8VTable::Device_SetPixelShaderConstant]);
            auto fnCreateTex = reinterpret_cast<PFN_Device_CreateTexture>(vt[D3D8VTable::Device_CreateTexture]);
            auto fnCreateSurf = reinterpret_cast<PFN_Device_CreateImageSurface>(vt[D3D8VTable::Device_CreateImageSurface]);
            auto fnBegin    = reinterpret_cast<PFN_Device_BeginScene>(vt[D3D8VTable::Device_BeginScene]);
            auto fnEnd      = reinterpret_cast<PFN_Device_EndScene>(vt[D3D8VTable::Device_EndScene]);
            auto fnSetVS    = reinterpret_cast<PFN_Dev_SetVertexShader>(vt[D3D8VTable::Device_SetVertexShader]);
            auto fnSetTex   = reinterpret_cast<PFN_Dev_SetTexture>(vt[D3D8VTable::Device_SetTexture]);
            auto fnSetTSS   = reinterpret_cast<PFN_Dev_SetTSS>(vt[D3D8VTable::Device_SetTextureStageState]);
            auto fnSetRS    = reinterpret_cast<PFN_Dev_SetRenderState>(vt[D3D8VTable::Device_SetRenderState]);
            auto fnSetRT    = reinterpret_cast<PFN_Dev_SetRenderTarget>(vt[D3D8VTable::Device_SetRenderTarget]);
            auto fnGetRT    = reinterpret_cast<PFN_Dev_GetRenderTarget>(vt[D3D8VTable::Device_GetRenderTarget]);
            auto fnSetVP    = reinterpret_cast<PFN_Dev_SetViewport>(vt[D3D8VTable::Device_SetViewport]);
            auto fnDrawUP   = reinterpret_cast<PFN_Dev_DrawPrimitiveUP>(vt[D3D8VTable::Device_DrawPrimitiveUP]);
            auto fnCopyRects = reinterpret_cast<PFN_Dev_CopyRects>(vt[D3D8VTable::Device_CopyRects]);

            DWORD hBright = 0, hBlur = 0, hEdgeAA = 0, hComp = 0;
            Check(SUCCEEDED(fnCreatePS(pDev, ps1, &hBright)) && hBright != 0, "GPU CreatePixelShader(BrightPass) OK");
            Check(SUCCEEDED(fnCreatePS(pDev, ps2, &hBlur))   && hBlur   != 0, "GPU CreatePixelShader(Blur5) OK");
            Check(SUCCEEDED(fnCreatePS(pDev, ps3, &hEdgeAA)) && hEdgeAA != 0, "GPU CreatePixelShader(EdgeAA) OK");
            Check(SUCCEEDED(fnCreatePS(pDev, ps4, &hComp))   && hComp   != 0, "GPU CreatePixelShader(Composite) OK");

            void* pSrcTex = nullptr;
            void* pAATex = nullptr;
            void* pBloomA = nullptr;
            void* pBloomB = nullptr;
            void* pSmallA = nullptr;
            void* pSmallB = nullptr;
            void* pReadSurf = nullptr;
            fnCreateTex(pDev, 256, 256, 1, 0, D3D8FMT_A8R8G8B8, D3D8POOL_MANAGED, &pSrcTex);
            fnCreateTex(pDev, 256, 256, 1, D3D8USAGE_RENDERTARGET, pp.BackBufferFormat, D3D8POOL_DEFAULT, &pAATex);
            fnCreateTex(pDev, 64,  64,  1, D3D8USAGE_RENDERTARGET, pp.BackBufferFormat, D3D8POOL_DEFAULT, &pBloomA);
            fnCreateTex(pDev, 64,  64,  1, D3D8USAGE_RENDERTARGET, pp.BackBufferFormat, D3D8POOL_DEFAULT, &pBloomB);
            fnCreateTex(pDev, 32,  32,  1, D3D8USAGE_RENDERTARGET, pp.BackBufferFormat, D3D8POOL_DEFAULT, &pSmallA);
            fnCreateTex(pDev, 32,  32,  1, D3D8USAGE_RENDERTARGET, pp.BackBufferFormat, D3D8POOL_DEFAULT, &pSmallB);
            fnCreateSurf(pDev, 256, 256, pp.BackBufferFormat, &pReadSurf);
            Check(pSrcTex && pAATex && pBloomA && pBloomB && pSmallA && pSmallB && pReadSurf, "Created full Phase 15B GPU render targets");

            if (pSrcTex && pAATex && pBloomA && pBloomB && pSmallA && pSmallB && pReadSurf && hBright && hBlur && hEdgeAA && hComp) {
                // Fill synthetic dungeon scene: dark neutral gray (90,90,90) + single-pixel bright spike at (40,40) to test EdgeAA + torch at (180,128)
                void** tvt = *reinterpret_cast<void***>(pSrcTex);
                D3D8LOCKED_RECT lr = {};
                if (SUCCEEDED(reinterpret_cast<PFN_Tex_LockRect>(tvt[D3D8VTable::Texture_LockRect])(pSrcTex, 0, &lr, nullptr, 0))) {
                    for (int y = 0; y < 256; ++y) {
                        uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(lr.pBits) + y * lr.Pitch);
                        for (int x = 0; x < 256; ++x) {
                            bool torch = (x >= 172 && x < 188 && y >= 120 && y < 136);
                            bool spike = (x == 40 && y == 40);
                            row[x] = torch ? 0xFFFFDCA0u : (spike ? 0xFFFFFFFFu : 0xFF5A5A5Au);
                        }
                    }
                    reinterpret_cast<PFN_Tex_UnlockRect>(tvt[D3D8VTable::Texture_UnlockRect])(pSrcTex, 0);
                }

                void *pBB = nullptr, *pSurfAA = nullptr, *pSurfA = nullptr, *pSurfB = nullptr, *pSA = nullptr, *pSB = nullptr;
                fnGetRT(pDev, &pBB);
                auto getSurf = [](void* tex, void** out) {
                    reinterpret_cast<PFN_Tex_GetSurfaceLevel>((*reinterpret_cast<void***>(tex))[D3D8VTable::Texture_GetSurfaceLevel])(tex, 0, out);
                };
                getSurf(pAATex,  &pSurfAA);
                getSurf(pBloomA, &pSurfA);
                getSurf(pBloomB, &pSurfB);
                getSurf(pSmallA, &pSA);
                getSurf(pSmallB, &pSB);

                // Night/dungeon constants with Dynamic Lantern ON (nightFactor = 1.0)!
                auto sc = GraphicsComputeShaderConstants(0.45f, 0.45f, 0.58f, 0.16f, 0.28f, 0.18f, 0.04f, 0.40f, 1.0f, 0.0f, 0.50f, 1.50f);
                const float dx = 1.0f / 256.0f;
                struct V4 { float x,y,z,rhw, u0,v0,u1,v1,u2,v2,u3,v3; };
                struct V5 { float x,y,z,rhw, u0,v0,u1,v1,u2,v2,u3,v3,u4,v4; };
                struct V6 { float x,y,z,rhw, u0,v0,u1,v1,u2,v2,u3,v3,u4,v4,u5,v5,w5; };

                fnBegin(pDev);
                fnSetRS(pDev, D3D8RS_ZENABLE, 0);
                fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 0);
                fnSetRS(pDev, D3D8RS_ALPHATESTENABLE, 0);
                fnSetRS(pDev, D3D8RS_CULLMODE, 1);
                fnSetRS(pDev, D3D8RS_LIGHTING, 0);

                // Pass 0: EdgeAA (pSrcTex -> pAATex)
                D3D8VIEWPORT fvp = {0, 0, 256, 256, 0.0f, 1.0f};
                static const float kA1[4] = {0,0,0,1};
                fnSetRT(pDev, pSurfAA, nullptr);
                fnSetVP(pDev, &fvp);
                fnSetPS(pDev, hEdgeAA);
                fnSetPSC(pDev, 0, sc.edgeThresh, 1);
                fnSetPSC(pDev, 1, sc.edgeScale, 1);
                fnSetPSC(pDev, 2, kA1, 1);
                for (DWORD s = 0; s < 5; ++s) {
                    fnSetTex(pDev, s, pSrcTex);
                    fnSetTSS(pDev, s, D3D8TSS_MINFILTER, D3D8TEXF_POINT);
                    fnSetTSS(pDev, s, D3D8TSS_MAGFILTER, D3D8TEXF_POINT);
                    fnSetTSS(pDev, s, D3D8TSS_ADDRESSU, D3D8TADDRESS_CLAMP);
                    fnSetTSS(pDev, s, D3D8TSS_ADDRESSV, D3D8TADDRESS_CLAMP);
                }
                const V5 qAA[4] = {
                    {-0.5f,-0.5f,0,1, 0,0, -dx,0, dx,0, 0,-dx, 0,dx},
                    {255.5f,-0.5f,0,1, 1,0, 1-dx,0, 1+dx,0, 1,-dx, 1,dx},
                    {-0.5f,255.5f,0,1, 0,1, -dx,1, dx,1, 0,1-dx, 0,1+dx},
                    {255.5f,255.5f,0,1, 1,1, 1-dx,1, 1+dx,1, 1,1-dx, 1,1+dx}
                };
                fnSetVS(pDev, 0x504u);
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qAA, sizeof(V5));

                // Verify EdgeAA softened the isolated 1px staircase spike at (40,40) while leaving flat gray (60,60) identical!
                fnEnd(pDev);
                fnCopyRects(pDev, pSurfAA, nullptr, 0, pReadSurf, nullptr);
                {
                    void** svt = *reinterpret_cast<void***>(pReadSurf);
                    D3D8LOCKED_RECT slr = {};
                    if (SUCCEEDED(reinterpret_cast<PFN_Surf_LockRect>(svt[9])(pReadSurf, &slr, nullptr, 0))) {
                        auto rAt = [&](int x, int y) -> int {
                            return static_cast<int>((reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(slr.pBits) + y * slr.Pitch)[x] >> 16) & 0xFFu);
                        };
                        int spikeR = rAt(40, 40);
                        int flatR  = rAt(60, 60);
                        printf("    EdgeAA readback: 1pxSpike=%d (was 255), FlatStone=%d (was 90)\n", spikeR, flatR);
                        Check(spikeR < 200 && spikeR > 80, "EdgeAA smoothly anti-aliases 1px jagged staircase spike");
                        Check(flatR == 90, "EdgeAA leaves smooth interior textures 100% untouched");
                        reinterpret_cast<PFN_Surf_UnlockRect>(svt[10])(pReadSurf);
                    }
                }

                // Passes 1..5: Dual-Scale Bloom + Final Composite with Dynamic Night Lantern!
                fnBegin(pDev);
                D3D8VIEWPORT bvp = {0, 0, 64, 64, 0.0f, 1.0f};
                D3D8VIEWPORT svp = {0, 0, 32, 32, 0.0f, 1.0f};
                static const float kC0[4] = {0.0625f,0.0625f,0.0625f,0.0625f};
                static const float kC1[4] = {0.25f,0.25f,0.25f,0.25f};
                static const float kC2[4] = {0.375f,0.375f,0.375f,1.0f};

                fnSetRT(pDev, pSurfA, nullptr);
                fnSetVP(pDev, &bvp);
                fnSetPS(pDev, hBright);
                fnSetPSC(pDev, 0, sc.lumaWeights, 1);
                fnSetPSC(pDev, 1, sc.brightThresh, 1);
                fnSetPSC(pDev, 2, sc.brightTint, 1);
                for (DWORD s = 0; s < 4; ++s) {
                    fnSetTex(pDev, s, pAATex);
                    fnSetTSS(pDev, s, D3D8TSS_MINFILTER, D3D8TEXF_LINEAR);
                    fnSetTSS(pDev, s, D3D8TSS_MAGFILTER, D3D8TEXF_LINEAR);
                }
                const V4 qB[4] = {
                    {-0.5f,-0.5f,0,1, -dx,-dx, dx,-dx, -dx,dx, dx,dx},
                    {63.5f,-0.5f,0,1, 1-dx,-dx, 1+dx,-dx, 1-dx,dx, 1+dx,dx},
                    {-0.5f,63.5f,0,1, -dx,1-dx, dx,1-dx, -dx,1+dx, dx,1+dx},
                    {63.5f,63.5f,0,1, 1-dx,1-dx, 1+dx,1-dx, 1-dx,1+dx, 1+dx,1+dx}
                };
                fnSetVS(pDev, 0x404u);
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qB, sizeof(V4));

                // 1/4 H+V blur
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pSurfB, nullptr);
                fnSetPS(pDev, hBlur);
                fnSetPSC(pDev, 0, kC0, 1); fnSetPSC(pDev, 1, kC1, 1); fnSetPSC(pDev, 2, kC2, 1);
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, pBloomA);
                const float b1 = 1.25f / 64.0f, b2 = 2.5f / 64.0f;
                const V5 qH[4] = {
                    {-0.5f,-0.5f,0,1, -b2,0, -b1,0, 0,0, b1,0, b2,0},
                    {63.5f,-0.5f,0,1, 1-b2,0, 1-b1,0, 1,0, 1+b1,0, 1+b2,0},
                    {-0.5f,63.5f,0,1, -b2,1, -b1,1, 0,1, b1,1, b2,1},
                    {63.5f,63.5f,0,1, 1-b2,1, 1-b1,1, 1,1, 1+b1,1, 1+b2,1}
                };
                fnSetVS(pDev, 0x504u);
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qH, sizeof(V5));

                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pSurfA, nullptr);
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, pBloomB);
                const V5 qV[4] = {
                    {-0.5f,-0.5f,0,1, 0,-b2, 0,-b1, 0,0, 0,b1, 0,b2},
                    {63.5f,-0.5f,0,1, 1,-b2, 1,-b1, 1,0, 1,b1, 1,b2},
                    {-0.5f,63.5f,0,1, 0,1-b2, 0,1-b1, 0,1, 0,1+b1, 0,1+b2},
                    {63.5f,63.5f,0,1, 1,1-b2, 1,1-b1, 1,1, 1,1+b1, 1,1+b2}
                };
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qV, sizeof(V5));

                // 1/8 wide halo + hardware ONE+ONE additive merge onto pBloomA
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pSB, nullptr); fnSetVP(pDev, &svp);
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, pBloomA);
                const float s1 = 1.4f / 32.0f, s2 = 2.8f / 32.0f;
                const V5 qWH[4] = {
                    {-0.5f,-0.5f,0,1, -s2,0, -s1,0, 0,0, s1,0, s2,0},
                    {31.5f,-0.5f,0,1, 1-s2,0, 1-s1,0, 1,0, 1+s1,0, 1+s2,0},
                    {-0.5f,31.5f,0,1, -s2,1, -s1,1, 0,1, s1,1, s2,1},
                    {31.5f,31.5f,0,1, 1-s2,1, 1-s1,1, 1,1, 1+s1,1, 1+s2,1}
                };
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qWH, sizeof(V5));

                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pSA, nullptr);
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, pSmallB);
                const V5 qWV[4] = {
                    {-0.5f,-0.5f,0,1, 0,-s2, 0,-s1, 0,0, 0,s1, 0,s2},
                    {31.5f,-0.5f,0,1, 1,-s2, 1,-s1, 1,0, 1,s1, 1,s2},
                    {-0.5f,31.5f,0,1, 0,1-s2, 0,1-s1, 0,1, 0,1+s1, 0,1+s2},
                    {31.5f,31.5f,0,1, 1,1-s2, 1,1-s1, 1,1, 1,1+s1, 1,1+s2}
                };
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qWV, sizeof(V5));

                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pSurfA, nullptr); fnSetVP(pDev, &bvp);
                fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 1);
                fnSetRS(pDev, D3D8RS_SRCBLEND, 2);
                fnSetRS(pDev, D3D8RS_DESTBLEND, 2);
                for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, pSmallA);
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qH, sizeof(V5));
                fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 0);

                // Final Composite onto BackBuffer
                for (DWORD s = 0; s < 6; ++s) fnSetTex(pDev, s, nullptr);
                fnSetRT(pDev, pBB, nullptr); fnSetVP(pDev, &fvp);
                fnSetPS(pDev, hComp);
                fnSetPSC(pDev, 0, sc.sharpen, 1);
                fnSetPSC(pDev, 1, sc.bloomInt, 1);
                fnSetPSC(pDev, 2, sc.lumaWeights, 1);
                fnSetPSC(pDev, 3, sc.vibrance, 1);
                fnSetPSC(pDev, 4, sc.contrast, 1);
                fnSetPSC(pDev, 6, sc.radialDrop, 1);
                fnSetPSC(pDev, 7, sc.centerGain, 1);
                for (DWORD s = 0; s < 5; ++s) {
                    fnSetTex(pDev, s, pAATex);
                    fnSetTSS(pDev, s, D3D8TSS_MINFILTER, D3D8TEXF_POINT);
                    fnSetTSS(pDev, s, D3D8TSS_MAGFILTER, D3D8TEXF_POINT);
                }
                fnSetTex(pDev, 5, pBloomA);
                fnSetTSS(pDev, 5, D3D8TSS_MINFILTER, D3D8TEXF_LINEAR);
                fnSetTSS(pDev, 5, D3D8TSS_MAGFILTER, D3D8TEXF_LINEAR);
                const V6 qC[4] = {
                    {-0.5f,-0.5f,0,1, 0,0, -dx,0, dx,0, 0,-dx, 0,dx, 0,0,0.5f},
                    {255.5f,-0.5f,0,1, 1,0, 1-dx,0, 1+dx,0, 1,-dx, 1,dx, 1,0,0.5f},
                    {-0.5f,255.5f,0,1, 0,1, -dx,1, dx,1, 0,1-dx, 0,1+dx, 0,1,0.5f},
                    {255.5f,255.5f,0,1, 1,1, 1-dx,1, 1+dx,1, 1,1-dx, 1,1+dx, 1,1,0.5f}
                };
                fnSetVS(pDev, 0x04000604u);
                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qC, sizeof(V6));
                fnEnd(pDev);

                // Read back final BackBuffer and verify Night Lantern + Dual-Scale Bloom + Split-Tone Vignette!
                HRESULT hrCopy = fnCopyRects(pDev, pBB, nullptr, 0, pReadSurf, nullptr);
                Check(SUCCEEDED(hrCopy), "GPU CopyRects final BackBuffer readback succeeded");
                if (SUCCEEDED(hrCopy)) {
                    void** svt = *reinterpret_cast<void***>(pReadSurf);
                    D3D8LOCKED_RECT slr = {};
                    if (SUCCEEDED(reinterpret_cast<PFN_Surf_LockRect>(svt[9])(pReadSurf, &slr, nullptr, 0))) {
                        auto pxAt = [&](int x, int y) -> uint32_t {
                            return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(slr.pBits) + y * slr.Pitch)[x];
                        };
                        uint32_t cHero   = pxAt(128, 128); // hero center (lit by warm dynamic lantern!)
                        uint32_t cCorner = pxAt(4, 4);     // screen corner (cool dark shadows!)
                        uint32_t cWideHalo = pxAt(160, 128); // 12px away from torch (receives wide 1/8 bloom halo!)
                        uint32_t cFarBg    = pxAt(96, 128);  // symmetric distance from center, far from torch
                        int heroR = (cHero >> 16) & 0xFF, heroB = cHero & 0xFF;
                        int cornerR = (cCorner >> 16) & 0xFF;
                        int wideR = (cWideHalo >> 16) & 0xFF, farR = (cFarBg >> 16) & 0xFF;
                        printf("    Night GPU readback: HeroCenter=(R:%d,B:%d), CornerR=%d, WideBloomHaloR=%d vs SymBgR=%d\n",
                               heroR, heroB, cornerR, wideR, farR);
                        Check(heroR > cornerR + 40, "Dynamic lantern brightly illuminates hero center vs dark dungeon corners");
                        Check(heroR > heroB + 15, "Dynamic lantern casts warm golden-amber hue at hero center");
                        Check(wideR > farR + 6, "Dual-scale bloom casts wide atmospheric halo 12px out from torch");
                        reinterpret_cast<PFN_Surf_UnlockRect>(svt[10])(pReadSurf);
                    }
                }

                SafeRel(pSB); SafeRel(pSA); SafeRel(pSurfB); SafeRel(pSurfA); SafeRel(pSurfAA); SafeRel(pBB);
            }

            if (hBright) fnDelPS(pDev, hBright);
            if (hBlur)   fnDelPS(pDev, hBlur);
            if (hEdgeAA) fnDelPS(pDev, hEdgeAA);
            if (hComp)   fnDelPS(pDev, hComp);
            SafeRel(pReadSurf);
            SafeRel(pSmallB); SafeRel(pSmallA);
            SafeRel(pBloomB); SafeRel(pBloomA);
            SafeRel(pAATex);  SafeRel(pSrcTex);
            SafeRel(pDev);
        }
        SafeRel(pD3D8);
    }
    if (hWnd) DestroyWindow(hWnd);
    FreeLibrary(hD3D8);
}

int main() {
    printf("=== Inquisitor Native D3D8 Graphics Remaster (Phase 15B) Tests ===\n");
    TestDilationA8R8G8B8();
    TestDilationA1R5G5B5();
    TestPresetsLanternAndZoomMath();
    TestRealD3D8ShadersAndPipeline();

    printf("\nResult: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
