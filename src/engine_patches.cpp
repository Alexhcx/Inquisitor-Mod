#include "engine_patches.h"
#include "config.h"
#include "logger.h"
#include <cstring>

// Verified via Ghidra 12.2 on Inquisitor.exe v1.10.18 (ImageBase 0x00400000, non-ASLR):
//
// FIX #1 (Permanent D3D8 Texture +1 refCount Leak in ZCombine2 @ FUN_0058bc50):
//   FUN_0058bc50 constructs a new SimpleTexD3D8Standalone via FUN_004184f0 -> FUN_00408340
//   which already initializes refCount (+8) = 1.
//   Immediately afterward, at VA 0x0058C98F..0x0058C9A3, returning it inside SmartPtr<Bitmap>
//   increments refCount AGAIN (+1 -> 2!), preventing refCount from ever reaching 0.
//
// Exact 21-byte code sequence at RVA 0x0018C98F (VA 0x0058C98F):
//   0058c98f: 8B 95 F0 FD FF FF   MOV EDX, [EBP - 0x210]
//   0058c995: 8B 42 04            MOV EAX, [EDX + 4]
//   0058c998: 83 C0 01            ADD EAX, 1          <-- patch immediate byte (+11) 0x01 -> 0x00
//   0058c99b: 8B 8D F0 FD FF FF   MOV ECX, [EBP - 0x210]
//   0058c9a1: 89 41 04            MOV [ECX + 4], EAX
//
// FIX #3 (Massive Weapon-Swap / Equipment Leak in CharGfxType ctor @ FUN_005bc180):
//   FUN_0059e470 (CharacterGfxCreator2) creates dynamic CharGfxType objects via FUN_005bc180
//   and NEVER inserts them into the global CharGfxType cache (DAT_006ffa9c).
//   However, FUN_005bc180 sets CharGfxType::m_bNotCached (+0x150) = BL (0) at VA 0x005BC24E!
//   When CharacterGfx::~CharacterGfx (FUN_0059e7e0) runs on weapon swap (W) or temporary
//   build cleanup, it checks (+0x150 == 0) and tries to evict it from DAT_006ffa9c (where it
//   does not exist!) instead of calling FUN_0049ce10(0) to destroy it — permanently leaking
//   the entire CharGfxType + all ~1,500-5,000 composited D3D8 textures on EVERY weapon swap!
//
// Exact 27-byte code sequence at RVA 0x001BC23F (VA 0x005BC23F):
//   005bc23f: B9 08 00 00 00           MOV ECX, 8          (CL = 8, non-zero!)
//   005bc244: 88 4C 24 20              MOV [ESP + 0x20], CL
//   005bc248: 89 9E 4C 01 00 00        MOV [ESI + 0x14C], EBX
//   005bc24e: 88 9E 50 01 00 00        MOV [ESI + 0x150], BL <-- patch ModRM (+16) 0x9E (BL) -> 0x8E (CL)
//   005bc254: C7 86 54 01 00 00 ...    MOV [ESI + 0x154], -1

static constexpr uintptr_t RVA_ZCOMBINE2_SIG         = 0x0018C98Fu;
static constexpr size_t    ZCOMBINE2_PATCH_OFFSET    = 11; // 0x0058C99A

static const BYTE kExpectedZCombine2Bytes[21] = {
    0x8B, 0x95, 0xF0, 0xFD, 0xFF, 0xFF,
    0x8B, 0x42, 0x04,
    0x83, 0xC0, 0x01,
    0x8B, 0x8D, 0xF0, 0xFD, 0xFF, 0xFF,
    0x89, 0x41, 0x04
};

static constexpr uintptr_t RVA_CHARGFX_NOTCACHED_SIG    = 0x001BC23Fu;
static constexpr size_t    CHARGFX_NOTCACHED_OFFSET     = 16; // 0x005BC24F

static const BYTE kExpectedCharGfxNotCachedBytes[27] = {
    0xB9, 0x08, 0x00, 0x00, 0x00,
    0x88, 0x4C, 0x24, 0x20,
    0x89, 0x9E, 0x4C, 0x01, 0x00, 0x00,
    0x88, 0x9E, 0x50, 0x01, 0x00, 0x00,
    0xC7, 0x86, 0x54, 0x01, 0x00, 0x00
};

