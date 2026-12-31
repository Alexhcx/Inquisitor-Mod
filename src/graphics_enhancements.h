#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstddef>

enum class GraphicsPreset : uint32_t {
    GothicRemaster = 0, // Balanced remaster (uses user INI values when selected!)
    DarkInquisitor = 1, // Deeper gothic contrast, dramatic torch/spell bloom & lantern
    CrispClassic   = 2, // Vanilla colors/brightness + clean bilinear, AA, sharpen & no ghosting
    ColdMoonlit    = 3, // Cool gothic moonlit color palette + bloom & lantern
    Count          = 4
};

struct GraphicsPresetParams {
    const char* name;
    bool  enableSharpening;
    float sharpenStrength;
    bool  enableBloom;
    bool  enableDualScaleBloom;
    float bloomThreshold;
    float bloomIntensity;
    float contrastStrength;
    float vibranceBoost;
    bool  enableVignette;
    float vignetteStrength;
    float gothicWarmTint;
    bool  enableDynamicLantern;
    float lanternStrength;
    bool  enableEdgeAA;
    float edgeAAStrength;
};

struct GraphicsStatus {
    bool     hooksInstalled;
    bool     runtimeEnabled;
    bool     shadersReady;
    bool     bilinearActive;
    bool     postProcessActive;
    bool     bloomActive;
    bool     dualScaleBloomActive;
    bool     edgeAAActive;
    bool     dynamicLanternActive;
    bool     motionBlurDisabled;
    uint32_t activePreset;
    const char* activePresetName;
    float    currentNightFactor;
    uint32_t dilatedTextureCount;
    uint32_t framesProcessed;
};

struct GraphicsShaderConstants {
    float sharpen[4];      // Composite c0: sharpen strength (0..1)
    float bloomInt[4];     // Composite c1: bloom intensity (0..1)
    float lumaWeights[4];  // Composite c2: Rec.601 luma
    float vibrance[4];     // Composite c3: saturation/vibrance delta
    float contrast[4];     // Composite c4: cubic S-curve contrast strength
    float reserved5[4];    // Composite c5: reserved
    float radialDrop[4];   // Composite c6: 0.5 * per-channel radial drop (vignette + lantern falloff)
    float centerGain[4];   // Composite c7: 0.5 * per-channel center gain (lantern + tint), w=1.0
    float brightThresh[4]; // BrightPass c1: luminance threshold
    float brightTint[4];   // BrightPass c2: warm torch/spell tint
    float edgeThresh[4];   // EdgeAA c0: squared contrast threshold
    float edgeScale[4];    // EdgeAA c1: blend strength / 8
};

// Lifecycle & D3D8 device callbacks
void GraphicsEnhancementsInit();
void GraphicsEnhancementsShutdown();
void GraphicsEnhancementsOnDeviceCreated(void* pDevice, UINT backBufW, UINT backBufH);
void GraphicsEnhancementsOnBeforeReset();
void GraphicsEnhancementsOnAfterReset(void* pDevice, UINT backBufW, UINT backBufH);
void GraphicsEnhancementsOnDeviceRelease(void* pDevice);
void GraphicsEnhancementsOnPresent(HWND gameHwnd);

// Live runtime controls (F8 toggle ON/OFF, Shift+F8 cycle preset)
bool GraphicsEnhancementsIsRuntimeEnabled();
void GraphicsEnhancementsToggleRuntime();
void GraphicsEnhancementsCyclePreset();
const char* GraphicsPresetToName(uint32_t presetIdx);
GraphicsStatus GraphicsEnhancementsGetStatus();

// Pure testable helpers (used by both runtime and unit tests)
bool GraphicsDilateAlphaEdgesA8R8G8B8(uint32_t* pixels, uint32_t width, uint32_t height, int pitchBytes);
bool GraphicsDilateAlphaEdgesA1R5G5B5(uint16_t* pixels, uint32_t width, uint32_t height, int pitchBytes);
const DWORD* GraphicsGetBrightPassShaderBytecode(size_t* outDwordCount);
const DWORD* GraphicsGetBlur5ShaderBytecode(size_t* outDwordCount);
const DWORD* GraphicsGetEdgeAAShaderBytecode(size_t* outDwordCount);
const DWORD* GraphicsGetCompositeShaderBytecode(size_t* outDwordCount);
float GraphicsComputeNightFactor(uint8_t engineDarknessByte);
GraphicsPresetParams GraphicsGetBuiltInPresetParams(uint32_t presetIdx);
GraphicsShaderConstants GraphicsComputeShaderConstants(
    float sharpenStrength,
    float bloomIntensity,
    float bloomThreshold,
    float vibranceBoost,
    float contrastStrength,
    float vignetteStrength,
    float warmTint,
    float lanternStrength,
    float nightFactor,
    float flickerDelta,
    float edgeAAStrength,
    float currentZoom);
