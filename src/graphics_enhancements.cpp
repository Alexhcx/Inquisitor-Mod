#include "graphics_enhancements.h"
#ifndef GRAPHICS_UNIT_TEST
#include "config.h"
#include "logger.h"
#include "d3d8_types.h"
#include "memory_guard.h"
#include "camera_zoom.h"
#else
#include "d3d8_types.h"
#endif

#include <cmath>
#include <cstring>
#include <cstdio>
#include <algorithm>

// ============================================================================
// Direct3D 8.1 ps_1_4 Pixel Shader Binary Token Helpers
// ============================================================================
static constexpr DWORD PS_VER_1_4     = 0xFFFF0104u;
static constexpr DWORD PS_END_TOKEN   = 0x0000FFFFu;

// Opcodes (DirectX 8.1 d3d8types.h D3DSHADER_INSTRUCTION_OPCODE_TYPE)
static constexpr DWORD OP_MOV         = 1u;
static constexpr DWORD OP_ADD         = 2u;
static constexpr DWORD OP_SUB         = 3u;
static constexpr DWORD OP_MAD         = 4u;
static constexpr DWORD OP_MUL         = 5u;
static constexpr DWORD OP_DP3         = 8u;
static constexpr DWORD OP_LRP         = 18u;        // lrp dst, src0, src1, src2
static constexpr DWORD OP_TEXCOORD    = 64u;        // texcrd in ps_1_4
static constexpr DWORD OP_TEX         = 66u;        // texld in ps_1_4
static constexpr DWORD OP_PHASE       = 0x0000FFFDu;
static constexpr DWORD OP_COISSUE     = 0x40000000u;

// Register types (bits 28..30)
static constexpr DWORD REG_TEMP       = 0u << 28;   // r0..r5
static constexpr DWORD REG_CONST      = 2u << 28;   // c0..c7
static constexpr DWORD REG_TEXTURE    = 3u << 28;   // t0..t5

// Write masks (bits 16..19)
static constexpr DWORD WM_RGB         = 0x00070000u;
static constexpr DWORD WM_A           = 0x00080000u;
static constexpr DWORD WM_RGBA        = 0x000F0000u;

// Destination modifiers & shifts
static constexpr DWORD DST_SAT        = 0x00100000u;
static constexpr DWORD DST_X2         = 0x01000000u;
static constexpr DWORD DST_X4         = 0x02000000u;
static constexpr DWORD DST_X8         = 0x03000000u;
static constexpr DWORD DST_D2         = 0x0F000000u;
static constexpr DWORD DST_D4         = 0x0E000000u;

// Source swizzles (bits 16..23)
static constexpr DWORD SW_NONE        = 0x00E40000u; // .xyzw
static constexpr DWORD SW_AAAA        = 0x00FF0000u; // .wwww

// Source modifiers (bits 24..27)
static constexpr DWORD SRC_NONE       = 0x00000000u;
static constexpr DWORD SRC_NEG        = 0x01000000u; // -x
static constexpr DWORD SRC_BX2        = 0x04000000u; // 2*x - 1
static constexpr DWORD SRC_COMP       = 0x06000000u; // 1 - x

static constexpr DWORD PsDst(DWORD regType, DWORD regNum, DWORD mask, DWORD mod = 0u, DWORD shift = 0u) {
    return 0x80000000u | regType | (regNum & 0x7FFu) | mask | mod | shift;
}

static constexpr DWORD PsSrc(DWORD regType, DWORD regNum, DWORD swizzle = SW_NONE, DWORD mod = SRC_NONE) {
    return 0x80000000u | regType | (regNum & 0x7FFu) | swizzle | mod;
}

// ----------------------------------------------------------------------------
// Shader 1: Bloom Bright-Extract + 4-Tap Box Downsample (ps_1_4)
// ----------------------------------------------------------------------------
static const DWORD kPsBrightPass[] = {
    PS_VER_1_4,
    OP_TEX, PsDst(REG_TEMP, 0, WM_RGBA), PsSrc(REG_TEXTURE, 0),
    OP_TEX, PsDst(REG_TEMP, 1, WM_RGBA), PsSrc(REG_TEXTURE, 1),
    OP_TEX, PsDst(REG_TEMP, 2, WM_RGBA), PsSrc(REG_TEXTURE, 2),
    OP_TEX, PsDst(REG_TEMP, 3, WM_RGBA), PsSrc(REG_TEXTURE, 3),

    OP_ADD, PsDst(REG_TEMP, 0, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 1),
    OP_ADD, PsDst(REG_TEMP, 2, WM_RGB), PsSrc(REG_TEMP, 2), PsSrc(REG_TEMP, 3),
    OP_ADD, PsDst(REG_TEMP, 0, WM_RGB, 0u, DST_D4), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 2),
    OP_DP3, PsDst(REG_TEMP, 1, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_CONST, 0),
    OP_SUB, PsDst(REG_TEMP, 1, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 1), PsSrc(REG_CONST, 1),
    OP_MUL, PsDst(REG_TEMP, 1, WM_RGB, DST_SAT, DST_X4), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 1),
    OP_MUL, PsDst(REG_TEMP, 0, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 1),
    OP_MUL, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 0), PsSrc(REG_CONST, 2),
    OP_MOV | OP_COISSUE, PsDst(REG_TEMP, 0, WM_A), PsSrc(REG_CONST, 2, SW_AAAA),
    PS_END_TOKEN
};

// ----------------------------------------------------------------------------
// Shader 2: Separable 5-Tap Gaussian Blur (ps_1_4)
//   Reused for 1/4 tight H/V blur, 1/8 wide H/V blur, and weighted additive merge!
// ----------------------------------------------------------------------------
static const DWORD kPsBlur5[] = {
    PS_VER_1_4,
    OP_TEX, PsDst(REG_TEMP, 0, WM_RGBA), PsSrc(REG_TEXTURE, 0),
    OP_TEX, PsDst(REG_TEMP, 1, WM_RGBA), PsSrc(REG_TEXTURE, 1),
    OP_TEX, PsDst(REG_TEMP, 2, WM_RGBA), PsSrc(REG_TEXTURE, 2),
    OP_TEX, PsDst(REG_TEMP, 3, WM_RGBA), PsSrc(REG_TEXTURE, 3),
    OP_TEX, PsDst(REG_TEMP, 4, WM_RGBA), PsSrc(REG_TEXTURE, 4),

    OP_ADD, PsDst(REG_TEMP, 0, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 4),
    OP_ADD, PsDst(REG_TEMP, 1, WM_RGB), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 3),
    OP_MUL, PsDst(REG_TEMP, 0, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_CONST, 0),
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB), PsSrc(REG_TEMP, 1), PsSrc(REG_CONST, 1), PsSrc(REG_TEMP, 0),
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 2), PsSrc(REG_CONST, 2), PsSrc(REG_TEMP, 0),
    OP_MOV | OP_COISSUE, PsDst(REG_TEMP, 0, WM_A), PsSrc(REG_CONST, 2, SW_AAAA),
    PS_END_TOKEN
};

// ----------------------------------------------------------------------------
// Shader 3: Edge-Aware Silhouette Anti-Aliasing & Zoom-Out Anti-Shimmer (ps_1_4)
//   Inputs:  t0..t4 = center, left, right, up, down on world texture (stages 0..4)
//   Consts:  c0 = edgeThresh (squared color diff; ignores fine interior texture grain!)
//            c1 = aaScale (blend factor / 8; increases automatically when zoomed out < 1.0x)
//            c2 = (0, 0, 0, 1.0)
//   Math:    avg4 = (L + R + U + D) / 4
//            diff2 = dot(C - avg4, C - avg4)
//            weight = sat(8 * max(0, diff2 - c0) * c1)
//            out.rgb = lerp(C, avg4, weight), out.a = 1.0
// ----------------------------------------------------------------------------
static const DWORD kPsEdgeAA[] = {
    PS_VER_1_4,
    OP_TEX, PsDst(REG_TEMP, 0, WM_RGBA), PsSrc(REG_TEXTURE, 0),
    OP_TEX, PsDst(REG_TEMP, 1, WM_RGBA), PsSrc(REG_TEXTURE, 1),
    OP_TEX, PsDst(REG_TEMP, 2, WM_RGBA), PsSrc(REG_TEXTURE, 2),
    OP_TEX, PsDst(REG_TEMP, 3, WM_RGBA), PsSrc(REG_TEXTURE, 3),
    OP_TEX, PsDst(REG_TEMP, 4, WM_RGBA), PsSrc(REG_TEXTURE, 4),

    OP_ADD, PsDst(REG_TEMP, 1, WM_RGB, 0u, DST_D2), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 2),
    OP_ADD, PsDst(REG_TEMP, 3, WM_RGB, 0u, DST_D2), PsSrc(REG_TEMP, 3), PsSrc(REG_TEMP, 4),
    OP_ADD, PsDst(REG_TEMP, 2, WM_RGB, 0u, DST_D2), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 3),
    OP_SUB, PsDst(REG_TEMP, 4, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 2),
    OP_DP3, PsDst(REG_TEMP, 4, WM_RGB), PsSrc(REG_TEMP, 4), PsSrc(REG_TEMP, 4),
    OP_SUB, PsDst(REG_TEMP, 4, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 4), PsSrc(REG_CONST, 0),
    OP_MUL, PsDst(REG_TEMP, 4, WM_RGB, DST_SAT, DST_X8), PsSrc(REG_TEMP, 4), PsSrc(REG_CONST, 1),
    OP_LRP, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 4), PsSrc(REG_TEMP, 2), PsSrc(REG_TEMP, 0),
    OP_MOV | OP_COISSUE, PsDst(REG_TEMP, 0, WM_A), PsSrc(REG_CONST, 2, SW_AAAA),
    PS_END_TOKEN
};

// ----------------------------------------------------------------------------
// Shader 4: Gothic Remaster Master Composite (ps_1_4, 2-phase single pass)
//   Phase 1 (6 texld + 8 ALU):
//     5-tap adaptive sharpening + dual-scale bloom add + Rec.601 luma & chroma
//   Phase 2 (1 texcrd + 7 ALU + co-issued alpha):
//     Vibrance + cubic S-curve contrast + Dynamic Night/Dungeon Lantern & Split-Tone Vignette!
//     Note: mad_x2 allows centerGain = 2*c7 up to 2.0x (warm golden lantern at hero!)
//           while per-channel radialDrop = 2*c6 smoothly fades to cool dark gothic edges.
// ----------------------------------------------------------------------------
static const DWORD kPsComposite[] = {
    PS_VER_1_4,
    // --- Phase 1 ---
    OP_TEX, PsDst(REG_TEMP, 0, WM_RGBA), PsSrc(REG_TEXTURE, 0),
    OP_TEX, PsDst(REG_TEMP, 1, WM_RGBA), PsSrc(REG_TEXTURE, 1),
    OP_TEX, PsDst(REG_TEMP, 2, WM_RGBA), PsSrc(REG_TEXTURE, 2),
    OP_TEX, PsDst(REG_TEMP, 3, WM_RGBA), PsSrc(REG_TEXTURE, 3),
    OP_TEX, PsDst(REG_TEMP, 4, WM_RGBA), PsSrc(REG_TEXTURE, 4),
    OP_TEX, PsDst(REG_TEMP, 5, WM_RGBA), PsSrc(REG_TEXTURE, 5),

    OP_ADD, PsDst(REG_TEMP, 1, WM_RGB), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 2),
    OP_ADD, PsDst(REG_TEMP, 3, WM_RGB), PsSrc(REG_TEMP, 3), PsSrc(REG_TEMP, 4),
    OP_ADD, PsDst(REG_TEMP, 1, WM_RGB, 0u, DST_D4), PsSrc(REG_TEMP, 1), PsSrc(REG_TEMP, 3),
    OP_SUB, PsDst(REG_TEMP, 2, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 1),
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 2), PsSrc(REG_CONST, 0), PsSrc(REG_TEMP, 0),
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 5), PsSrc(REG_CONST, 1), PsSrc(REG_TEMP, 0),
    OP_DP3, PsDst(REG_TEMP, 1, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_CONST, 2),
    OP_SUB, PsDst(REG_TEMP, 2, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 1),

    OP_PHASE,
    // --- Phase 2 ---
    OP_TEXCOORD, PsDst(REG_TEMP, 4, WM_RGB), PsSrc(REG_TEXTURE, 5),

    // Vibrance boost: r0 = sat(r0 + chroma * c3)
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 2), PsSrc(REG_CONST, 3), PsSrc(REG_TEMP, 0),
    // Cubic S-curve contrast: r3 = 2 * x * (1 - x) * (2x - 1); r0 = sat(r0 + r3 * c4)
    OP_MUL, PsDst(REG_TEMP, 3, WM_RGB), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 0, SW_NONE, SRC_COMP),
    OP_MUL, PsDst(REG_TEMP, 3, WM_RGB, 0u, DST_X2), PsSrc(REG_TEMP, 3), PsSrc(REG_TEMP, 0, SW_NONE, SRC_BX2),
    OP_MAD, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 3), PsSrc(REG_CONST, 4), PsSrc(REG_TEMP, 0),
    // Dynamic Night/Dungeon Lantern + Radial Split-Tone Vignette:
    //   d^2 = (2u - 1)^2 + (2v - 1)^2 in [0, 2]
    //   gain = 2 * (c7 - d^2 * c6) in [0.25, 1.85]
    OP_DP3, PsDst(REG_TEMP, 4, WM_RGB), PsSrc(REG_TEMP, 4, SW_NONE, SRC_BX2), PsSrc(REG_TEMP, 4, SW_NONE, SRC_BX2),
    OP_MAD, PsDst(REG_TEMP, 4, WM_RGB, 0u, DST_X2), PsSrc(REG_TEMP, 4, SW_NONE, SRC_NEG), PsSrc(REG_CONST, 6), PsSrc(REG_CONST, 7),
    OP_MUL, PsDst(REG_TEMP, 0, WM_RGB, DST_SAT), PsSrc(REG_TEMP, 0), PsSrc(REG_TEMP, 4),
    OP_MOV | OP_COISSUE, PsDst(REG_TEMP, 0, WM_A), PsSrc(REG_CONST, 7, SW_AAAA),
    PS_END_TOKEN
};