// FIX #4 (Identification Skill Rank 1 Dead-Code Bug @ FUN_0047dfc0, VA 0x0047E021):
//   FUN_0047dfc0 fetches Identification (0x66) rank via FUN_00485fd0 (0=None, 1=Novice, 2=Adept, 3=Expert, 4=Master)
//   and immediately checks `if (rank <= 1) return 0;` (`CMP [EBP-0x10], 1; JA`), making Rank 1 (levels 1-5)
//   completely non-functional and rendering the downstream `if (itemType == 4 && rank < 2)` potion check unreachable.
//   Patching immediate 0x01 -> 0x00 restores Rank 1 for basic items while preserving Rank 2/3/4 tier gating.
static constexpr uintptr_t RVA_IDENT_RANK1_SIG    = 0x0007E011u;
static constexpr size_t    IDENT_RANK1_OFFSET     = 19; // VA 0x0047E024 (0x01 -> 0x00)

static const BYTE kExpectedIdentRank1Bytes[24] = {
    0x6A, 0x66,
    0x8B, 0x4D, 0xEC,
    0xE8, 0xB5, 0x7F, 0x00, 0x00,
    0x0F, 0xB6, 0xC0,
    0x89, 0x45, 0xF0,
    0x83, 0x7D, 0xF0, 0x01,
    0x77, 0x07,
    0x32, 0xC0
};

// FIX #5A (Divine Strike Rank 3 Dead-Code Bug @ FUN_0043d680, VA 0x0043E236):
//   Rank 3 (Expert, lvl 11+) computes `(pDefender->Level - pDefender->Level)` (`MOV ECX, [EBP-0x4C]; MOV EDX, [EBP-0x4C]`)
//   which is ALWAYS 0, completely disabling the Rank 3 crit-chance bonus against higher-level enemies.
//   Patching [EBP-0x4C] (0xB4) -> [EBP-0x18] (0xE8 = pAttacker, already verified non-null at 0x0043E192)
//   computes `(pDefender->Level - pAttacker->Level)`, matching sister skill Swiftness (0x60) at line 235.
static constexpr uintptr_t RVA_DIVINE_R3_SIG      = 0x0003E22Du;
static constexpr size_t    DIVINE_R3_OFFSET       = 11; // VA 0x0043E238 (0xB4 -> 0xE8)

static const BYTE kExpectedDivineR3Bytes[28] = {
    0x83, 0x7D, 0xAC, 0x00,
    0x7E, 0x36,
    0x8B, 0x4D, 0xB4,
    0x8B, 0x55, 0xB4,
    0x8B, 0x81, 0xB4, 0x00, 0x00, 0x00,
    0x2B, 0x82, 0xB4, 0x00, 0x00, 0x00,
    0x0F, 0xAF, 0x45, 0xAC
};

// FIX #5B (Divine Strike Rank 4 Stun Overwrite Bug @ FUN_0043d680, VA 0x0043F57C):
//   Base critical stun duration is initialized to 500 ms ([EBP-0x58] = 0x1F4).
//   Rank 4 (Master, lvl 16+) computes `((skillLevel - 15) * 1000) / 2` and executes `MOV [EBP-0x58], EAX` (0x89 0x45 0xA8),
//   overwriting 500 ms instead of adding to it (yielding +0 ms bonus at level 16!).
//   Patching opcode 0x89 (MOV) -> 0x01 (ADD) makes Rank 4 add +500 ms per Master point (1.0s at lvl 16 .. 3.0s at lvl 20).
static constexpr uintptr_t RVA_DIVINE_R4_SIG      = 0x0003F56Bu;
static constexpr size_t    DIVINE_R4_OFFSET       = 17; // VA 0x0043F57C (0x89 -> 0x01)

static const BYTE kExpectedDivineR4Bytes[24] = {
    0x8B, 0x85, 0x18, 0xFE, 0xFF, 0xFF,
    0x69, 0xC0, 0xE8, 0x03, 0x00, 0x00,
    0x99,
    0x2B, 0xC2,
    0xD1, 0xF8,
    0x89, 0x45, 0xA8,
    0x6A, 0x00, 0x6A, 0x00
};

// Verified data globals in Inquisitor.exe v1.10.18 (from FUN_0049a4a0 / FUN_0049a5c0):
static constexpr uintptr_t RVA_CHARGFX_CACHE_LIMIT  = 0x002E9D50u; // DAT_006e9d50
static constexpr uintptr_t RVA_CHARGFX_CACHE_CUR    = 0x002FFAACu; // DAT_006ffaac
static constexpr uintptr_t RVA_CACHE2_LIMIT         = 0x002E9E90u; // DAT_006e9e90
static constexpr uintptr_t RVA_CACHE3_LIMIT         = 0x002E9E84u; // DAT_006e9e84

static uintptr_t g_exeBase = 0;
static bool      g_verifiedInquisitor = false;
static bool      g_zcombine2Patched = false;
static bool      g_uncachedCharGfxPatched = false;
static bool      g_identRank1Patched = false;
static bool      g_divineR3Patched = false;
static bool      g_divineR4Patched = false;

