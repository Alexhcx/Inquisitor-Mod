#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

struct EngineCacheStats {
    bool     valid = false;
    uint32_t charGfxLimitBytes = 0;
    uint32_t charGfxCurrentBytes = 0;
    uint32_t cache2LimitBytes = 0;
    uint32_t cache3LimitBytes = 0;
};

// Verifies exact Inquisitor.exe v1.10.18 binary signature and applies runtime bug fixes.
void EnginePatchesInit();
void EnginePatchesShutdown();

bool EnginePatchesIsVerifiedInquisitor();
bool EnginePatchesIsZCombine2Patched();
bool EnginePatchesIsUncachedCharGfxPatched();
bool EnginePatchesIsIdentificationPatched();
bool EnginePatchesIsDivineStrikePatched();
EngineCacheStats EnginePatchesReadCacheStats();