const DWORD* GraphicsGetBrightPassShaderBytecode(size_t* outDwordCount) {
    if (outDwordCount) *outDwordCount = sizeof(kPsBrightPass) / sizeof(kPsBrightPass[0]);
    return kPsBrightPass;
}

const DWORD* GraphicsGetBlur5ShaderBytecode(size_t* outDwordCount) {
    if (outDwordCount) *outDwordCount = sizeof(kPsBlur5) / sizeof(kPsBlur5[0]);
    return kPsBlur5;
}

const DWORD* GraphicsGetEdgeAAShaderBytecode(size_t* outDwordCount) {
    if (outDwordCount) *outDwordCount = sizeof(kPsEdgeAA) / sizeof(kPsEdgeAA[0]);
    return kPsEdgeAA;
}

const DWORD* GraphicsGetCompositeShaderBytecode(size_t* outDwordCount) {
    if (outDwordCount) *outDwordCount = sizeof(kPsComposite) / sizeof(kPsComposite[0]);
    return kPsComposite;
}

static inline float ClampF(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

const char* GraphicsPresetToName(uint32_t presetIdx) {
    switch (presetIdx % static_cast<uint32_t>(GraphicsPreset::Count)) {
        case 0:  return "GOTHIC REMASTER";
        case 1:  return "DARK INQUISITOR";
        case 2:  return "CRISP CLASSIC";
        case 3:  return "COLD MOONLIT";
        default: return "GOTHIC REMASTER";
    }
}

GraphicsPresetParams GraphicsGetBuiltInPresetParams(uint32_t presetIdx) {
    switch (presetIdx % static_cast<uint32_t>(GraphicsPreset::Count)) {
        case 1: // Dark Inquisitor: deeper shadows, dramatic torch/spell bloom & warm dungeon lantern
            return {
                "DARK INQUISITOR",
                true,  0.52f, // sharpen
                true,  true,  0.56f, 0.48f, // dual-scale bloom
                0.42f, 0.20f, // contrast, vibrance
                true,  0.26f, // vignette
                0.06f,        // warm tint
                true,  0.44f, // dynamic lantern
                true,  0.42f  // edge AA
            };
        case 2: // Crisp Classic: vanilla colors & mood + clean bilinear, AA, sharpen & zero ghosting
            return {
                "CRISP CLASSIC",
                true,  0.40f,
                false, false, 0.65f, 0.00f,
                0.08f, 0.04f,
                false, 0.00f,
                0.00f,
                false, 0.00f,
                true,  0.38f
            };
        case 3: // Cold Moonlit: eerie moonlit Transylvanian gothic palette
            return {
                "COLD MOONLIT",
                true,  0.46f,
                true,  true,  0.60f, 0.40f,
                0.34f, 0.10f,
                true,  0.24f,
                -0.09f,
                true,  0.28f,
                true,  0.40f
            };
        case 0:
        default: // Gothic Remaster (balanced default)
            return {
                "GOTHIC REMASTER",
                true,  0.45f,
                true,  true,  0.62f, 0.35f,
                0.28f, 0.16f,
                true,  0.18f,
                0.04f,
                true,  0.34f,
                true,  0.40f
            };
    }
}

float GraphicsComputeNightFactor(uint8_t engineDarknessByte) {
    // Verified from FUN_004c7920:
    //   Full bright day:  DAT_006fe704 = 1..10    -> nightFactor = 0.0
    //   Dusk/Dawn:        DAT_006fe704 = 45..100  -> ramps smoothly
    //   Outdoor night:    DAT_006fe704 = 125      -> ~0.77
    //   Dark dungeons:    DAT_006fe704 = 155..220 -> 1.00
    return ClampF((static_cast<float>(engineDarknessByte) - 25.0f) / 130.0f, 0.0f, 1.0f);
}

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
    float currentZoom) {
    GraphicsShaderConstants c = {};

    // Zoom-out anti-shimmering adaptation: when zoomed out (< 0.98x), taper sharpening down
    // and gently strengthen edge AA so fine terrain/roof textures never shimmer!
    float zoom = (currentZoom > 0.1f) ? currentZoom : 1.0f;
    float zoomOutFactor = ClampF((1.0f - zoom) / 0.25f, 0.0f, 1.0f); // 0.0 at >=1.0x, 1.0 at <=0.75x

    const float sh  = ClampF(sharpenStrength * (1.0f - zoomOutFactor * 0.75f), 0.0f, 1.0f);
    const float bl  = ClampF(bloomIntensity, 0.0f, 1.0f);
    const float bt  = ClampF(bloomThreshold, 0.25f, 0.95f);
    const float vib = ClampF(vibranceBoost, -0.5f, 0.85f);
    const float con = ClampF(contrastStrength, -0.5f, 0.95f);
    const float vig = ClampF(vignetteStrength, 0.0f, 0.45f);
    const float wt  = ClampF(warmTint, -0.15f, 0.15f);
    const float nf  = ClampF(nightFactor, 0.0f, 1.0f);
    const float lan = ClampF(lanternStrength * nf + (lanternStrength > 0.001f ? flickerDelta * nf : 0.0f), 0.0f, 0.65f);
    const float aa  = ClampF(edgeAAStrength + zoomOutFactor * 0.30f, 0.0f, 1.0f);

    for (int i = 0; i < 4; ++i) {
        c.sharpen[i]      = sh;
        c.bloomInt[i]     = bl;
        c.vibrance[i]     = vib;
        c.contrast[i]     = con;
        c.brightThresh[i] = bt;
    }

    // Rec.601 luminance weights
    c.lumaWeights[0] = 0.299f;
    c.lumaWeights[1] = 0.587f;
    c.lumaWeights[2] = 0.114f;
    c.lumaWeights[3] = 0.0f;

    // Base gothic tint (daytime neutral = 1.0)
    float baseR = 1.0f, baseG = 1.0f, baseB = 1.0f;
    if (wt > 0.0f) {
        baseG = 1.0f - wt * 0.25f;
        baseB = 1.0f - wt * 0.70f;
    } else if (wt < 0.0f) {
        float cool = -wt;
        baseR = 1.0f - cool * 0.60f;
        baseG = 1.0f - cool * 0.20f;
    }

    // Dynamic Inquisitor Lantern (warm golden-amber center gain + cool shadowy edges at night/dungeons!)
    // Composite shader computes: gain = 2 * (centerGain - d^2 * radialDrop), so store 0.5x in c7/c6.
    float cgR = ClampF(baseR + lan * 1.15f, 0.60f, 1.85f);
    float cgG = ClampF(baseG + lan * 0.76f, 0.60f, 1.75f);
    float cgB = ClampF(baseB + lan * 0.20f, 0.60f, 1.50f);

    // Per-channel radial drop: warm boost fades radially, leaving cool moonlit shadows at corners!
    float rdR = vig + lan * 0.85f;
    float rdG = vig + lan * 0.62f;
    float rdB = vig + lan * 0.28f;

    // Guarantee corners (d^2 = 2.0) never clip to pitch black (minimum corner gain >= 0.24)
    auto clampDrop = [](float cg, float rd) -> float {
        float maxRd = (cg - 0.24f) * 0.5f;
        if (maxRd < 0.0f) maxRd = 0.0f;
        return ClampF(rd, 0.0f, maxRd);
    };
    rdR = clampDrop(cgR, rdR);
    rdG = clampDrop(cgG, rdG);
    rdB = clampDrop(cgB, rdB);

    // Store 0.5x because composite uses mad_x2 (strictly within [-1, 1] ps_1_4 constant range!)
    c.centerGain[0] = ClampF(cgR * 0.5f, 0.0f, 1.0f);
    c.centerGain[1] = ClampF(cgG * 0.5f, 0.0f, 1.0f);
    c.centerGain[2] = ClampF(cgB * 0.5f, 0.0f, 1.0f);
    c.centerGain[3] = 1.0f; // alpha output = 1.0

    c.radialDrop[0] = ClampF(rdR * 0.5f, 0.0f, 1.0f);
    c.radialDrop[1] = ClampF(rdG * 0.5f, 0.0f, 1.0f);
    c.radialDrop[2] = ClampF(rdB * 0.5f, 0.0f, 1.0f);
    c.radialDrop[3] = 0.0f;

    // Warm torch/spell balance for bright pass
    c.brightTint[0] = 1.0f;
    c.brightTint[1] = 0.94f;
    c.brightTint[2] = 0.86f;
    c.brightTint[3] = 1.0f;

    // Edge-Aware AA constants (higher threshold at >=1.0x preserves stone grain; lower at <1.0x kills shimmer)
    float eThresh = 0.014f * (1.0f - zoomOutFactor * 0.78f); // 0.014 normal -> 0.003 zoomed out
    float eScale  = ClampF(aa * 0.95f, 0.0f, 1.0f);          // multiplied by _x8 in shader
    for (int i = 0; i < 4; ++i) {
        c.edgeThresh[i] = eThresh;
        c.edgeScale[i]  = eScale;
    }

    return c;
}

// ============================================================================
// Pure Alpha-Edge RGB Dilation (Eliminates Magenta Color-Key Halos under LINEAR)
// ============================================================================
bool GraphicsDilateAlphaEdgesA8R8G8B8(uint32_t* pixels, uint32_t width, uint32_t height, int pitchBytes) {
    if (!pixels || width < 2 || height < 2 || pitchBytes < static_cast<int>(width * 4)) return false;

    uint8_t* base = reinterpret_cast<uint8_t*>(pixels);
    bool anyModified = false;

    bool hasTransparent = false;
    for (uint32_t y = 0; y < height && !hasTransparent; ++y) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(base + static_cast<ptrdiff_t>(y) * pitchBytes);
        for (uint32_t x = 0; x < width; ++x) {
            if ((row[x] & 0xFF000000u) == 0u) {
                hasTransparent = true;
                break;
            }
        }
    }
    if (!hasTransparent) return false;

    for (uint32_t y = 0; y < height; ++y) {
        uint32_t* row = reinterpret_cast<uint32_t*>(base + static_cast<ptrdiff_t>(y) * pitchBytes);
        const uint32_t* rowUp   = (y > 0)          ? reinterpret_cast<const uint32_t*>(base + static_cast<ptrdiff_t>(y - 1) * pitchBytes) : nullptr;
        const uint32_t* rowDown = (y + 1 < height) ? reinterpret_cast<const uint32_t*>(base + static_cast<ptrdiff_t>(y + 1) * pitchBytes) : nullptr;

        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t cur = row[x];
            if ((cur & 0xFF000000u) != 0u) continue;

            uint32_t sumR = 0, sumG = 0, sumB = 0, cnt = 0;
            auto sample = [&](uint32_t px) {
                if ((px & 0xFF000000u) != 0u) {
                    sumR += (px >> 16) & 0xFFu;
                    sumG += (px >> 8)  & 0xFFu;
                    sumB += px         & 0xFFu;
                    ++cnt;
                }
            };

            if (x > 0)          sample(row[x - 1]);
            if (x + 1 < width)  sample(row[x + 1]);
            if (rowUp)          sample(rowUp[x]);
            if (rowDown)        sample(rowDown[x]);

            if (cnt == 0) {
                if (rowUp) {
                    if (x > 0)         sample(rowUp[x - 1]);
                    if (x + 1 < width) sample(rowUp[x + 1]);
                }
                if (rowDown) {
                    if (x > 0)         sample(rowDown[x - 1]);
                    if (x + 1 < width) sample(rowDown[x + 1]);
                }
            }

            uint32_t newPx = 0u;
            if (cnt > 0) {
                newPx = ((sumR / cnt) << 16) | ((sumG / cnt) << 8) | (sumB / cnt);
            }
            if (newPx != cur) {
                row[x] = newPx;
                anyModified = true;
            }
        }
    }
    return anyModified;
}