static bool IsReadableMemory(const void* addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr);
    uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + len) <= regionEnd;
}

static bool PatchSingleByte(BYTE* addr, BYTE newVal) {
    DWORD oldProt = 0;
    if (!VirtualProtect(addr, 1, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    *addr = newVal;
    VirtualProtect(addr, 1, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), addr, 1);
    return true;
}

void EnginePatchesInit() {
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    g_exeBase = reinterpret_cast<uintptr_t>(hExe);

    BYTE* sig1 = reinterpret_cast<BYTE*>(g_exeBase + RVA_ZCOMBINE2_SIG);
    BYTE* sig2 = reinterpret_cast<BYTE*>(g_exeBase + RVA_CHARGFX_NOTCACHED_SIG);
    if (!IsReadableMemory(sig1, sizeof(kExpectedZCombine2Bytes)) ||
        !IsReadableMemory(sig2, sizeof(kExpectedCharGfxNotCachedBytes))) {
        LogInfo("[EnginePatches] Target executable does not match Inquisitor.exe layout (skipping binary patches).");
        return;
    }

    bool match1 = (memcmp(sig1, kExpectedZCombine2Bytes, sizeof(kExpectedZCombine2Bytes)) == 0);
    bool match2 = (memcmp(sig2, kExpectedCharGfxNotCachedBytes, sizeof(kExpectedCharGfxNotCachedBytes)) == 0);
    if (!match1 || !match2) {
        LogWarn("[EnginePatches] Signature check failed (match1=%d, match2=%d) - skipping binary patches for safety.",
                match1, match2);
        return;
    }

    g_verifiedInquisitor = true;
    LogInfo("[EnginePatches] Verified Inquisitor.exe v1.10.18 signatures (ZCombine2 + CharGfxType)!");

    if (g_config.fixZCombine2RefCountLeak) {
        BYTE* p1 = sig1 + ZCOMBINE2_PATCH_OFFSET;
        if (PatchSingleByte(p1, 0x00)) {
            g_zcombine2Patched = true;
            LogInfo("[EnginePatches] APPLIED FIX #1: ZCombine2 SimpleTexD3D8Standalone +1 refCount leak patched at 0x%p (0x01 -> 0x00)!", p1);
        } else {
            LogError("[EnginePatches] VirtualProtect failed for Fix #1 (err=%lu)", GetLastError());
        }
    }

    if (g_config.fixUncachedCharGfxTypeLeak) {
        BYTE* p2 = sig2 + CHARGFX_NOTCACHED_OFFSET;
        if (PatchSingleByte(p2, 0x8E)) {
            g_uncachedCharGfxPatched = true;
            LogInfo("[EnginePatches] APPLIED FIX #3: Uncached CharGfxType weapon-swap leak patched at 0x%p (0x9E BL -> 0x8E CL)!", p2);
        } else {
            LogError("[EnginePatches] VirtualProtect failed for Fix #3 (err=%lu)", GetLastError());
        }
    }

    if (g_config.fixIdentificationRank1Bug) {
        BYTE* sigIdent = reinterpret_cast<BYTE*>(g_exeBase + RVA_IDENT_RANK1_SIG);
        if (IsReadableMemory(sigIdent, sizeof(kExpectedIdentRank1Bytes)) &&
            memcmp(sigIdent, kExpectedIdentRank1Bytes, sizeof(kExpectedIdentRank1Bytes)) == 0) {
            BYTE* pIdent = sigIdent + IDENT_RANK1_OFFSET;
            if (PatchSingleByte(pIdent, 0x00)) {
                g_identRank1Patched = true;
                LogInfo("[EnginePatches] APPLIED FIX #4: Identification Rank 1 dead-code bug patched at 0x%p (0x01 -> 0x00)!", pIdent);
            } else {
                LogError("[EnginePatches] VirtualProtect failed for Fix #4 (err=%lu)", GetLastError());
            }
        } else {
            LogWarn("[EnginePatches] Identification signature mismatch at 0x%p - skipping Fix #4.", sigIdent);
        }
    }

    if (g_config.fixDivineStrikeBugs) {
        BYTE* sigR3 = reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_R3_SIG);
        if (IsReadableMemory(sigR3, sizeof(kExpectedDivineR3Bytes)) &&
            memcmp(sigR3, kExpectedDivineR3Bytes, sizeof(kExpectedDivineR3Bytes)) == 0) {
            BYTE* pR3 = sigR3 + DIVINE_R3_OFFSET;
            if (PatchSingleByte(pR3, 0xE8)) {
                g_divineR3Patched = true;
                LogInfo("[EnginePatches] APPLIED FIX #5A: Divine Strike Rank 3 (defLvl-defLvl==0) patched at 0x%p (0xB4 -> 0xE8)!", pR3);
            } else {
                LogError("[EnginePatches] VirtualProtect failed for Fix #5A (err=%lu)", GetLastError());
            }
        } else {
            LogWarn("[EnginePatches] Divine Strike Rank 3 signature mismatch at 0x%p - skipping Fix #5A.", sigR3);
        }

        BYTE* sigR4 = reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_R4_SIG);
        if (IsReadableMemory(sigR4, sizeof(kExpectedDivineR4Bytes)) &&
            memcmp(sigR4, kExpectedDivineR4Bytes, sizeof(kExpectedDivineR4Bytes)) == 0) {
            BYTE* pR4 = sigR4 + DIVINE_R4_OFFSET;
            if (PatchSingleByte(pR4, 0x01)) {
                g_divineR4Patched = true;
                LogInfo("[EnginePatches] APPLIED FIX #5B: Divine Strike Rank 4 stun overwrite patched at 0x%p (0x89 MOV -> 0x01 ADD)!", pR4);
            } else {
                LogError("[EnginePatches] VirtualProtect failed for Fix #5B (err=%lu)", GetLastError());
            }
        } else {
            LogWarn("[EnginePatches] Divine Strike Rank 4 signature mismatch at 0x%p - skipping Fix #5B.", sigR4);
        }
    }
}

