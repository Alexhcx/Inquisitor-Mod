#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "d3d8_types.h"
#include "memory_guard.h"

struct D3D8StatsSnapshot {
    uint32_t liveTextures = 0;
    uint64_t liveTextureBytes = 0;
    uint32_t liveBuffers = 0;
    uint64_t liveBufferBytes = 0;
    uint32_t liveSurfaces = 0;
    uint64_t liveSurfaceBytes = 0;
    uint32_t totalTexturesCreated = 0;
    uint32_t totalEvictions = 0;
};

void HudInit();
void HudSetVisible(bool visible);
bool HudIsVisible();
void HudToggleVisible();

// Renders compact telemetry bar + critical alert banner using ONLY IDirect3DDevice8::Clear
// (zero render-state changes, zero vertex buffers, works in fullscreen and windowed modes).
void HudRenderOnBackBuffer(void* pDevice,
                           PFN_Device_Clear fnClear,
                           UINT backBufferWidth,
                           UINT backBufferHeight,
                           const MemoryHealthSnapshot& mem,
                           const D3D8StatsSnapshot& d3d);