bool GraphicsDilateAlphaEdgesA1R5G5B5(uint16_t* pixels, uint32_t width, uint32_t height, int pitchBytes) {
    if (!pixels || width < 2 || height < 2 || pitchBytes < static_cast<int>(width * 2)) return false;

    uint8_t* base = reinterpret_cast<uint8_t*>(pixels);
    bool anyModified = false;

    bool hasTransparent = false;
    for (uint32_t y = 0; y < height && !hasTransparent; ++y) {
        const uint16_t* row = reinterpret_cast<const uint16_t*>(base + static_cast<ptrdiff_t>(y) * pitchBytes);
        for (uint32_t x = 0; x < width; ++x) {
            if ((row[x] & 0x8000u) == 0u) {
                hasTransparent = true;
                break;
            }
        }
    }
    if (!hasTransparent) return false;

    for (uint32_t y = 0; y < height; ++y) {
        uint16_t* row = reinterpret_cast<uint16_t*>(base + static_cast<ptrdiff_t>(y) * pitchBytes);
        const uint16_t* rowUp   = (y > 0)          ? reinterpret_cast<const uint16_t*>(base + static_cast<ptrdiff_t>(y - 1) * pitchBytes) : nullptr;
        const uint16_t* rowDown = (y + 1 < height) ? reinterpret_cast<const uint16_t*>(base + static_cast<ptrdiff_t>(y + 1) * pitchBytes) : nullptr;

        for (uint32_t x = 0; x < width; ++x) {
            const uint16_t cur = row[x];
            if ((cur & 0x8000u) != 0u) continue;

            uint32_t sumR = 0, sumG = 0, sumB = 0, cnt = 0;
            auto sample = [&](uint16_t px) {
                if ((px & 0x8000u) != 0u) {
                    sumR += (px >> 10) & 0x1Fu;
                    sumG += (px >> 5)  & 0x1Fu;
                    sumB += px         & 0x1Fu;
                    ++cnt;
                }
            };

            if (x > 0)          sample(row[x - 1]);
            if (x + 1 < width)  sample(row[x + 1]);
            if (rowUp)          sample(rowUp[x]);
            if (rowDown)        sample(rowDown[x]);

            if (cnt == 0) {
                if (rowUp) {
                    if (x > 0)         sample(rowUp[x - 1]);
                    if (x + 1 < width) sample(rowUp[x + 1]);
                }
                if (rowDown) {
                    if (x > 0)         sample(rowDown[x - 1]);
                    if (x + 1 < width) sample(rowDown[x + 1]);
                }
            }

            uint16_t newPx = 0u;
            if (cnt > 0) {
                newPx = static_cast<uint16_t>(((sumR / cnt) << 10) | ((sumG / cnt) << 5) | (sumB / cnt));
            }
            if (newPx != cur) {
                row[x] = newPx;
                anyModified = true;
            }
        }
    }
    return anyModified;
}

#ifndef GRAPHICS_UNIT_TEST

// ============================================================================
// Runtime D3D8 Hooks & GPU Post-Processing Pipeline (Inquisitor.exe v1.10.18)
// ============================================================================

static constexpr uintptr_t ADDR_EXE_BASE               = 0x00400000u;
static constexpr uintptr_t ADDR_D3D_DEVICE             = 0x0085E0DCu; // IDirect3DDevice8*
static constexpr uintptr_t ADDR_AMBIENT_DARKNESS       = 0x006FE704u; // DAT_006fe704 (uint8: 1=day, 125=night, 155+=dungeon)
static constexpr uintptr_t ADDR_RENDER_MODE_STATE      = 0x0085E150u; // DAT_0085e150 (0=dirty, 1=2D, 2=3D)
static constexpr uintptr_t ADDR_CACHED_TEX0            = 0x0085E158u; // DAT_0085e158 (cached stage 0 texture)
static constexpr uintptr_t ADDR_CACHED_STREAM0_VB      = 0x0085E168u; // DAT_0085e168 (cached StreamSource 0 VB)
static constexpr uintptr_t ADDR_CACHED_VERTEX_SHADER   = 0x006FE6DCu; // DAT_006fe6dc (cached SetVertexShader handle)
static constexpr uintptr_t ADDR_VB_FLUSH_NUM_VERTS     = 0x0085E130u; // VertexBufferFlushNumVertices

static constexpr uintptr_t ADDR_WORLD_RENDER_SIG       = 0x004CD230u;
static constexpr uintptr_t ADDR_WORLD_RENDER_CALL      = 0x004CD236u;
static constexpr uintptr_t ADDR_ORIG_MAPVIEW_RENDER    = 0x005A3710u;

static constexpr uintptr_t ADDR_AFTER_WORLD_SIG        = 0x004CD691u;
static constexpr uintptr_t ADDR_AFTER_WORLD_CALL       = 0x004CD697u;
static constexpr uintptr_t ADDR_ORIG_MOTION_BLUR       = 0x00566FF0u;
static constexpr uintptr_t ADDR_ORIG_BLIT_RTT          = 0x004064F0u;

static constexpr uintptr_t ADDR_TEXLOAD_MEM_SIG        = 0x00417F49u;
static constexpr uintptr_t ADDR_TEXLOAD_MEM_CALL       = 0x00417F50u;
static constexpr uintptr_t ADDR_TEXLOAD_FILE_SIG       = 0x00418091u;
static constexpr uintptr_t ADDR_TEXLOAD_FILE_CALL      = 0x00418098u;
static constexpr uintptr_t ADDR_ORIG_CONVERT_NONPOW2   = 0x00417DE0u;

static constexpr uintptr_t ADDR_SET_COLORKEY_SIG       = 0x0041AEB0u;
static constexpr uintptr_t ADDR_SET_COLORKEY_CALL      = 0x0041AEBAu;
static constexpr uintptr_t ADDR_ORIG_SET_COLORKEY      = 0x00416110u;

static constexpr uintptr_t ADDR_SIMPLETEX_INIT_SIG     = 0x00418553u;
static constexpr uintptr_t ADDR_SIMPLETEX_INIT_CALL    = 0x00418560u;
static constexpr uintptr_t ADDR_ORIG_TEXPIECE_INIT     = 0x0041AC80u;

static const BYTE kSigWorldRender[15] = {
    0x8B, 0x54, 0x81, 0x60, 0x8B, 0x0A,
    0xE8, 0xD5, 0x64, 0x0D, 0x00,
    0xC6, 0x45, 0xFF, 0x01
};

static const BYTE kSigAfterWorld[15] = {
    0x8B, 0x0D, 0x50, 0xFA, 0x6F, 0x00,
    0xE8, 0x54, 0x99, 0x09, 0x00,
    0x0F, 0xB6, 0x45, 0xF7
};

static const BYTE kSigTexLoadMem[16] = {
    0x8B, 0x17, 0x52, 0x8D, 0x74, 0x24, 0x10,
    0xE8, 0x8B, 0xFE, 0xFF, 0xFF,
    0x8B, 0x44, 0x24, 0x10
};

static const BYTE kSigTexLoadFile[16] = {
    0x8B, 0x0F, 0x51, 0x8D, 0x74, 0x24, 0x18,
    0xE8, 0x43, 0xFD, 0xFF, 0xFF,
    0x8B, 0x44, 0x24, 0x18
};

static const BYTE kSigSetColorKey[18] = {
    0x56, 0x8B, 0x72, 0x20, 0x50, 0x51, 0x8B, 0x4C, 0x24, 0x10,
    0xE8, 0x51, 0xB2, 0xFF, 0xFF,
    0x83, 0xC4, 0x08
};

static const BYTE kSigSimpleTexInit[22] = {
    0xC7, 0x06, 0xFF, 0xFF, 0xFF, 0x7F,
    0xC7, 0x46, 0x04, 0xFF, 0xFF, 0xFF, 0x7F,
    0xE8, 0x1B, 0x27, 0x00, 0x00,
    0x8B, 0x0E, 0x8B, 0x46
};

// Direct3D 8.1 method typedefs
using PFN_Dev_CopyRects             = HRESULT (STDMETHODCALLTYPE*)(void*, void*, const RECT*, UINT, void*, const POINT*);
using PFN_Dev_SetRenderTarget       = HRESULT (STDMETHODCALLTYPE*)(void*, void*, void*);
using PFN_Dev_GetRenderTarget       = HRESULT (STDMETHODCALLTYPE*)(void*, void**);
using PFN_Dev_GetDepthStencil       = HRESULT (STDMETHODCALLTYPE*)(void*, void**);
using PFN_Dev_CreateTexture         = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, UINT, UINT, DWORD, DWORD, DWORD, void**);
using PFN_Dev_SetViewport           = HRESULT (STDMETHODCALLTYPE*)(void*, const D3D8VIEWPORT*);
using PFN_Dev_GetViewport           = HRESULT (STDMETHODCALLTYPE*)(void*, D3D8VIEWPORT*);
using PFN_Dev_SetRenderState        = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD);
using PFN_Dev_GetRenderState        = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD*);
using PFN_Dev_GetTexture            = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, void**);
using PFN_Dev_SetTexture            = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, void*);
using PFN_Dev_GetTSS                = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD, DWORD*);
using PFN_Dev_SetTSS                = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, DWORD, DWORD);
using PFN_Dev_DrawPrimitiveUP       = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, UINT, const void*, UINT);
using PFN_Dev_SetVertexShader       = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_GetVertexShader       = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD*);
using PFN_Dev_SetStreamSource       = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, void*, UINT);
using PFN_Dev_GetStreamSource       = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, void**, UINT*);
using PFN_Dev_SetIndices            = HRESULT (STDMETHODCALLTYPE*)(void*, void*, UINT);
using PFN_Dev_GetIndices            = HRESULT (STDMETHODCALLTYPE*)(void*, void**, UINT*);
using PFN_Dev_CreatePixelShader     = HRESULT (STDMETHODCALLTYPE*)(void*, const DWORD*, DWORD*);
using PFN_Dev_SetPixelShader        = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_GetPixelShader        = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD*);
using PFN_Dev_DeletePixelShader     = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD);
using PFN_Dev_SetPSConstant         = HRESULT (STDMETHODCALLTYPE*)(void*, DWORD, const void*, DWORD);

using PFN_Tex_GetLevelDesc          = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, D3D8SURFACE_DESC*);
using PFN_Tex_GetSurfaceLevel       = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, void**);
using PFN_Tex_LockRect              = HRESULT (STDMETHODCALLTYPE*)(void*, UINT, D3D8LOCKED_RECT*, const RECT*, DWORD);
using PFN_Tex_UnlockRect            = HRESULT (STDMETHODCALLTYPE*)(void*, UINT);
using PFN_Surf_GetDesc              = HRESULT (STDMETHODCALLTYPE*)(void*, D3D8SURFACE_DESC*);

using PFN_MapViewRender             = void (__fastcall*)(void* mapViewThis, void* unusedEdx, int a, int b);
using PFN_MotionBlurComposite       = void (__fastcall*)(void* appThis, void* unusedEdx);
using PFN_BlitRttToBackBuffer       = void (__cdecl*)(void* rttSlot, int useFilter);

static constexpr DWORD D3D8BLEND_ONE = 2u;
static constexpr DWORD D3D8TSS_MAXANISOTROPY = 21u;

static constexpr DWORD FVF_QUAD4 = 0x004u | 0x400u;
struct QuadVertex4 {
    float x, y, z, rhw;
    float u0, v0, u1, v1, u2, v2, u3, v3;
};

static constexpr DWORD FVF_QUAD5 = 0x004u | 0x500u;
struct QuadVertex5 {
    float x, y, z, rhw;
    float u0, v0, u1, v1, u2, v2, u3, v3, u4, v4;
};

static constexpr DWORD FVF_QUAD6_T5_3D = 0x004u | 0x600u | 0x04000000u;
struct QuadVertex6 {
    float x, y, z, rhw;
    float u0, v0, u1, v1, u2, v2, u3, v3, u4, v4;
    float u5, v5, w5;
};

// Global state
static bool      g_gfxInit = false;
static bool      g_hooksInstalled = false;
static bool      g_runtimeEnabled = true;
static uint32_t  g_activePreset = 0;
static bool      g_toggleKeyWasDown = false;
static bool      g_shadersAttempted = false;
static bool      g_shadersReady = false;
static bool      g_pipelineLoggedOnce = false;
static float     g_lastNightFactor = 0.0f;

static void*     g_device = nullptr;
static DWORD     g_psBright = 0;
static DWORD     g_psBlur5 = 0;
static DWORD     g_psEdgeAA = 0;
static DWORD     g_psComposite = 0;

static void*     g_sceneTex = nullptr;
static UINT      g_sceneW = 0, g_sceneH = 0;
static DWORD     g_sceneFmt = 0;

static void*     g_aaTex = nullptr;
static UINT      g_aaW = 0, g_aaH = 0;
static DWORD     g_aaFmt = 0;

