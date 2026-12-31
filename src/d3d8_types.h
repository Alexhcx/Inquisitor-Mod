#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Official DirectX 8.1 ABI constants, structs, and vtable indices.
// Verified against DirectX 8.1 SDK (d3d8.h / d3d8types.h) and Windows SysWOW64\d3d8.dll.

static constexpr UINT D3D8_SDK_VERSION = 220;

static constexpr HRESULT D3D8_OK                     = 0x00000000L;
static constexpr HRESULT D3D8ERR_OUTOFVIDEOMEMORY    = static_cast<HRESULT>(0x8876017CL);
static constexpr HRESULT D3D8ERR_DEVICELOST          = static_cast<HRESULT>(0x88760868L);
static constexpr HRESULT D3D8ERR_DEVICENOTRESET      = static_cast<HRESULT>(0x88760869L);

static constexpr DWORD D3D8CLEAR_TARGET              = 0x00000001UL;

// D3DSWAPEFFECT enum values (DirectX 8.1)
enum D3D8SwapEffect : DWORD {
    D3D8SWAPEFFECT_DISCARD    = 1,
    D3D8SWAPEFFECT_FLIP       = 2,
    D3D8SWAPEFFECT_COPY       = 3,
    D3D8SWAPEFFECT_COPY_VSYNC = 4
};

// D3DPRESENT_INTERVAL constants (DirectX 8.1)
static constexpr UINT D3D8PRESENT_INTERVAL_DEFAULT   = 0x00000000u;
static constexpr UINT D3D8PRESENT_INTERVAL_ONE       = 0x00000001u;
static constexpr UINT D3D8PRESENT_INTERVAL_IMMEDIATE = 0x80000000u;

struct D3D8DISPLAYMODE {
    UINT  Width;
    UINT  Height;
    UINT  RefreshRate;
    DWORD Format;
};

// D3DPOOL enum values
enum D3D8Pool : DWORD {
    D3D8POOL_DEFAULT   = 0,
    D3D8POOL_MANAGED   = 1,
    D3D8POOL_SYSTEMMEM = 2,
    D3D8POOL_SCRATCH   = 3
};

// Common D3DFORMAT values for estimating texture byte footprint
enum D3D8Format : DWORD {
    D3D8FMT_R8G8B8      = 20,
    D3D8FMT_A8R8G8B8    = 21,
    D3D8FMT_X8R8G8B8    = 22,
    D3D8FMT_R5G6B5      = 23,
    D3D8FMT_X1R5G5B5    = 24,
    D3D8FMT_A1R5G5B5    = 25,
    D3D8FMT_A4R4G4B4    = 26,
    D3D8FMT_R3G3B2      = 27,
    D3D8FMT_A8          = 28,
    D3D8FMT_A8R3G3B2    = 29,
    D3D8FMT_X4R4G4B4    = 30,
    D3D8FMT_A8P8        = 40,
    D3D8FMT_P8          = 41,
    D3D8FMT_L8          = 50,
    D3D8FMT_A8L8        = 51,
    D3D8FMT_A4L4        = 52,
    D3D8FMT_DXT1        = 0x31545844, // 'DXT1'
    D3D8FMT_DXT2        = 0x32545844,
    D3D8FMT_DXT3        = 0x33545844,
    D3D8FMT_DXT4        = 0x34545844,
    D3D8FMT_DXT5        = 0x35545844
};

struct D3D8RECT {
    LONG x1;
    LONG y1;
    LONG x2;
    LONG y2;
};

struct D3D8VIEWPORT {
    DWORD X;
    DWORD Y;
    DWORD Width;
    DWORD Height;
    float MinZ;
    float MaxZ;
};

struct D3D8SURFACE_DESC {
    DWORD Format;
    DWORD Type;
    DWORD Usage;
    DWORD Pool;
    UINT  Size;
    DWORD MultiSampleType;
    UINT  Width;
    UINT  Height;
};

struct D3D8LOCKED_RECT {
    INT   Pitch;
    void* pBits;
};

static constexpr DWORD D3D8USAGE_RENDERTARGET = 0x00000001UL;
static constexpr DWORD D3D8PT_TRIANGLESTRIP   = 5u;

// Direct3D 8.1 Render States
static constexpr DWORD D3D8RS_ZENABLE          = 7u;
static constexpr DWORD D3D8RS_ZWRITEENABLE     = 14u;
static constexpr DWORD D3D8RS_ALPHATESTENABLE  = 15u;
static constexpr DWORD D3D8RS_SRCBLEND         = 19u;
static constexpr DWORD D3D8RS_DESTBLEND        = 20u;
static constexpr DWORD D3D8RS_CULLMODE         = 22u;
static constexpr DWORD D3D8RS_ALPHABLENDENABLE = 27u;
static constexpr DWORD D3D8RS_FOGENABLE        = 28u;
static constexpr DWORD D3D8RS_LIGHTING         = 137u;