void EnginePatchesShutdown() {
    if (g_exeBase == 0) return;
    if (g_zcombine2Patched) {
        PatchSingleByte(reinterpret_cast<BYTE*>(g_exeBase + RVA_ZCOMBINE2_SIG + ZCOMBINE2_PATCH_OFFSET), 0x01);
        g_zcombine2Patched = false;
    }
    if (g_uncachedCharGfxPatched) {
        PatchSingleByte(reinterpret_cast<BYTE*>(g_exeBase + RVA_CHARGFX_NOTCACHED_SIG + CHARGFX_NOTCACHED_OFFSET), 0x9E);
        g_uncachedCharGfxPatched = false;
    }
    if (g_identRank1Patched) {
        PatchSingleByte(reinterpret_cast<BYTE*>(g_exeBase + RVA_IDENT_RANK1_SIG + IDENT_RANK1_OFFSET), 0x01);
        g_identRank1Patched = false;
    }
    if (g_divineR3Patched) {
        PatchSingleByte(reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_R3_SIG + DIVINE_R3_OFFSET), 0xB4);
        g_divineR3Patched = false;
    }
    if (g_divineR4Patched) {
        PatchSingleByte(reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_R4_SIG + DIVINE_R4_OFFSET), 0x89);
        g_divineR4Patched = false;
    }
}

bool EnginePatchesIsVerifiedInquisitor() {
    return g_verifiedInquisitor;
}

bool EnginePatchesIsZCombine2Patched() {
    return g_zcombine2Patched;
}

bool EnginePatchesIsUncachedCharGfxPatched() {
    return g_uncachedCharGfxPatched;
}

bool EnginePatchesIsIdentificationPatched() {
    return g_identRank1Patched;
}

bool EnginePatchesIsDivineStrikePatched() {
    return g_divineR3Patched && g_divineR4Patched;
}

EngineCacheStats EnginePatchesReadCacheStats() {
    EngineCacheStats st = {};
    if (!g_verifiedInquisitor || g_exeBase == 0) return st;

    const auto* pCharLim = reinterpret_cast<const uint32_t*>(g_exeBase + RVA_CHARGFX_CACHE_LIMIT);
    const auto* pCharCur = reinterpret_cast<const uint32_t*>(g_exeBase + RVA_CHARGFX_CACHE_CUR);
    const auto* pC2Lim   = reinterpret_cast<const uint32_t*>(g_exeBase + RVA_CACHE2_LIMIT);
    const auto* pC3Lim   = reinterpret_cast<const uint32_t*>(g_exeBase + RVA_CACHE3_LIMIT);

    if (IsReadableMemory(pCharLim, 4) && IsReadableMemory(pCharCur, 4) &&
        IsReadableMemory(pC2Lim, 4) && IsReadableMemory(pC3Lim, 4)) {
        st.valid = true;
        st.charGfxLimitBytes   = *pCharLim;
        st.charGfxCurrentBytes = *pCharCur;
        st.cache2LimitBytes    = *pC2Lim;
        st.cache3LimitBytes    = *pC3Lim;
    }
    return st;
}