static void*     g_bloomTexA = nullptr;
static void*     g_bloomTexB = nullptr;
static UINT      g_bloomW = 0, g_bloomH = 0;
static DWORD     g_bloomFmt = 0;

static void*     g_bloomSmallA = nullptr;
static void*     g_bloomSmallB = nullptr;
static UINT      g_bloomSmallW = 0, g_bloomSmallH = 0;
static DWORD     g_bloomSmallFmt = 0;

static uint32_t  g_dilatedTextureCount = 0;
static uint32_t  g_framesProcessed = 0;

static BYTE      g_savedWorldCall[5] = {};
static BYTE      g_savedAfterWorldCall[5] = {};
static BYTE      g_savedTexMemCall[5] = {};
static BYTE      g_savedTexFileCall[5] = {};
static BYTE      g_savedColorKeyCall[5] = {};
static BYTE      g_savedSimpleTexCall[5] = {};
static bool      g_patchedWorld = false;
static bool      g_patchedAfterWorld = false;
static bool      g_patchedTexMem = false;
static bool      g_patchedTexFile = false;
static bool      g_patchedColorKey = false;
static bool      g_patchedSimpleTex = false;

static const uintptr_t g_origConvertNonPow2Addr = ADDR_ORIG_CONVERT_NONPOW2;
static const uintptr_t g_origSetColorKeyAddr    = ADDR_ORIG_SET_COLORKEY;
static const uintptr_t g_origTexPieceInitAddr   = ADDR_ORIG_TEXPIECE_INIT;

static inline void SafeReleaseCom(void*& p) {
    if (!p) return;
    void** vt = *reinterpret_cast<void***>(p);
    if (vt && vt[D3D8VTable::IUnknown_Release]) {
        auto fnRel = reinterpret_cast<PFN_IUnknown_Release>(vt[D3D8VTable::IUnknown_Release]);
        fnRel(p);
    }
    p = nullptr;
}

static bool IsReadableAndMatches(uintptr_t va, const BYTE* sig, size_t len) {
    if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != ADDR_EXE_BASE) return false;
    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(reinterpret_cast<const void*>(va), &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
    return memcmp(reinterpret_cast<const void*>(va), sig, len) == 0;
}

static bool PatchRelCall(uintptr_t callVa, void* targetFn, BYTE savedOut[5]) {
    DWORD oldProt = 0;
    BYTE* dst = reinterpret_cast<BYTE*>(callVa);
    if (!VirtualProtect(dst, 5, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    memcpy(savedOut, dst, 5);
    int32_t rel = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(targetFn) - (callVa + 5u));
    dst[0] = 0xE8;
    memcpy(dst + 1, &rel, 4);
    VirtualProtect(dst, 5, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), dst, 5);
    return true;
}

static void RestoreBytes5(uintptr_t callVa, const BYTE saved[5]) {
    DWORD oldProt = 0;
    BYTE* dst = reinterpret_cast<BYTE*>(callVa);
    if (VirtualProtect(dst, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(dst, saved, 5);
        VirtualProtect(dst, 5, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), dst, 5);
    }
}

static GraphicsPresetParams GetEffectivePresetParams() {
    if (g_activePreset == 0) {
        // Preset 0 ("Gothic Remaster") respects all user-customized INI sliders!
        GraphicsPresetParams p = GraphicsGetBuiltInPresetParams(0);
        p.enableSharpening     = g_config.enableSharpening;
        p.sharpenStrength      = g_config.sharpenStrength;
        p.enableBloom          = g_config.enableBloom;
        p.enableDualScaleBloom = g_config.enableDualScaleBloom;
        p.bloomThreshold       = g_config.bloomThreshold;
        p.bloomIntensity       = g_config.bloomIntensity;
        p.contrastStrength     = g_config.contrastStrength;
        p.vibranceBoost        = g_config.vibranceBoost;
        p.enableVignette       = g_config.enableVignette;
        p.vignetteStrength     = g_config.vignetteStrength;
        p.gothicWarmTint       = g_config.gothicWarmTint;
        p.enableDynamicLantern = g_config.enableDynamicLantern;
        p.lanternStrength      = g_config.lanternStrength;
        p.enableEdgeAA         = g_config.enableEdgeAA;
        p.edgeAAStrength       = g_config.edgeAAStrength;
        return p;
    }
    return GraphicsGetBuiltInPresetParams(g_activePreset);
}