// Direct3D 8.1 Texture Stage States
static constexpr DWORD D3D8TSS_COLOROP   = 1u;
static constexpr DWORD D3D8TSS_ALPHAOP   = 4u;
static constexpr DWORD D3D8TSS_ADDRESSU  = 13u;
static constexpr DWORD D3D8TSS_ADDRESSV  = 14u;
static constexpr DWORD D3D8TSS_MAGFILTER = 16u;
static constexpr DWORD D3D8TSS_MINFILTER = 17u;
static constexpr DWORD D3D8TSS_MIPFILTER = 18u;

static constexpr DWORD D3D8TOP_DISABLE   = 1u;
static constexpr DWORD D3D8TADDRESS_CLAMP = 3u;
static constexpr DWORD D3D8TEXF_NONE     = 0u;
static constexpr DWORD D3D8TEXF_POINT    = 1u;
static constexpr DWORD D3D8TEXF_LINEAR   = 2u;

struct D3D8PRESENT_PARAMETERS {
    UINT  BackBufferWidth;
    UINT  BackBufferHeight;
    DWORD BackBufferFormat;
    UINT  BackBufferCount;
    DWORD MultiSampleType;
    DWORD SwapEffect;
    HWND  hDeviceWindow;
    BOOL  Windowed;
    BOOL  EnableAutoDepthStencil;
    DWORD AutoDepthStencilFormat;
    DWORD Flags;
    UINT  FullScreen_RefreshRateInHz;
    UINT  FullScreen_PresentationInterval;
};

// Vtable slot indices
namespace D3D8VTable {
    // IUnknown
    static constexpr size_t IUnknown_QueryInterface = 0;
    static constexpr size_t IUnknown_AddRef         = 1;
    static constexpr size_t IUnknown_Release        = 2;

    // IDirect3D8
    static constexpr size_t IDirect3D8_GetAdapterDisplayMode = 8;
    static constexpr size_t IDirect3D8_GetAdapterMonitor     = 14;
    static constexpr size_t IDirect3D8_CreateDevice          = 15;

    // IDirect3DDevice8
    static constexpr size_t Device_Release                     = 2;
    static constexpr size_t Device_GetAvailableTextureMem      = 4;
    static constexpr size_t Device_ResourceManagerDiscardBytes = 5;
    static constexpr size_t Device_Reset                       = 14;
    static constexpr size_t Device_Present                     = 15;
    static constexpr size_t Device_GetBackBuffer               = 16;
    static constexpr size_t Device_CreateTexture               = 20;
    static constexpr size_t Device_CreateVertexBuffer          = 23;
    static constexpr size_t Device_CreateIndexBuffer           = 24;
    static constexpr size_t Device_CreateImageSurface          = 27;
    static constexpr size_t Device_CopyRects                   = 28;
    static constexpr size_t Device_SetRenderTarget             = 31;
    static constexpr size_t Device_GetRenderTarget             = 32;
    static constexpr size_t Device_GetDepthStencilSurface      = 33;
    static constexpr size_t Device_BeginScene                  = 34;
    static constexpr size_t Device_EndScene                    = 35;
    static constexpr size_t Device_Clear                       = 36;
    static constexpr size_t Device_SetViewport                 = 40;
    static constexpr size_t Device_GetViewport                 = 41;
    static constexpr size_t Device_SetRenderState              = 50;
    static constexpr size_t Device_GetRenderState              = 51;
    static constexpr size_t Device_GetTexture                  = 60;
    static constexpr size_t Device_SetTexture                  = 61;
    static constexpr size_t Device_GetTextureStageState        = 62;
    static constexpr size_t Device_SetTextureStageState        = 63;
    static constexpr size_t Device_DrawPrimitiveUP             = 72;
    static constexpr size_t Device_SetVertexShader             = 76;
    static constexpr size_t Device_GetVertexShader             = 77;
    static constexpr size_t Device_SetStreamSource             = 83;
    static constexpr size_t Device_GetStreamSource             = 84;
    static constexpr size_t Device_SetIndices                  = 85;
    static constexpr size_t Device_GetIndices                  = 86;
    static constexpr size_t Device_CreatePixelShader           = 87;
    static constexpr size_t Device_SetPixelShader              = 88;
    static constexpr size_t Device_GetPixelShader              = 89;
    static constexpr size_t Device_DeletePixelShader           = 90;
    static constexpr size_t Device_SetPixelShaderConstant      = 91;

    // IDirect3DTexture8
    static constexpr size_t Texture_GetLevelDesc               = 14;
    static constexpr size_t Texture_GetSurfaceLevel            = 15;
    static constexpr size_t Texture_LockRect                   = 16;
    static constexpr size_t Texture_UnlockRect                 = 17;

    // IDirect3DSurface8
    static constexpr size_t Surface_GetDesc                    = 8;
}

// Function pointer typedefs (__stdcall COM ABI)
using PFN_Direct3DCreate8 = void* (WINAPI*)(UINT SDKVersion);
using PFN_IUnknown_Release = ULONG (STDMETHODCALLTYPE*)(void* self);

using PFN_IDirect3D8_GetAdapterDisplayMode = HRESULT (STDMETHODCALLTYPE*)(
    void* self, UINT Adapter, D3D8DISPLAYMODE* pMode);