// ============================================================================
// Texture Alpha-Edge Dilation Hook Callbacks
// ============================================================================
static void __stdcall OnTextureLoadedOrKeyed(void* pTex) {
    if (!pTex || !g_config.enableGraphicsEnhancements || !g_config.antiMagentaEdgeDilation) return;
    __try {
        void** vt = *reinterpret_cast<void***>(pTex);
        if (!vt) return;
        auto fnDesc   = reinterpret_cast<PFN_Tex_GetLevelDesc>(vt[D3D8VTable::Texture_GetLevelDesc]);
        auto fnLock   = reinterpret_cast<PFN_Tex_LockRect>(vt[D3D8VTable::Texture_LockRect]);
        auto fnUnlock = reinterpret_cast<PFN_Tex_UnlockRect>(vt[D3D8VTable::Texture_UnlockRect]);

        D3D8SURFACE_DESC desc = {};
        if (FAILED(fnDesc(pTex, 0, &desc))) return;
        if (desc.Pool == D3D8POOL_DEFAULT || (desc.Usage & D3D8USAGE_RENDERTARGET) != 0) return;
        if (desc.Width < 2 || desc.Height < 2 || desc.Width > 2048 || desc.Height > 2048) return;
        if (desc.Format != D3D8FMT_A8R8G8B8 && desc.Format != D3D8FMT_A1R5G5B5) return;

        D3D8LOCKED_RECT lr = {};
        if (FAILED(fnLock(pTex, 0, &lr, nullptr, 0)) || !lr.pBits) return;

        bool changed = false;
        if (desc.Format == D3D8FMT_A8R8G8B8) {
            changed = GraphicsDilateAlphaEdgesA8R8G8B8(
                static_cast<uint32_t*>(lr.pBits), desc.Width, desc.Height, lr.Pitch);
        } else if (desc.Format == D3D8FMT_A1R5G5B5) {
            changed = GraphicsDilateAlphaEdgesA1R5G5B5(
                static_cast<uint16_t*>(lr.pBits), desc.Width, desc.Height, lr.Pitch);
        }

        fnUnlock(pTex, 0);
        if (changed) {
            InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_dilatedTextureCount));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static __declspec(naked) void Naked_PostLoadConvertTexture() {
    __asm {
        push dword ptr [esp + 4]
        call g_origConvertNonPow2Addr
        add esp, 4
        push eax
        push ecx
        push edx
        push dword ptr [esi]
        call OnTextureLoadedOrKeyed
        pop edx
        pop ecx
        pop eax
        ret
    }
}

static __declspec(naked) void Naked_PostSetColorKey() {
    __asm {
        push dword ptr [esp + 8]
        push dword ptr [esp + 8]
        call g_origSetColorKeyAddr
        add esp, 8
        push eax
        push ecx
        push edx
        push esi
        call OnTextureLoadedOrKeyed
        pop edx
        pop ecx
        pop eax
        ret
    }
}

static __declspec(naked) void Naked_PreSimpleTexInit() {
    __asm {
        push eax
        push ecx
        push edx
        push eax
        call OnTextureLoadedOrKeyed
        pop edx
        pop ecx
        pop eax
        jmp g_origTexPieceInitAddr
    }
}

// ============================================================================
// GPU Resource Management (Shaders & RenderTargets)
// ============================================================================
static void ReleaseRenderTargets() {
    SafeReleaseCom(g_sceneTex);
    SafeReleaseCom(g_aaTex);
    SafeReleaseCom(g_bloomTexA);
    SafeReleaseCom(g_bloomTexB);
    SafeReleaseCom(g_bloomSmallA);
    SafeReleaseCom(g_bloomSmallB);
    g_sceneW = g_sceneH = g_sceneFmt = 0;
    g_aaW = g_aaH = g_aaFmt = 0;
    g_bloomW = g_bloomH = g_bloomFmt = 0;
    g_bloomSmallW = g_bloomSmallH = g_bloomSmallFmt = 0;
}

static void ReleaseShaders(void* pDev) {
    if (pDev) {
        __try {
            void** vt = *reinterpret_cast<void***>(pDev);
            if (vt) {
                auto fnDel = reinterpret_cast<PFN_Dev_DeletePixelShader>(vt[D3D8VTable::Device_DeletePixelShader]);
                if (g_psBright)    { fnDel(pDev, g_psBright);    g_psBright = 0; }
                if (g_psBlur5)     { fnDel(pDev, g_psBlur5);     g_psBlur5 = 0; }
                if (g_psEdgeAA)    { fnDel(pDev, g_psEdgeAA);    g_psEdgeAA = 0; }
                if (g_psComposite) { fnDel(pDev, g_psComposite); g_psComposite = 0; }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_psBright = g_psBlur5 = g_psEdgeAA = g_psComposite = 0;
        }
    } else {
        g_psBright = g_psBlur5 = g_psEdgeAA = g_psComposite = 0;
    }
    g_shadersReady = false;
    g_shadersAttempted = false;
}

static bool EnsureShadersCreated(void* pDev) {
    if (g_shadersReady) return true;
    if (g_shadersAttempted || !pDev) return false;
    g_shadersAttempted = true;

    void** vt = *reinterpret_cast<void***>(pDev);
    if (!vt) return false;
    auto fnCreatePS = reinterpret_cast<PFN_Dev_CreatePixelShader>(vt[D3D8VTable::Device_CreatePixelShader]);

    HRESULT hr1 = fnCreatePS(pDev, kPsBrightPass, &g_psBright);
    HRESULT hr2 = fnCreatePS(pDev, kPsBlur5,      &g_psBlur5);
    HRESULT hr3 = fnCreatePS(pDev, kPsEdgeAA,     &g_psEdgeAA);
    HRESULT hr4 = fnCreatePS(pDev, kPsComposite,  &g_psComposite);

    if (SUCCEEDED(hr1) && SUCCEEDED(hr2) && SUCCEEDED(hr3) && SUCCEEDED(hr4) &&
        g_psBright && g_psBlur5 && g_psEdgeAA && g_psComposite) {
        g_shadersReady = true;
        LogInfo("[Graphics] Native D3D8 ps_1_4 shaders compiled OK (Bright=%lu Blur5=%lu EdgeAA=%lu Composite=%lu).",
                g_psBright, g_psBlur5, g_psEdgeAA, g_psComposite);
        return true;
    }

    LogWarn("[Graphics] Failed to create ps_1_4 pixel shaders (hr=%08X/%08X/%08X/%08X) - post-process disabled.",
            static_cast<unsigned>(hr1), static_cast<unsigned>(hr2),
            static_cast<unsigned>(hr3), static_cast<unsigned>(hr4));
    ReleaseShaders(pDev);
    g_shadersAttempted = true;
    return false;
}

static bool EnsureRenderTargets(void* pDev, UINT bbW, UINT bbH, DWORD bbFmt,
                                bool needSceneCopy, bool needAA, bool needBloom, bool needDualBloom) {
    if (!pDev || bbW == 0 || bbH == 0) return false;
    void** vt = *reinterpret_cast<void***>(pDev);
    if (!vt) return false;
    auto fnCreateTex = reinterpret_cast<PFN_Dev_CreateTexture>(vt[D3D8VTable::Device_CreateTexture]);
    DWORD rtFmt = (bbFmt == D3D8FMT_A8R8G8B8 || bbFmt == D3D8FMT_X8R8G8B8) ? bbFmt : D3D8FMT_X8R8G8B8;

    if (needSceneCopy) {
        if (!g_sceneTex || g_sceneW != bbW || g_sceneH != bbH || g_sceneFmt != bbFmt) {
            SafeReleaseCom(g_sceneTex);
            if (FAILED(fnCreateTex(pDev, bbW, bbH, 1, D3D8USAGE_RENDERTARGET, bbFmt, D3D8POOL_DEFAULT, &g_sceneTex)) || !g_sceneTex) {
                return false;
            }
            g_sceneW = bbW; g_sceneH = bbH; g_sceneFmt = bbFmt;
        }
    }

    if (needAA) {
        if (!g_aaTex || g_aaW != bbW || g_aaH != bbH || g_aaFmt != rtFmt) {
            SafeReleaseCom(g_aaTex);
            if (SUCCEEDED(fnCreateTex(pDev, bbW, bbH, 1, D3D8USAGE_RENDERTARGET, rtFmt, D3D8POOL_DEFAULT, &g_aaTex)) && g_aaTex) {
                g_aaW = bbW; g_aaH = bbH; g_aaFmt = rtFmt;
            }
        }
    }

    if (needBloom) {
        UINT bw = (bbW / 4u < 64u) ? 64u : (bbW / 4u);
        UINT bh = (bbH / 4u < 64u) ? 64u : (bbH / 4u);
        if (!g_bloomTexA || !g_bloomTexB || g_bloomW != bw || g_bloomH != bh || g_bloomFmt != rtFmt) {
            SafeReleaseCom(g_bloomTexA);
            SafeReleaseCom(g_bloomTexB);
            HRESULT hrA = fnCreateTex(pDev, bw, bh, 1, D3D8USAGE_RENDERTARGET, rtFmt, D3D8POOL_DEFAULT, &g_bloomTexA);
            HRESULT hrB = fnCreateTex(pDev, bw, bh, 1, D3D8USAGE_RENDERTARGET, rtFmt, D3D8POOL_DEFAULT, &g_bloomTexB);
            if (FAILED(hrA) || FAILED(hrB) || !g_bloomTexA || !g_bloomTexB) {
                SafeReleaseCom(g_bloomTexA);
                SafeReleaseCom(g_bloomTexB);
                g_bloomW = g_bloomH = g_bloomFmt = 0;
            } else {
                g_bloomW = bw; g_bloomH = bh; g_bloomFmt = rtFmt;
            }
        }

        if (needDualBloom && g_bloomTexA) {
            UINT sw = (bbW / 8u < 32u) ? 32u : (bbW / 8u);
            UINT sh = (bbH / 8u < 32u) ? 32u : (bbH / 8u);
            if (!g_bloomSmallA || !g_bloomSmallB || g_bloomSmallW != sw || g_bloomSmallH != sh || g_bloomSmallFmt != rtFmt) {
                SafeReleaseCom(g_bloomSmallA);
                SafeReleaseCom(g_bloomSmallB);
                HRESULT hrSA = fnCreateTex(pDev, sw, sh, 1, D3D8USAGE_RENDERTARGET, rtFmt, D3D8POOL_DEFAULT, &g_bloomSmallA);
                HRESULT hrSB = fnCreateTex(pDev, sw, sh, 1, D3D8USAGE_RENDERTARGET, rtFmt, D3D8POOL_DEFAULT, &g_bloomSmallB);
                if (FAILED(hrSA) || FAILED(hrSB) || !g_bloomSmallA || !g_bloomSmallB) {
                    SafeReleaseCom(g_bloomSmallA);
                    SafeReleaseCom(g_bloomSmallB);
                    g_bloomSmallW = g_bloomSmallH = g_bloomSmallFmt = 0;
                } else {
                    g_bloomSmallW = sw; g_bloomSmallH = sh; g_bloomSmallFmt = rtFmt;
                }
            }
        }
    }
    return true;
}

static void SetStageSampler(void* pDev, PFN_Dev_SetTSS fnSetTSS, DWORD stage, DWORD filter) {
    fnSetTSS(pDev, stage, D3D8TSS_MINFILTER, filter);
    fnSetTSS(pDev, stage, D3D8TSS_MAGFILTER, filter);
    fnSetTSS(pDev, stage, D3D8TSS_MIPFILTER, D3D8TEXF_NONE);
    fnSetTSS(pDev, stage, D3D8TSS_ADDRESSU,  D3D8TADDRESS_CLAMP);
    fnSetTSS(pDev, stage, D3D8TSS_ADDRESSV,  D3D8TADDRESS_CLAMP);
}

// ============================================================================
// Multi-Pass World-Only GPU Post-Processing Execution
// ============================================================================
static void RunWorldPostProcessPass(void* pDev, void* pDirectWorldTex) {
    if (!pDev || !g_config.enablePostProcessing) return;
    if (!EnsureShadersCreated(pDev)) return;

    __try {
        void** vt = *reinterpret_cast<void***>(pDev);
        if (!vt) return;

        auto fnGetRT       = reinterpret_cast<PFN_Dev_GetRenderTarget>(vt[D3D8VTable::Device_GetRenderTarget]);
        auto fnSetRT       = reinterpret_cast<PFN_Dev_SetRenderTarget>(vt[D3D8VTable::Device_SetRenderTarget]);
        auto fnGetDS       = reinterpret_cast<PFN_Dev_GetDepthStencil>(vt[D3D8VTable::Device_GetDepthStencilSurface]);
        auto fnCopyRects   = reinterpret_cast<PFN_Dev_CopyRects>(vt[D3D8VTable::Device_CopyRects]);
        auto fnGetVP       = reinterpret_cast<PFN_Dev_GetViewport>(vt[D3D8VTable::Device_GetViewport]);
        auto fnSetVP       = reinterpret_cast<PFN_Dev_SetViewport>(vt[D3D8VTable::Device_SetViewport]);
        auto fnGetRS       = reinterpret_cast<PFN_Dev_GetRenderState>(vt[D3D8VTable::Device_GetRenderState]);
        auto fnSetRS       = reinterpret_cast<PFN_Dev_SetRenderState>(vt[D3D8VTable::Device_SetRenderState]);
        auto fnGetTex      = reinterpret_cast<PFN_Dev_GetTexture>(vt[D3D8VTable::Device_GetTexture]);
        auto fnSetTex      = reinterpret_cast<PFN_Dev_SetTexture>(vt[D3D8VTable::Device_SetTexture]);
        auto fnGetTSS      = reinterpret_cast<PFN_Dev_GetTSS>(vt[D3D8VTable::Device_GetTextureStageState]);
        auto fnSetTSS      = reinterpret_cast<PFN_Dev_SetTSS>(vt[D3D8VTable::Device_SetTextureStageState]);
        auto fnDrawUP      = reinterpret_cast<PFN_Dev_DrawPrimitiveUP>(vt[D3D8VTable::Device_DrawPrimitiveUP]);
        auto fnGetVS       = reinterpret_cast<PFN_Dev_GetVertexShader>(vt[D3D8VTable::Device_GetVertexShader]);
        auto fnSetVS       = reinterpret_cast<PFN_Dev_SetVertexShader>(vt[D3D8VTable::Device_SetVertexShader]);
        auto fnGetStream   = reinterpret_cast<PFN_Dev_GetStreamSource>(vt[D3D8VTable::Device_GetStreamSource]);
        auto fnSetStream   = reinterpret_cast<PFN_Dev_SetStreamSource>(vt[D3D8VTable::Device_SetStreamSource]);
        auto fnGetIndices  = reinterpret_cast<PFN_Dev_GetIndices>(vt[D3D8VTable::Device_GetIndices]);
        auto fnSetIndices  = reinterpret_cast<PFN_Dev_SetIndices>(vt[D3D8VTable::Device_SetIndices]);
        auto fnGetPS       = reinterpret_cast<PFN_Dev_GetPixelShader>(vt[D3D8VTable::Device_GetPixelShader]);
        auto fnSetPS       = reinterpret_cast<PFN_Dev_SetPixelShader>(vt[D3D8VTable::Device_SetPixelShader]);
        auto fnSetPSConst  = reinterpret_cast<PFN_Dev_SetPSConstant>(vt[D3D8VTable::Device_SetPixelShaderConstant]);

        void* pBackBuf = nullptr;
        void* pDepthSurf = nullptr;
        if (FAILED(fnGetRT(pDev, &pBackBuf)) || !pBackBuf) return;
        fnGetDS(pDev, &pDepthSurf);

        D3D8SURFACE_DESC bbDesc = {};
        {
            void** svt = *reinterpret_cast<void***>(pBackBuf);
            auto fnSDesc = reinterpret_cast<PFN_Surf_GetDesc>(svt[D3D8VTable::Surface_GetDesc]);
            if (FAILED(fnSDesc(pBackBuf, &bbDesc)) || bbDesc.Width == 0 || bbDesc.Height == 0) {
                SafeReleaseCom(pDepthSurf);
                SafeReleaseCom(pBackBuf);
                return;
            }
        }

        // Check if pDirectWorldTex matches BackBuffer dimensions (zero-copy fast path!)
        void* pRawTex = nullptr;
        if (pDirectWorldTex) {
            void** tvt = *reinterpret_cast<void***>(pDirectWorldTex);
            auto fnTDesc = reinterpret_cast<PFN_Tex_GetLevelDesc>(tvt[D3D8VTable::Texture_GetLevelDesc]);
            D3D8SURFACE_DESC td = {};
            if (SUCCEEDED(fnTDesc(pDirectWorldTex, 0, &td)) &&
                td.Width == bbDesc.Width && td.Height == bbDesc.Height) {
                pRawTex = pDirectWorldTex;
            }
        }

        const GraphicsPresetParams pp = GetEffectivePresetParams();
        const bool wantAA        = pp.enableEdgeAA && (pp.edgeAAStrength > 0.001f);
        const bool wantBloom     = pp.enableBloom && (pp.bloomIntensity > 0.001f);
        const bool wantDualBloom = wantBloom && pp.enableDualScaleBloom;
        const bool needSceneCopy = (pRawTex == nullptr);

        if (!EnsureRenderTargets(pDev, bbDesc.Width, bbDesc.Height, bbDesc.Format,
                                 needSceneCopy, wantAA, wantBloom, wantDualBloom)) {
            SafeReleaseCom(pDepthSurf);
            SafeReleaseCom(pBackBuf);
            return;
        }

        if (needSceneCopy) {
            void* pSceneSurf = nullptr;
            void** tvt = *reinterpret_cast<void***>(g_sceneTex);
            auto fnGetSurf = reinterpret_cast<PFN_Tex_GetSurfaceLevel>(tvt[D3D8VTable::Texture_GetSurfaceLevel]);
            if (FAILED(fnGetSurf(g_sceneTex, 0, &pSceneSurf)) || !pSceneSurf) {
                SafeReleaseCom(pDepthSurf);
                SafeReleaseCom(pBackBuf);
                return;
            }
            HRESULT hrCopy = fnCopyRects(pDev, pBackBuf, nullptr, 0, pSceneSurf, nullptr);
            SafeReleaseCom(pSceneSurf);
            if (FAILED(hrCopy)) {
                SafeReleaseCom(pDepthSurf);
                SafeReleaseCom(pBackBuf);
                return;
            }
            pRawTex = g_sceneTex;
        }

        // Save ALL touched D3D8 states (CRITICAL: DrawPrimitiveUP unbinds StreamSource[0] in D3D8!)
        D3D8VIEWPORT savedVP = {};
        fnGetVP(pDev, &savedVP);
        DWORD savedVS = 0, savedPS = 0;
        fnGetVS(pDev, &savedVS);
        fnGetPS(pDev, &savedPS);
        void* savedVB = nullptr;
        UINT savedStride = 0;
        fnGetStream(pDev, 0, &savedVB, &savedStride);
        void* savedIB = nullptr;
        UINT savedBaseVtx = 0;
        fnGetIndices(pDev, &savedIB, &savedBaseVtx);
        void* savedTex0 = nullptr;
        fnGetTex(pDev, 0, &savedTex0);
        DWORD savedAddrU0 = 1, savedAddrV0 = 1;
        fnGetTSS(pDev, 0, D3D8TSS_ADDRESSU, &savedAddrU0);
        fnGetTSS(pDev, 0, D3D8TSS_ADDRESSV, &savedAddrV0);
        DWORD savedZEn = 0, savedZWr = 0, savedAT = 0, savedAB = 0;
        DWORD savedSrcBlend = 5, savedDstBlend = 6, savedCull = 1, savedLight = 0, savedFog = 0;
        fnGetRS(pDev, D3D8RS_ZENABLE,          &savedZEn);
        fnGetRS(pDev, D3D8RS_ZWRITEENABLE,     &savedZWr);
        fnGetRS(pDev, D3D8RS_ALPHATESTENABLE,  &savedAT);
        fnGetRS(pDev, D3D8RS_ALPHABLENDENABLE, &savedAB);
        fnGetRS(pDev, D3D8RS_SRCBLEND,         &savedSrcBlend);
        fnGetRS(pDev, D3D8RS_DESTBLEND,        &savedDstBlend);
        fnGetRS(pDev, D3D8RS_CULLMODE,         &savedCull);
        fnGetRS(pDev, D3D8RS_LIGHTING,         &savedLight);
        fnGetRS(pDev, D3D8RS_FOGENABLE,        &savedFog);

        fnSetRS(pDev, D3D8RS_ZENABLE,          0);
        fnSetRS(pDev, D3D8RS_ZWRITEENABLE,     0);
        fnSetRS(pDev, D3D8RS_ALPHATESTENABLE,  0);
        fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 0);
        fnSetRS(pDev, D3D8RS_CULLMODE,         1);
        fnSetRS(pDev, D3D8RS_LIGHTING,         0);
        fnSetRS(pDev, D3D8RS_FOGENABLE,        0);

        // Read live ambient darkness from Inquisitor.exe (FUN_004c7920 -> DAT_006fe704)
        uint8_t darknessByte = *reinterpret_cast<const uint8_t*>(ADDR_AMBIENT_DARKNESS);
        float nightFactor = pp.enableDynamicLantern ? GraphicsComputeNightFactor(darknessByte) : 0.0f;
        g_lastNightFactor = nightFactor;

        // Subtle organic torch/lantern flame flicker at night / dungeons
        float tSec = static_cast<float>(GetTickCount() & 0x000FFFFFu) * 0.001f;
        float flicker = g_config.lanternFlicker
            ? (sinf(tSec * 5.7f) * 0.018f + sinf(tSec * 13.3f) * 0.009f)
            : 0.0f;

        // Read active camera zoom for automatic zoom-out anti-shimmering
        CameraZoomState zSt = CameraZoomGetState();
        float curZoom = (zSt.enabled && zSt.inGameplay) ? zSt.effectiveZoom : 1.0f;

        GraphicsShaderConstants sc = GraphicsComputeShaderConstants(
            pp.enableSharpening ? pp.sharpenStrength : 0.0f,
            wantBloom ? pp.bloomIntensity : 0.0f,
            pp.bloomThreshold,
            pp.vibranceBoost,
            pp.contrastStrength,
            pp.enableVignette ? pp.vignetteStrength : 0.0f,
            pp.gothicWarmTint,
            pp.enableDynamicLantern ? pp.lanternStrength : 0.0f,
            nightFactor,
            flicker,
            wantAA ? pp.edgeAAStrength : 0.0f,
            curZoom);

        const float fW = static_cast<float>(bbDesc.Width);
        const float fH = static_cast<float>(bbDesc.Height);
        const float invW = 1.0f / fW;
        const float invH = 1.0f / fH;
        const float sx0 = -0.5f, sy0 = -0.5f, sx1 = fW - 0.5f, sy1 = fH - 0.5f;
        D3D8VIEWPORT fullVP = { 0, 0, bbDesc.Width, bbDesc.Height, 0.0f, 1.0f };

        // --- PASS 0: Edge-Aware Silhouette Anti-Aliasing & Zoom-Out Anti-Shimmer (pRawTex -> g_aaTex) ---
        void* pSceneTex = pRawTex;
        if (wantAA && g_aaTex) {
            void* pSurfAA = nullptr;
            void** vtAA = *reinterpret_cast<void***>(g_aaTex);
            auto fnGetSurfAA = reinterpret_cast<PFN_Tex_GetSurfaceLevel>(vtAA[D3D8VTable::Texture_GetSurfaceLevel]);
            if (SUCCEEDED(fnGetSurfAA(g_aaTex, 0, &pSurfAA)) && pSurfAA) {
                if (SUCCEEDED(fnSetRT(pDev, pSurfAA, nullptr))) {
                    static const float kAlphaOne[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
                    fnSetVP(pDev, &fullVP);
                    fnSetPS(pDev, g_psEdgeAA);
                    fnSetPSConst(pDev, 0, sc.edgeThresh, 1);
                    fnSetPSConst(pDev, 1, sc.edgeScale,  1);
                    fnSetPSConst(pDev, 2, kAlphaOne,     1);
                    for (DWORD s = 0; s < 5; ++s) {
                        fnSetTex(pDev, s, pRawTex);
                        SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_POINT);
                    }
                    fnSetTex(pDev, 5, nullptr);

                    const QuadVertex5 qAA[4] = {
                        { sx0, sy0, 0.0f, 1.0f,  0.0f, 0.0f,  0.0f - invW, 0.0f,  0.0f + invW, 0.0f,  0.0f, 0.0f - invH,  0.0f, 0.0f + invH },
                        { sx1, sy0, 0.0f, 1.0f,  1.0f, 0.0f,  1.0f - invW, 0.0f,  1.0f + invW, 0.0f,  1.0f, 0.0f - invH,  1.0f, 0.0f + invH },
                        { sx0, sy1, 0.0f, 1.0f,  0.0f, 1.0f,  0.0f - invW, 1.0f,  0.0f + invW, 1.0f,  0.0f, 1.0f - invH,  0.0f, 1.0f + invH },
                        { sx1, sy1, 0.0f, 1.0f,  1.0f, 1.0f,  1.0f - invW, 1.0f,  1.0f + invW, 1.0f,  1.0f, 1.0f - invH,  1.0f, 1.0f + invH }
                    };
                    fnSetVS(pDev, FVF_QUAD5);
                    fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qAA, sizeof(QuadVertex5));
                    pSceneTex = g_aaTex;
                }
                SafeReleaseCom(pSurfAA);
            }
        }

        // --- PASSES 1..5: Dual-Scale Soft Bloom (1/4 Tight Core + 1/8 Wide Atmospheric Halo) ---
        bool bloomReadyThisFrame = false;
        bool dualBloomUsed = false;
        if (wantBloom && g_bloomTexA && g_bloomTexB) {
            void* pSurfA = nullptr;
            void* pSurfB = nullptr;
            void** vtA = *reinterpret_cast<void***>(g_bloomTexA);
            void** vtB = *reinterpret_cast<void***>(g_bloomTexB);
            auto fnGetSurfA = reinterpret_cast<PFN_Tex_GetSurfaceLevel>(vtA[D3D8VTable::Texture_GetSurfaceLevel]);
            auto fnGetSurfB = reinterpret_cast<PFN_Tex_GetSurfaceLevel>(vtB[D3D8VTable::Texture_GetSurfaceLevel]);

            if (SUCCEEDED(fnGetSurfA(g_bloomTexA, 0, &pSurfA)) &&
                SUCCEEDED(fnGetSurfB(g_bloomTexB, 0, &pSurfB)) &&
                pSurfA && pSurfB) {
                const float bW = static_cast<float>(g_bloomW);
                const float bH = static_cast<float>(g_bloomH);
                const float invBW = 1.0f / bW;
                const float invBH = 1.0f / bH;
                const float bx0 = -0.5f, by0 = -0.5f, bx1q = bW - 0.5f, by1q = bH - 0.5f;
                D3D8VIEWPORT bloomVP = { 0, 0, g_bloomW, g_bloomH, 0.0f, 1.0f };

                static const float kBlurC0[4] = { 0.0625f, 0.0625f, 0.0625f, 0.0625f };
                static const float kBlurC1[4] = { 0.2500f, 0.2500f, 0.2500f, 0.2500f };
                static const float kBlurC2[4] = { 0.3750f, 0.3750f, 0.3750f, 1.0000f };

                // Pass 1: Bright Extract + 4-Tap Downsample (pSceneTex -> g_bloomTexA)
                for (DWORD s = 0; s < 6; ++s) fnSetTex(pDev, s, nullptr);
                if (SUCCEEDED(fnSetRT(pDev, pSurfA, nullptr))) {
                    fnSetVP(pDev, &bloomVP);
                    fnSetPS(pDev, g_psBright);
                    fnSetPSConst(pDev, 0, sc.lumaWeights,  1);
                    fnSetPSConst(pDev, 1, sc.brightThresh, 1);
                    fnSetPSConst(pDev, 2, sc.brightTint,   1);
                    for (DWORD s = 0; s < 4; ++s) {
                        fnSetTex(pDev, s, pSceneTex);
                        SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                    }

                    const QuadVertex4 qBright[4] = {
                        { bx0,  by0,  0.0f, 1.0f,  0.0f - invW, 0.0f - invH,  0.0f + invW, 0.0f - invH,  0.0f - invW, 0.0f + invH,  0.0f + invW, 0.0f + invH },
                        { bx1q, by0,  0.0f, 1.0f,  1.0f - invW, 0.0f - invH,  1.0f + invW, 0.0f - invH,  1.0f - invW, 0.0f + invH,  1.0f + invW, 0.0f + invH },
                        { bx0,  by1q, 0.0f, 1.0f,  0.0f - invW, 1.0f - invH,  0.0f + invW, 1.0f - invH,  0.0f - invW, 1.0f + invH,  0.0f + invW, 1.0f + invH },
                        { bx1q, by1q, 0.0f, 1.0f,  1.0f - invW, 1.0f - invH,  1.0f + invW, 1.0f - invH,  1.0f - invW, 1.0f + invH,  1.0f + invW, 1.0f + invH }
                    };
                    fnSetVS(pDev, FVF_QUAD4);
                    fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qBright, sizeof(QuadVertex4));

                    // Pass 2: 1/4 Tight H-Blur (g_bloomTexA -> g_bloomTexB)
                    for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                    if (SUCCEEDED(fnSetRT(pDev, pSurfB, nullptr))) {
                        fnSetVP(pDev, &bloomVP);
                        fnSetPS(pDev, g_psBlur5);
                        fnSetPSConst(pDev, 0, kBlurC0, 1);
                        fnSetPSConst(pDev, 1, kBlurC1, 1);
                        fnSetPSConst(pDev, 2, kBlurC2, 1);
                        for (DWORD s = 0; s < 5; ++s) {
                            fnSetTex(pDev, s, g_bloomTexA);
                            SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                        }

                        const float bx1 = invBW * 1.25f, bx2 = invBW * 2.50f;
                        const QuadVertex5 qBlurH[4] = {
                            { bx0,  by0,  0.0f, 1.0f,  0.0f - bx2, 0.0f,  0.0f - bx1, 0.0f,  0.0f, 0.0f,  0.0f + bx1, 0.0f,  0.0f + bx2, 0.0f },
                            { bx1q, by0,  0.0f, 1.0f,  1.0f - bx2, 0.0f,  1.0f - bx1, 0.0f,  1.0f, 0.0f,  1.0f + bx1, 0.0f,  1.0f + bx2, 0.0f },
                            { bx0,  by1q, 0.0f, 1.0f,  0.0f - bx2, 1.0f,  0.0f - bx1, 1.0f,  0.0f, 1.0f,  0.0f + bx1, 1.0f,  0.0f + bx2, 1.0f },
                            { bx1q, by1q, 0.0f, 1.0f,  1.0f - bx2, 1.0f,  1.0f - bx1, 1.0f,  1.0f, 1.0f,  1.0f + bx1, 1.0f,  1.0f + bx2, 1.0f }
                        };
                        fnSetVS(pDev, FVF_QUAD5);
                        fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qBlurH, sizeof(QuadVertex5));

                        // Pass 3: 1/4 Tight V-Blur (g_bloomTexB -> g_bloomTexA)
                        for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                        if (SUCCEEDED(fnSetRT(pDev, pSurfA, nullptr))) {
                            fnSetVP(pDev, &bloomVP);
                            for (DWORD s = 0; s < 5; ++s) {
                                fnSetTex(pDev, s, g_bloomTexB);
                                SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                            }

                            const float by1 = invBH * 1.25f, by2 = invBH * 2.50f;
                            const QuadVertex5 qBlurV[4] = {
                                { bx0,  by0,  0.0f, 1.0f,  0.0f, 0.0f - by2,  0.0f, 0.0f - by1,  0.0f, 0.0f,  0.0f, 0.0f + by1,  0.0f, 0.0f + by2 },
                                { bx1q, by0,  0.0f, 1.0f,  1.0f, 0.0f - by2,  1.0f, 0.0f - by1,  1.0f, 0.0f,  1.0f, 0.0f + by1,  1.0f, 0.0f + by2 },
                                { bx0,  by1q, 0.0f, 1.0f,  0.0f, 1.0f - by2,  0.0f, 1.0f - by1,  0.0f, 1.0f,  0.0f, 1.0f + by1,  0.0f, 1.0f + by2 },
                                { bx1q, by1q, 0.0f, 1.0f,  1.0f, 1.0f - by2,  1.0f, 1.0f - by1,  1.0f, 1.0f,  1.0f, 1.0f + by1,  1.0f, 1.0f + by2 }
                            };
                            fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qBlurV, sizeof(QuadVertex5));
                            bloomReadyThisFrame = true;

                            // Passes 4..5: Optional 1/8 Wide Atmospheric Halo + Additive Merge onto g_bloomTexA!
                            if (wantDualBloom && g_bloomSmallA && g_bloomSmallB) {
                                void* pSmallA = nullptr;
                                void* pSmallB = nullptr;
                                reinterpret_cast<PFN_Tex_GetSurfaceLevel>((*reinterpret_cast<void***>(g_bloomSmallA))[D3D8VTable::Texture_GetSurfaceLevel])(g_bloomSmallA, 0, &pSmallA);
                                reinterpret_cast<PFN_Tex_GetSurfaceLevel>((*reinterpret_cast<void***>(g_bloomSmallB))[D3D8VTable::Texture_GetSurfaceLevel])(g_bloomSmallB, 0, &pSmallB);

                                if (pSmallA && pSmallB) {
                                    const float sW = static_cast<float>(g_bloomSmallW);
                                    const float sH = static_cast<float>(g_bloomSmallH);
                                    const float invSW = 1.0f / sW;
                                    const float invSH = 1.0f / sH;
                                    const float wx0 = -0.5f, wy0 = -0.5f, wx1 = sW - 0.5f, wy1 = sH - 0.5f;
                                    D3D8VIEWPORT smallVP = { 0, 0, g_bloomSmallW, g_bloomSmallH, 0.0f, 1.0f };

                                    // Wide H-Blur + 2x downsample (g_bloomTexA -> g_bloomSmallB)
                                    for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                                    if (SUCCEEDED(fnSetRT(pDev, pSmallB, nullptr))) {
                                        fnSetVP(pDev, &smallVP);
                                        for (DWORD s = 0; s < 5; ++s) {
                                            fnSetTex(pDev, s, g_bloomTexA);
                                            SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                                        }
                                        const float hx1 = invSW * 1.4f, hx2 = invSW * 2.8f;
                                        const QuadVertex5 qWH[4] = {
                                            { wx0, wy0, 0.0f, 1.0f,  0.0f - hx2, 0.0f,  0.0f - hx1, 0.0f,  0.0f, 0.0f,  0.0f + hx1, 0.0f,  0.0f + hx2, 0.0f },
                                            { wx1, wy0, 0.0f, 1.0f,  1.0f - hx2, 0.0f,  1.0f - hx1, 0.0f,  1.0f, 0.0f,  1.0f + hx1, 0.0f,  1.0f + hx2, 0.0f },
                                            { wx0, wy1, 0.0f, 1.0f,  0.0f - hx2, 1.0f,  0.0f - hx1, 1.0f,  0.0f, 1.0f,  0.0f + hx1, 1.0f,  0.0f + hx2, 1.0f },
                                            { wx1, wy1, 0.0f, 1.0f,  1.0f - hx2, 1.0f,  1.0f - hx1, 1.0f,  1.0f, 1.0f,  1.0f + hx1, 1.0f,  1.0f + hx2, 1.0f }
                                        };
                                        fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qWH, sizeof(QuadVertex5));

                                        // Wide V-Blur (g_bloomSmallB -> g_bloomSmallA)
                                        for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                                        if (SUCCEEDED(fnSetRT(pDev, pSmallA, nullptr))) {
                                            fnSetVP(pDev, &smallVP);
                                            for (DWORD s = 0; s < 5; ++s) {
                                                fnSetTex(pDev, s, g_bloomSmallB);
                                                SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                                            }
                                            const float vy1 = invSH * 1.4f, vy2 = invSH * 2.8f;
                                            const QuadVertex5 qWV[4] = {
                                                { wx0, wy0, 0.0f, 1.0f,  0.0f, 0.0f - vy2,  0.0f, 0.0f - vy1,  0.0f, 0.0f,  0.0f, 0.0f + vy1,  0.0f, 0.0f + vy2 },
                                                { wx1, wy0, 0.0f, 1.0f,  1.0f, 0.0f - vy2,  1.0f, 0.0f - vy1,  1.0f, 0.0f,  1.0f, 0.0f + vy1,  1.0f, 0.0f + vy2 },
                                                { wx0, wy1, 0.0f, 1.0f,  0.0f, 1.0f - vy2,  0.0f, 1.0f - vy1,  0.0f, 1.0f,  0.0f, 1.0f + vy1,  0.0f, 1.0f + vy2 },
                                                { wx1, wy1, 0.0f, 1.0f,  1.0f, 1.0f - vy2,  1.0f, 1.0f - vy1,  1.0f, 1.0f,  1.0f, 1.0f + vy1,  1.0f, 1.0f + vy2 }
                                            };
                                            fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qWV, sizeof(QuadVertex5));

                                            // Additive merge of Wide 1/8 Halo onto Tight 1/4 Bloom (ONE + ONE hardware blend!)
                                            for (DWORD s = 0; s < 5; ++s) fnSetTex(pDev, s, nullptr);
                                            if (SUCCEEDED(fnSetRT(pDev, pSurfA, nullptr))) {
                                                static const float kWideC0[4] = { 0.0406f, 0.0406f, 0.0406f, 0.0406f }; // 0.65 * 1/16
                                                static const float kWideC1[4] = { 0.1625f, 0.1625f, 0.1625f, 0.1625f }; // 0.65 * 4/16
                                                static const float kWideC2[4] = { 0.2438f, 0.2438f, 0.2438f, 1.0000f }; // 0.65 * 6/16
                                                fnSetVP(pDev, &bloomVP);
                                                fnSetPSConst(pDev, 0, kWideC0, 1);
                                                fnSetPSConst(pDev, 1, kWideC1, 1);
                                                fnSetPSConst(pDev, 2, kWideC2, 1);
                                                fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 1);
                                                fnSetRS(pDev, D3D8RS_SRCBLEND,         D3D8BLEND_ONE);
                                                fnSetRS(pDev, D3D8RS_DESTBLEND,        D3D8BLEND_ONE);
                                                for (DWORD s = 0; s < 5; ++s) {
                                                    fnSetTex(pDev, s, g_bloomSmallA);
                                                    SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_LINEAR);
                                                }
                                                fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qBlurH, sizeof(QuadVertex5));
                                                fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 0);
                                                dualBloomUsed = true;
                                            }
                                        }
                                    }
                                }
                                SafeReleaseCom(pSmallA);
                                SafeReleaseCom(pSmallB);
                            }
                        }
                    }
                }
            }
            SafeReleaseCom(pSurfA);
            SafeReleaseCom(pSurfB);
        }

        // --- FINAL PASS: Master Composite onto BackBuffer ---
        for (DWORD s = 0; s < 6; ++s) fnSetTex(pDev, s, nullptr);
        fnSetRT(pDev, pBackBuf, pDepthSurf);
        fnSetVP(pDev, &fullVP);
        fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, 0);

        if (!bloomReadyThisFrame) {
            sc.bloomInt[0] = sc.bloomInt[1] = sc.bloomInt[2] = sc.bloomInt[3] = 0.0f;
        }

        fnSetPS(pDev, g_psComposite);
        fnSetPSConst(pDev, 0, sc.sharpen,     1);
        fnSetPSConst(pDev, 1, sc.bloomInt,    1);
        fnSetPSConst(pDev, 2, sc.lumaWeights, 1);
        fnSetPSConst(pDev, 3, sc.vibrance,    1);
        fnSetPSConst(pDev, 4, sc.contrast,    1);
        fnSetPSConst(pDev, 6, sc.radialDrop,  1);
        fnSetPSConst(pDev, 7, sc.centerGain,  1);

        for (DWORD s = 0; s < 5; ++s) {
            fnSetTex(pDev, s, pSceneTex);
            SetStageSampler(pDev, fnSetTSS, s, D3D8TEXF_POINT);
        }
        fnSetTex(pDev, 5, bloomReadyThisFrame ? g_bloomTexA : pSceneTex);
        SetStageSampler(pDev, fnSetTSS, 5, D3D8TEXF_LINEAR);

        const QuadVertex6 qComp[4] = {
            { sx0, sy0, 0.0f, 1.0f,
              0.0f, 0.0f,  0.0f - invW, 0.0f,  0.0f + invW, 0.0f,  0.0f, 0.0f - invH,  0.0f, 0.0f + invH,
              0.0f, 0.0f, 0.5f },
            { sx1, sy0, 0.0f, 1.0f,
              1.0f, 0.0f,  1.0f - invW, 0.0f,  1.0f + invW, 0.0f,  1.0f, 0.0f - invH,  1.0f, 0.0f + invH,
              1.0f, 0.0f, 0.5f },
            { sx0, sy1, 0.0f, 1.0f,
              0.0f, 1.0f,  0.0f - invW, 1.0f,  0.0f + invW, 1.0f,  0.0f, 1.0f - invH,  0.0f, 1.0f + invH,
              0.0f, 1.0f, 0.5f },
            { sx1, sy1, 0.0f, 1.0f,
              1.0f, 1.0f,  1.0f - invW, 1.0f,  1.0f + invW, 1.0f,  1.0f, 1.0f - invH,  1.0f, 1.0f + invH,
              1.0f, 1.0f, 0.5f }
        };
        fnSetVS(pDev, FVF_QUAD6_T5_3D);
        fnDrawUP(pDev, D3D8PT_TRIANGLESTRIP, 2, qComp, sizeof(QuadVertex6));

        // Restore EVERY touched D3D8 state cleanly for subsequent UI & next-frame rendering
        fnSetPS(pDev, savedPS);
        fnSetVS(pDev, savedVS);
        fnSetStream(pDev, 0, savedVB, savedStride);
        fnSetIndices(pDev, savedIB, savedBaseVtx);
        fnSetTex(pDev, 0, savedTex0);
        for (DWORD s = 1; s < 6; ++s) {
            fnSetTex(pDev, s, nullptr);
            fnSetTSS(pDev, s, D3D8TSS_COLOROP, D3D8TOP_DISABLE);
            fnSetTSS(pDev, s, D3D8TSS_ALPHAOP, D3D8TOP_DISABLE);
        }
        fnSetTSS(pDev, 0, D3D8TSS_MINFILTER, D3D8TEXF_POINT);
        fnSetTSS(pDev, 0, D3D8TSS_MAGFILTER, D3D8TEXF_POINT);
        fnSetTSS(pDev, 0, D3D8TSS_MIPFILTER, D3D8TEXF_NONE);
        fnSetTSS(pDev, 0, D3D8TSS_ADDRESSU,  savedAddrU0);
        fnSetTSS(pDev, 0, D3D8TSS_ADDRESSV,  savedAddrV0);

        fnSetRS(pDev, D3D8RS_ZENABLE,          savedZEn);
        fnSetRS(pDev, D3D8RS_ZWRITEENABLE,     savedZWr);
        fnSetRS(pDev, D3D8RS_ALPHATESTENABLE,  savedAT);
        fnSetRS(pDev, D3D8RS_ALPHABLENDENABLE, savedAB);
        fnSetRS(pDev, D3D8RS_SRCBLEND,         savedSrcBlend);
        fnSetRS(pDev, D3D8RS_DESTBLEND,        savedDstBlend);
        fnSetRS(pDev, D3D8RS_CULLMODE,         savedCull);
        fnSetRS(pDev, D3D8RS_LIGHTING,         savedLight);
        fnSetRS(pDev, D3D8RS_FOGENABLE,        savedFog);
        fnSetVP(pDev, &savedVP);

        // Synchronize ALL internal engine D3D8 state caches!
        *reinterpret_cast<uint32_t*>(ADDR_RENDER_MODE_STATE)    = 0u;
        *reinterpret_cast<uint32_t*>(ADDR_CACHED_STREAM0_VB)    = 0u;
        *reinterpret_cast<uint32_t*>(ADDR_CACHED_TEX0)          = 0u;
        *reinterpret_cast<uint32_t*>(ADDR_CACHED_VERTEX_SHADER) = savedVS;

        SafeReleaseCom(savedTex0);
        SafeReleaseCom(savedIB);
        SafeReleaseCom(savedVB);
        SafeReleaseCom(pDepthSurf);
        SafeReleaseCom(pBackBuf);

        g_framesProcessed++;
        if (!g_pipelineLoggedOnce) {
            g_pipelineLoggedOnce = true;
            LogInfo("[Graphics] World-only GPU remaster active! Preset=%s (%ux%u, ZeroCopy=%d, EdgeAA=%d, DualBloom=%d[%ux%u+%ux%u], Lantern=%d[night=%.2f])",
                    pp.name, bbDesc.Width, bbDesc.Height,
                    needSceneCopy ? 0 : 1,
                    (pSceneTex == g_aaTex) ? 1 : 0,
                    dualBloomUsed ? 1 : 0, g_bloomW, g_bloomH, g_bloomSmallW, g_bloomSmallH,
                    pp.enableDynamicLantern ? 1 : 0, nightFactor);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("[Graphics] Exception in GPU post-process pass - disabling post-process for safety.");
        g_shadersReady = false;
        g_shadersAttempted = true;
    }
}

// ============================================================================
// World Render Filtering & Post-World Composite Hooks
// ============================================================================
static void SetStage0FilterSEH(DWORD filter, bool setAniso) {
    void* pDev = *reinterpret_cast<void**>(ADDR_D3D_DEVICE);
    if (!pDev) return;
    __try {
        void** vt = *reinterpret_cast<void***>(pDev);
        if (!vt) return;
        auto fnSetTSS = reinterpret_cast<PFN_Dev_SetTSS>(vt[D3D8VTable::Device_SetTextureStageState]);
        fnSetTSS(pDev, 0, D3D8TSS_MINFILTER, filter);
        fnSetTSS(pDev, 0, D3D8TSS_MAGFILTER, filter);
        if (setAniso) {
            fnSetTSS(pDev, 0, D3D8TSS_MAXANISOTROPY, 8u);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void __fastcall Hook_RenderWorld(void* mapViewThis, void* unusedEdx, int a, int b) {
    const bool useBilinear = g_runtimeEnabled && g_config.enableGraphicsEnhancements && g_config.worldBilinearFiltering;
    if (useBilinear) {
        SetStage0FilterSEH(D3D8TEXF_LINEAR, true);
    }
    auto fnOrig = reinterpret_cast<PFN_MapViewRender>(ADDR_ORIG_MAPVIEW_RENDER);
    fnOrig(mapViewThis, unusedEdx, a, b);
    if (useBilinear) {
        SetStage0FilterSEH(D3D8TEXF_POINT, false);
    }
}

static void __fastcall Hook_AfterWorldComposite(void* appThis, void* unusedEdx) {
    auto fnOrigMB = reinterpret_cast<PFN_MotionBlurComposite>(ADDR_ORIG_MOTION_BLUR);
    if (!g_runtimeEnabled || !g_config.enableGraphicsEnhancements) {
        fnOrigMB(appThis, unusedEdx);
        return;
    }

    SetStage0FilterSEH(D3D8TEXF_POINT, false);

    void* pDirectWorldTex = nullptr;
    bool didCleanBlit = false;

    if (appThis) {
        int* pCurIdx = reinterpret_cast<int*>(reinterpret_cast<BYTE*>(appThis) + 0xB94);
        int curIdx = *pCurIdx;
        if (curIdx == 0 || curIdx == 1) {
            void** pCurRttSlot = reinterpret_cast<void**>(reinterpret_cast<BYTE*>(appThis) + 0xB8C + curIdx * 4);
            void* pCurRttObj = pCurRttSlot ? *pCurRttSlot : nullptr;
            if (pCurRttObj && *reinterpret_cast<BYTE*>(reinterpret_cast<BYTE*>(pCurRttObj) + 8) != 0) {
                pDirectWorldTex = *reinterpret_cast<void**>(reinterpret_cast<BYTE*>(pCurRttObj) + 0x28);
            }

            if (g_config.disableMotionBlurGhosting && pCurRttSlot && *pCurRttSlot) {
                auto fnBlit = reinterpret_cast<PFN_BlitRttToBackBuffer>(ADDR_ORIG_BLIT_RTT);
                fnBlit(pCurRttSlot, 0);
                *pCurIdx = (curIdx == 0) ? 1 : 0;
                didCleanBlit = true;
            }
        }
    }

    if (!didCleanBlit) {
        fnOrigMB(appThis, unusedEdx);
        pDirectWorldTex = nullptr;
    }

    if (g_config.enablePostProcessing) {
        void* pDev = *reinterpret_cast<void**>(ADDR_D3D_DEVICE);
        if (!pDev) pDev = g_device;
        RunWorldPostProcessPass(pDev, pDirectWorldTex);
    }
}

static void ApplyVertexBufferBatchBoost() {
    if (!g_config.enableGraphicsEnhancements || !g_config.optimizeVertexBufferBatching) return;
    if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != ADDR_EXE_BASE) return;
    uint32_t target = g_config.vertexBufferBatchSize;
    if (target < 32u) target = 32u;
    if (target > 4096u) target = 4096u;
    uint32_t* pFlush = reinterpret_cast<uint32_t*>(ADDR_VB_FLUSH_NUM_VERTS);
    if (*pFlush > 0u && *pFlush < target) {
        uint32_t oldVal = *pFlush;
        *pFlush = target;
        LogInfo("[Graphics] Raised VertexBufferFlushNumVertices: %u -> %u vertices/flush.", oldVal, target);
    }
}

// ============================================================================
// Public Lifecycle API
// ============================================================================
void GraphicsEnhancementsInit() {
    if (g_gfxInit) return;
    g_gfxInit = true;
    g_runtimeEnabled = g_config.enableGraphicsEnhancements;
    g_activePreset   = g_config.graphicsPreset % static_cast<uint32_t>(GraphicsPreset::Count);
    if (!g_config.enableGraphicsEnhancements) {
        LogInfo("[Graphics] Native graphics enhancements disabled in INI.");
        return;
    }

    if (IsReadableAndMatches(ADDR_WORLD_RENDER_SIG, kSigWorldRender, sizeof(kSigWorldRender))) {
        g_patchedWorld = PatchRelCall(ADDR_WORLD_RENDER_CALL, reinterpret_cast<void*>(&Hook_RenderWorld), g_savedWorldCall);
    }
    if (IsReadableAndMatches(ADDR_AFTER_WORLD_SIG, kSigAfterWorld, sizeof(kSigAfterWorld))) {
        g_patchedAfterWorld = PatchRelCall(ADDR_AFTER_WORLD_CALL, reinterpret_cast<void*>(&Hook_AfterWorldComposite), g_savedAfterWorldCall);
    }
    if (g_config.antiMagentaEdgeDilation) {
        if (IsReadableAndMatches(ADDR_TEXLOAD_MEM_SIG, kSigTexLoadMem, sizeof(kSigTexLoadMem))) {
            g_patchedTexMem = PatchRelCall(ADDR_TEXLOAD_MEM_CALL, reinterpret_cast<void*>(&Naked_PostLoadConvertTexture), g_savedTexMemCall);
        }
        if (IsReadableAndMatches(ADDR_TEXLOAD_FILE_SIG, kSigTexLoadFile, sizeof(kSigTexLoadFile))) {
            g_patchedTexFile = PatchRelCall(ADDR_TEXLOAD_FILE_CALL, reinterpret_cast<void*>(&Naked_PostLoadConvertTexture), g_savedTexFileCall);
        }
        if (IsReadableAndMatches(ADDR_SET_COLORKEY_SIG, kSigSetColorKey, sizeof(kSigSetColorKey))) {
            g_patchedColorKey = PatchRelCall(ADDR_SET_COLORKEY_CALL, reinterpret_cast<void*>(&Naked_PostSetColorKey), g_savedColorKeyCall);
        }
        if (IsReadableAndMatches(ADDR_SIMPLETEX_INIT_SIG, kSigSimpleTexInit, sizeof(kSigSimpleTexInit))) {
            g_patchedSimpleTex = PatchRelCall(ADDR_SIMPLETEX_INIT_CALL, reinterpret_cast<void*>(&Naked_PreSimpleTexInit), g_savedSimpleTexCall);
        }
    }

    g_hooksInstalled = g_patchedWorld || g_patchedAfterWorld;
    LogInfo("[Graphics] Native D3D8 Graphics Remaster initialized! Preset=%s Hooks=(World:%d PostFX:%d TexMem:%d TexFile:%d ColorKey:%d SimpleTex:%d) Bilinear=%d NoGhost=%d EdgeAA=%d(%.2f) DualBloom=%d(%.2f) Lantern=%d(%.2f) Toggle=0x%02X(Shift=Preset)",
            GraphicsPresetToName(g_activePreset),
            g_patchedWorld ? 1 : 0, g_patchedAfterWorld ? 1 : 0,
            g_patchedTexMem ? 1 : 0, g_patchedTexFile ? 1 : 0,
            g_patchedColorKey ? 1 : 0, g_patchedSimpleTex ? 1 : 0,
            g_config.worldBilinearFiltering ? 1 : 0,
            g_config.disableMotionBlurGhosting ? 1 : 0,
            g_config.enableEdgeAA ? 1 : 0, g_config.edgeAAStrength,
            g_config.enableDualScaleBloom ? 1 : 0, g_config.bloomIntensity,
            g_config.enableDynamicLantern ? 1 : 0, g_config.lanternStrength,
            g_config.graphicsToggleKey);
}

void GraphicsEnhancementsShutdown() {
    if (!g_gfxInit) return;
    ReleaseRenderTargets();
    ReleaseShaders(g_device);
    if (g_patchedWorld)      { RestoreBytes5(ADDR_WORLD_RENDER_CALL,  g_savedWorldCall);      g_patchedWorld = false; }
    if (g_patchedAfterWorld) { RestoreBytes5(ADDR_AFTER_WORLD_CALL,   g_savedAfterWorldCall); g_patchedAfterWorld = false; }
    if (g_patchedTexMem)     { RestoreBytes5(ADDR_TEXLOAD_MEM_CALL,   g_savedTexMemCall);     g_patchedTexMem = false; }
    if (g_patchedTexFile)    { RestoreBytes5(ADDR_TEXLOAD_FILE_CALL,  g_savedTexFileCall);    g_patchedTexFile = false; }
    if (g_patchedColorKey)   { RestoreBytes5(ADDR_SET_COLORKEY_CALL,  g_savedColorKeyCall);   g_patchedColorKey = false; }
    if (g_patchedSimpleTex)  { RestoreBytes5(ADDR_SIMPLETEX_INIT_CALL,g_savedSimpleTexCall);  g_patchedSimpleTex = false; }
    g_hooksInstalled = false;
    g_device = nullptr;
    g_gfxInit = false;
}

void GraphicsEnhancementsOnDeviceCreated(void* pDevice, UINT /*backBufW*/, UINT /*backBufH*/) {
    g_device = pDevice;
    g_shadersAttempted = false;
    g_shadersReady = false;
    g_pipelineLoggedOnce = false;
    ApplyVertexBufferBatchBoost();
}

void GraphicsEnhancementsOnBeforeReset() {
    ReleaseRenderTargets();
}

void GraphicsEnhancementsOnAfterReset(void* pDevice, UINT /*backBufW*/, UINT /*backBufH*/) {
    g_device = pDevice;
    g_pipelineLoggedOnce = false;
    ApplyVertexBufferBatchBoost();
}

void GraphicsEnhancementsOnDeviceRelease(void* pDevice) {
    if (pDevice == g_device) {
        ReleaseRenderTargets();
        ReleaseShaders(pDevice);
        g_device = nullptr;
    }
}

void GraphicsEnhancementsOnPresent(HWND gameHwnd) {
    if (!g_gfxInit || !g_config.enableGraphicsEnhancements || g_config.graphicsToggleKey == 0) return;
    if (gameHwnd && GetForegroundWindow() != gameHwnd) {
        g_toggleKeyWasDown = false;
        return;
    }
    bool down = (GetAsyncKeyState(static_cast<int>(g_config.graphicsToggleKey)) & 0x8000) != 0;
    if (down && !g_toggleKeyWasDown) {
        bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        if (shiftDown) {
            GraphicsEnhancementsCyclePreset();
        } else {
            GraphicsEnhancementsToggleRuntime();
        }
    }
    g_toggleKeyWasDown = down;
}

bool GraphicsEnhancementsIsRuntimeEnabled() {
    return g_runtimeEnabled && g_config.enableGraphicsEnhancements;
}

void GraphicsEnhancementsToggleRuntime() {
    g_runtimeEnabled = !g_runtimeEnabled;
    char msg[160];
    if (g_runtimeEnabled) {
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                    "F8: GRAPHICS ON [%s] (SHIFT+F8 = NEXT PRESET)",
                    GraphicsPresetToName(g_activePreset));
    } else {
        _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                    "F8: GRAPHICS OFF (VANILLA RENDERING)");
    }
    LogInfo("[Graphics] Live F8 toggle -> %s (Preset=%s, DilatedTex=%u, Frames=%u)",
            g_runtimeEnabled ? "ON" : "OFF",
            GraphicsPresetToName(g_activePreset), g_dilatedTextureCount, g_framesProcessed);
    MemoryGuardTriggerAlertBanner(msg, 3500, false);
}