using PFN_IDirect3D8_GetAdapterMonitor = HMONITOR (STDMETHODCALLTYPE*)(
    void* self, UINT Adapter);

using PFN_IDirect3D8_CreateDevice = HRESULT (STDMETHODCALLTYPE*)(
    void* self,
    UINT Adapter,
    DWORD DeviceType,
    HWND hFocusWindow,
    DWORD BehaviorFlags,
    D3D8PRESENT_PARAMETERS* pPresentationParameters,
    void** ppReturnedDeviceInterface);

using PFN_Device_GetAvailableTextureMem = UINT (STDMETHODCALLTYPE*)(void* self);
using PFN_Device_ResourceManagerDiscardBytes = HRESULT (STDMETHODCALLTYPE*)(void* self, DWORD Bytes);
using PFN_Device_Reset = HRESULT (STDMETHODCALLTYPE*)(void* self, D3D8PRESENT_PARAMETERS* pPresentationParameters);
using PFN_Device_Present = HRESULT (STDMETHODCALLTYPE*)(
    void* self, const RECT* pSourceRect, const RECT* pDestRect, HWND hDestWindowOverride, const RGNDATA* pDirtyRegion);
using PFN_Device_GetBackBuffer = HRESULT (STDMETHODCALLTYPE*)(void* self, UINT BackBuffer, DWORD Type, void** ppBackBuffer);
using PFN_Device_CreateTexture = HRESULT (STDMETHODCALLTYPE*)(
    void* self, UINT Width, UINT Height, UINT Levels, DWORD Usage, DWORD Format, DWORD Pool, void** ppTexture);
using PFN_Device_CreateVertexBuffer = HRESULT (STDMETHODCALLTYPE*)(
    void* self, UINT Length, DWORD Usage, DWORD FVF, DWORD Pool, void** ppVertexBuffer);
using PFN_Device_CreateIndexBuffer = HRESULT (STDMETHODCALLTYPE*)(
    void* self, UINT Length, DWORD Usage, DWORD Format, DWORD Pool, void** ppIndexBuffer);
using PFN_Device_CreateImageSurface = HRESULT (STDMETHODCALLTYPE*)(
    void* self, UINT Width, UINT Height, DWORD Format, void** ppSurface);
using PFN_Device_GetRenderTarget = HRESULT (STDMETHODCALLTYPE*)(void* self, void** ppRenderTarget);
using PFN_Device_BeginScene = HRESULT (STDMETHODCALLTYPE*)(void* self);
using PFN_Device_EndScene = HRESULT (STDMETHODCALLTYPE*)(void* self);
using PFN_Device_Clear = HRESULT (STDMETHODCALLTYPE*)(
    void* self, DWORD Count, const D3D8RECT* pRects, DWORD Flags, DWORD Color, float Z, DWORD Stencil);

inline uint64_t EstimateTextureBytes(UINT width, UINT height, UINT levels, DWORD format) {
    uint64_t baseBytes = 0;
    if (format == D3D8FMT_DXT1) {
        uint64_t bw = (width + 3) / 4;
        uint64_t bh = (height + 3) / 4;
        baseBytes = bw * bh * 8;
    } else if (format == D3D8FMT_DXT2 || format == D3D8FMT_DXT3 ||
               format == D3D8FMT_DXT4 || format == D3D8FMT_DXT5) {
        uint64_t bw = (width + 3) / 4;
        uint64_t bh = (height + 3) / 4;
        baseBytes = bw * bh * 16;
    } else {
        UINT bpp = 4;
        switch (format) {
            case D3D8FMT_R8G8B8: bpp = 3; break;
            case D3D8FMT_A8R8G8B8:
            case D3D8FMT_X8R8G8B8: bpp = 4; break;
            case D3D8FMT_R5G6B5:
            case D3D8FMT_X1R5G5B5:
            case D3D8FMT_A1R5G5B5:
            case D3D8FMT_A4R4G4B4:
            case D3D8FMT_A8R3G3B2:
            case D3D8FMT_X4R4G4B4:
            case D3D8FMT_A8P8:
            case D3D8FMT_A8L8: bpp = 2; break;
            case D3D8FMT_R3G3B2:
            case D3D8FMT_A8:
            case D3D8FMT_P8:
            case D3D8FMT_L8:
            case D3D8FMT_A4L4: bpp = 1; break;
            default: bpp = 4; break;
        }
        baseBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * bpp;
    }
    if (levels == 0 || levels > 1) {
        // Approximate mipmap chain (+33%)
        baseBytes = (baseBytes * 4) / 3;
    }
    return baseBytes;
}

inline const char* D3D8PoolToString(DWORD pool) {
    switch (pool) {
        case D3D8POOL_DEFAULT:   return "DEFAULT";
        case D3D8POOL_MANAGED:   return "MANAGED";
        case D3D8POOL_SYSTEMMEM: return "SYSTEMMEM";
        case D3D8POOL_SCRATCH:   return "SCRATCH";
        default:                 return "UNKNOWN";
    }
}