void GraphicsEnhancementsCyclePreset() {
    if (!g_runtimeEnabled) {
        g_runtimeEnabled = true;
    } else {
        g_activePreset = (g_activePreset + 1u) % static_cast<uint32_t>(GraphicsPreset::Count);
    }
    char msg[160];
    _snprintf_s(msg, sizeof(msg), _TRUNCATE,
                "SHIFT+F8: PRESET [%u/4] %s",
                g_activePreset + 1u, GraphicsPresetToName(g_activePreset));
    LogInfo("[Graphics] Live Shift+F8 preset -> %u (%s)", g_activePreset, GraphicsPresetToName(g_activePreset));
    MemoryGuardTriggerAlertBanner(msg, 3500, false);
}

GraphicsStatus GraphicsEnhancementsGetStatus() {
    const GraphicsPresetParams pp = GetEffectivePresetParams();
    GraphicsStatus st = {};
    st.hooksInstalled       = g_hooksInstalled;
    st.runtimeEnabled       = GraphicsEnhancementsIsRuntimeEnabled();
    st.shadersReady         = g_shadersReady;
    st.bilinearActive       = st.runtimeEnabled && g_config.worldBilinearFiltering;
    st.postProcessActive    = st.runtimeEnabled && g_config.enablePostProcessing && g_shadersReady;
    st.bloomActive          = st.postProcessActive && pp.enableBloom && (pp.bloomIntensity > 0.001f);
    st.dualScaleBloomActive = st.bloomActive && pp.enableDualScaleBloom;
    st.edgeAAActive         = st.postProcessActive && pp.enableEdgeAA && (pp.edgeAAStrength > 0.001f);
    st.dynamicLanternActive = st.postProcessActive && pp.enableDynamicLantern && (pp.lanternStrength > 0.001f);
    st.motionBlurDisabled   = st.runtimeEnabled && g_config.disableMotionBlurGhosting;
    st.activePreset         = g_activePreset;
    st.activePresetName     = GraphicsPresetToName(g_activePreset);
    st.currentNightFactor   = g_lastNightFactor;
    st.dilatedTextureCount  = g_dilatedTextureCount;
    st.framesProcessed      = g_framesProcessed;
    return st;
}

#endif // !GRAPHICS_UNIT_TEST
