#include "spell_fixes.h"
#include "config.h"
#include "logger.h"
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR)
static constexpr uintptr_t ADDR_ADD_EFFECT         = 0x004878D0u; // FUN_004878d0 (__thiscall, RET 0x3C)
static constexpr uintptr_t ADDR_REMOVE_SPELL_BUFFS = 0x00488C10u; // FUN_00488c10 (__thiscall, RET 0x04)
static constexpr uintptr_t ADDR_ROLL_DICE          = 0x00508650u; // FUN_00508650 (__cdecl: int(count, sides))
static constexpr uintptr_t ADDR_APPLY_HP_CHANGE    = 0x00461BB0u; // FUN_00461bb0 (__thiscall, RET 0x18)

using PFN_AddEffect = int32_t (__fastcall*)(void* pChar, void* unusedEdx,
                                            uint32_t type, uint32_t param, uint32_t a3, uint32_t statId,
                                            uint32_t isMult, int32_t casterIdx, float value,
                                            uint32_t durLo, int32_t durHi, int32_t tickDelta,
                                            uint32_t tickIntLo, int32_t tickIntHi,
                                            uint32_t tickEndLo, int32_t tickEndHi, uint32_t flags);
using PFN_RemoveSpellBuffs = uint32_t (__fastcall*)(void* pChar, void* unusedEdx, uint32_t spellId);
using PFN_RollDice         = int32_t  (__cdecl*)(int32_t count, int32_t sides);
using PFN_ApplyHpChange    = void     (__fastcall*)(void* pWorld, void* unusedEdx,
                                                    int32_t mapIdx, int32_t targetIdx, int32_t attackerIdx,
                                                    int32_t deltaHp, uint32_t dmgType, uint32_t flags);

static SpellFixStatus g_status = {};
static uintptr_t      g_exeBase = 0;

// ============================================================================
// Pure-logic helpers (shared between live hooks and unit tests)
// ============================================================================

bool SpellFixesShouldPurgeRemoveBuff(const uint8_t* buff, int32_t power) {
    if (!buff) return false;
    const uint8_t  type      = buff[0x04];
    const uint32_t param     = *reinterpret_cast<const uint32_t*>(buff + 0x08);
    const uint8_t  spellId   = buff[0x0D];
    const uint8_t  statId    = buff[0x14];
    const float    value     = *reinterpret_cast<const float*>(buff + 0x18);
    const int32_t  tickDelta = *reinterpret_cast<const int32_t*>(buff + 0x40);

    // 1. Poison (type 1): always purge
    if (type == 0x01) {
        return true;
    }

    // 2. Standard negative conditions (2..9): Confusion, Paralysis, Blindness,
    //    Disease, Fear, Curse, Intoxication, Insanity — check danger <= power
    if (type >= 0x02 && type <= 0x09) {
        if (type == 0x05) {
            // Disease danger is stored in bits 24..31 of param
            return static_cast<int32_t>(param >> 24) <= power;
        }
        return static_cast<int32_t>(param) <= power;
    }

    // 3. Previously unreachable dead-code negative conditions in vanilla Purge:
    //    0x0F, 0x10 (Movement Slow from Storm/ice), 0x23
    if (type == 0x0F || type == 0x10 || type == 0x23) {
        return true;
    }

    // 4. Previously unreachable Attack debuff (type 0x0C, statId 0x16):
    //    remove when penalty magnitude <= power (value >= -power)
    if (type == 0x0C) {
        return (statId == 0x16) && (value >= static_cast<float>(-power));
    }

    // 5. Negative spell-exclusive statuses: Frost (0x15), Possession/Stigma (0x16, 0x18, 0x19)
    if (type == 0x15 || type == 0x16 || type == 0x18 || type == 0x19) {
        return true;
    }

    // 6. Negative stat debuffs and damage-over-time effects from spells (type 0):
    //    NEVER strip positive spell buffs (Bless, Protection, Shield of Faith,
    //    Solid Faith, Regeneration, Stone Skin, Archangel's Power, Halo, Insight, etc.)!
    if (type == 0x00 && spellId != 0xFF) {
        if (statId == 0x05 && tickDelta < 0) return true; // DoT (Dance of Dead, Flames, Dark Mass, etc.)
        if (tickDelta < 0) return true;                   // Attribute/stamina/mana drain (Decay, etc.)
        if (value < 0.0f) return true;                    // Flat stat penalty (Overdose, Storm ranged)
        if (spellId == 0x38 && statId == 0x3A) return true; // Storm missile-miss penalty
        return false;
    }

    return false;
}

void SpellFixesComputeRegeneration(int32_t skillLevel, int32_t skillRank, int32_t* outTickMs, int32_t* outDurationMs) {
    const int32_t lvl = (skillLevel < 1) ? 1 : skillLevel;
    int32_t tickMs = 0;
    int32_t durMs  = 0;
    if (skillRank >= 4) {
        // Magister (Rank 4): faster ticks AND longer duration (1.5*X seconds)
        tickMs = 300 - lvl * 10;
        durMs  = lvl * 1500;
    } else {
        // Initiate (Rank 3): standard ticks and 1.0*X seconds duration
        tickMs = 300 - lvl * 5;
        durMs  = lvl * 1000;
    }
    if (tickMs < 25) tickMs = 25; // Floor prevents 0/negative underflow at skill >= 30
    if (outTickMs)     *outTickMs = tickMs;
    if (outDurationMs) *outDurationMs = durMs;
}

float SpellFixesComputeInsightManaRegen(int32_t skillRank) {
    // stat 0x14 units: tickIntervalMs = 10000 / val => 5 = 0.5 Mana/s, 10 = 1.0/s, 15 = 1.5/s, 20 = 2.0/s
    int32_t r = skillRank;
    if (r < 1) r = 1;
    if (r > 4) r = 4;
    return static_cast<float>(r * 5);
}

uint8_t SpellFixesClampManaCost(uint8_t rawByte) {
    // Max legitimate spell base mana cost in FUN_004655d0 is 125.
    // Values 0 or >= 180 can only arise from uint8 underflow (e.g. Insight 25-level at level>=25).
    if (rawByte == 0 || rawByte >= 180) return 1;
    return rawByte;
}

int32_t SpellFixesComputeHolyGroundTickDamage(int32_t skillLevel) {
    return -((skillLevel < 1) ? 1 : skillLevel);
}

int32_t SpellFixesComputeHolyGroundTickIntervalMs(int32_t skillRank) {
    return (skillRank >= 4) ? 500 : 1000;
}

// ============================================================================
// Low-level safe memory patching helpers
// ============================================================================

static bool IsReadableMem(const void* addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr);
    uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + len) <= end;
}

static bool PatchBytes(BYTE* addr, const BYTE* data, size_t len) {
    DWORD oldProt = 0;
    if (!VirtualProtect(addr, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    memcpy(addr, data, len);
    VirtualProtect(addr, len, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), addr, len);
    return true;
}

static bool VerifySig(uintptr_t rva, const BYTE* expected, size_t len, BYTE** outPtr) {
    BYTE* ptr = reinterpret_cast<BYTE*>(g_exeBase + rva);
    if (!IsReadableMem(ptr, len)) return false;
    if (memcmp(ptr, expected, len) != 0) return false;
    if (outPtr) *outPtr = ptr;
    return true;
}

static bool InstallJumpDetour(BYTE* site, size_t patchLen, const void* target, BYTE* savedOrig) {
    if (patchLen < 5 || patchLen > 16) return false;
    memcpy(savedOrig, site, patchLen);
    BYTE buf[16];
    buf[0] = 0xE9; // JMP rel32
    intptr_t rel = reinterpret_cast<intptr_t>(target) - (reinterpret_cast<intptr_t>(site) + 5);
    int32_t rel32 = static_cast<int32_t>(rel);
    memcpy(buf + 1, &rel32, 4);
    for (size_t i = 5; i < patchLen; ++i) buf[i] = 0x90;
    return PatchBytes(site, buf, patchLen);
}

// ============================================================================
// Patch #1 & #2: Crucifixion (0x19) — Heal -> Damage + Rank 4 Duration (X+2dX)
// ============================================================================

static constexpr uintptr_t RVA_CRUCIFIXION_DMG     = 0x00038142u;
static constexpr size_t    CRUCIFIXION_DMG_LEN     = 9;
static uintptr_t           g_addrCrucifixionResume = 0x0043814Bu;
static BYTE                g_savedCrucifixionDmg[CRUCIFIXION_DMG_LEN] = {};
static const BYTE kSigCrucifixionDmg[10] = {
    0x8B, 0x45, 0x20,                   // MOV EAX, [EBP + 0x20]
    0x03, 0x85, 0x6C, 0xF5, 0xFF, 0xFF, // ADD EAX, [EBP - 0xA94]
    0x50                                // PUSH EAX
};

static constexpr uintptr_t RVA_CRUCIFIXION_R4DUR = 0x00038169u;
static const BYTE kSigCrucifixionR4Dur[13] = {
    0x83, 0x7D, 0x24, 0x04, // CMP [EBP + 0x24], 4
    0x7C, 0x19,             // JL 0x00438188
    0x8B, 0x55, 0x20,       // MOV EDX, [EBP + 0x20]
    0x52,                   // PUSH EDX
    0x6A, 0x01,             // PUSH 1  <-- patch to PUSH 2
    0xE8                    // CALL FUN_00508650
};

__declspec(naked) static void HookCrucifixionDamage() {
    __asm {
        mov eax, dword ptr [ebp + 0x20]
        add eax, dword ptr [ebp - 0xA94]
        neg eax
        jmp dword ptr [g_addrCrucifixionResume]
    }
}

// ============================================================================
// Patch #3: Plague (0x07) — Fix __alldiv -> __allmul in FUN_0048b2b0 case 0
// ============================================================================

static constexpr uintptr_t RVA_PLAGUE_DUR = 0x0008B3F3u;
static const BYTE kSigPlagueDur[25] = {
    0x8B, 0x45, 0xDC,                   // MOV EAX, [EBP - 0x24]
    0x69, 0xC0, 0xE8, 0x03, 0x00, 0x00, // IMUL EAX, EAX, 0x3E8
    0x99,                               // CDQ
    0x8B, 0x4D, 0xEC,                   // MOV ECX, [EBP - 0x14]
    0x51,                               // PUSH ECX
    0x8B, 0x4D, 0xE8,                   // MOV ECX, [EBP - 0x18]
    0x51,                               // PUSH ECX
    0x52,                               // PUSH EDX
    0x50,                               // PUSH EAX
    0xE8, 0xD4, 0x6F, 0x19, 0x00        // CALL 0x006223E0 (__alldiv)
};
static const BYTE kPatchPlagueDur[25] = {
    0x8B, 0x45, 0xDC,                   // MOV EAX, [EBP - 0x24]  (stat - 1)
    0x99,                               // CDQ
    0x8B, 0x4D, 0xEC,                   // MOV ECX, [EBP - 0x14]  (interval_hi)
    0x51,                               // PUSH ECX
    0x8B, 0x4D, 0xE8,                   // MOV ECX, [EBP - 0x18]  (interval_lo)
    0x51,                               // PUSH ECX
    0x52,                               // PUSH EDX
    0x50,                               // PUSH EAX
    0xE8, 0x8A, 0x70, 0x19, 0x00,       // CALL 0x00622490 (__allmul: 0x622490 - 0x48B406 = 0x19708A)
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90  // NOPs
};

// ============================================================================
// Patch #4 & #5: Divine Wrath (0x45) — Object X Fix + 3*Xd10 Damage
// ============================================================================

static constexpr uintptr_t RVA_DIVINE_WRATH_OBJX = 0x0003BE71u;
static const BYTE kSigDivineWrathObjX[14] = {
    0xE8, 0x0A, 0x22, 0x10, 0x00, // CALL 0x0053E080 (GetObjectPos)
    0x0F, 0xB6, 0xC0,             // MOVZX EAX, AL
    0x89, 0x45, 0xF4,             // MOV [EBP - 0xC], EAX (BUG: overwrote objX with 1!)
    0x8B, 0x4D, 0xF4              // MOV ECX, [EBP - 0xC]
};
// Replace 6 bytes at +5 (0x0043BE76..0x0043BE7B):
// TEST AL, AL; JZ 0x0043BEA5 (rel8 = 0xBEA5 - 0xBE7A = +0x2B); NOP; NOP
static const BYTE kPatchDivineWrathObjX[6] = { 0x84, 0xC0, 0x74, 0x2B, 0x90, 0x90 };

static constexpr uintptr_t RVA_DIVINE_WRATH_DMG     = 0x0003BD29u;
static constexpr size_t    DIVINE_WRATH_DMG_OFF     = 4; // VA 0x0043BD2D
static constexpr size_t    DIVINE_WRATH_DMG_LEN     = 6;
static uintptr_t           g_addrDivineWrathResume  = 0x0043BD33u;
static BYTE                g_savedDivineWrathDmg[DIVINE_WRATH_DMG_LEN] = {};
static const BYTE kSigDivineWrathDmg[11] = {
    0x6A, 0x00,       // PUSH 0
    0x6A, 0x03,       // PUSH 3 (Lightning)
    0x6A, 0x0A,       // PUSH 10 (d10)
    0x8B, 0x55, 0x20, // MOV EDX, [EBP + 0x20]
    0x52,             // PUSH EDX
    0xE8              // CALL FUN_00508650
};

__declspec(naked) static void HookDivineWrathDamage() {
    __asm {
        push 0x0A
        imul edx, dword ptr [ebp + 0x20], 3
        push edx
        jmp dword ptr [g_addrDivineWrathResume]
    }
}

// ============================================================================
// Patch #6: Purge (0x20) — Preserve Positive Buffs + Fix 4 Dead-Code Debuffs
// ============================================================================

static constexpr uintptr_t RVA_PURGE_LOOP      = 0x000386CFu;
static constexpr size_t    PURGE_LOOP_LEN      = 7;
static uintptr_t           g_addrPurgeResume   = 0x00438882u;
static BYTE                g_savedPurgeLoop[PURGE_LOOP_LEN] = {};
static const BYTE kSigPurgeLoop[10] = {
    0xC6, 0x85, 0x8F, 0xF7, 0xFF, 0xFF, 0x00, // MOV byte ptr [EBP - 0x871], 0
    0x8B, 0x45, 0xEC                          // MOV EAX, [EBP - 0x14]
};

static uint8_t __stdcall HandlePurgeEvaluateBuff(const BYTE* pTarget, int32_t buffIdx, int32_t power) {
    __try {
        if (!pTarget || buffIdx < 0) return 0;
        const int32_t count = *reinterpret_cast<const int32_t*>(pTarget + 0x9EC);
        if (buffIdx >= count) return 0;
        const BYTE* arr = *reinterpret_cast<const BYTE* const*>(pTarget + 0x9E8);
        if (!arr) return 0;
        return SpellFixesShouldPurgeRemoveBuff(arr + static_cast<size_t>(buffIdx) * 0x58u, power) ? 1u : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

__declspec(naked) static void HookPurgeEvaluateBuff() {
    __asm {
        pushad
        push dword ptr [ebp - 0x10] // power
        push dword ptr [ebp - 0x14] // buffIdx
        push dword ptr [ebp - 0x20] // pTarget
        call HandlePurgeEvaluateBuff
        mov byte ptr [ebp - 0x871], al
        popad
        jmp dword ptr [g_addrPurgeResume]
    }
}

// ============================================================================
// Patch #7 & #8: Protection (0x21) & Levitation (0x40) — 0x0FFFFFFF -> -1
// ============================================================================

static constexpr uintptr_t RVA_PROTECTION_OOB = 0x00038931u;
static const BYTE kSigProtectionOob[9] = { 0x81, 0x7D, 0xEC, 0xFF, 0xFF, 0xFF, 0x0F, 0x74, 0x2E };

static constexpr uintptr_t RVA_LEVITATION_OOB = 0x0003B40Bu;
static const BYTE kSigLevitationOob[9] = { 0x81, 0x7D, 0xEC, 0xFF, 0xFF, 0xFF, 0x0F, 0x74, 0x3C };

// ============================================================================
// Patch #9: Infernal Hounds (0x11) — Swap Inverted Rank 3/4 Durations
// ============================================================================

static constexpr uintptr_t RVA_INFERNAL_HOUNDS = 0x000374CCu;
static const BYTE kSigInfernalHounds[54] = {
    0x83, 0x7D, 0x24, 0x04,             // CMP [EBP + 0x24], 4
    0x7C, 0x1F,                         // JL 0x004374F1
    0x8B, 0x55, 0x20,                   // MOV EDX, [EBP + 0x20]
    0x52,                               // PUSH EDX
    0x6A, 0x02,                         // +11: PUSH 2 -> 3
    0xE8, 0x73, 0x11, 0x0D, 0x00,       // CALL FUN_00508650
    0x83, 0xC4, 0x08,                   // ADD ESP, 8
    0x83, 0xC0, 0x1E,                   // +22: ADD EAX, 30 -> 60
    0x69, 0xC0, 0xE8, 0x03, 0x00, 0x00, // IMUL EAX, EAX, 1000
    0x89, 0x85, 0xB4, 0xF7, 0xFF, 0xFF, // MOV [EBP - 0x84C], EAX
    0xEB, 0x1D,                         // JMP 0x0043750E
    0x8B, 0x45, 0x20,                   // MOV EAX, [EBP + 0x20]
    0x50,                               // PUSH EAX
    0x6A, 0x03,                         // +42: PUSH 3 -> 2
    0xE8, 0x54, 0x11, 0x0D, 0x00,       // CALL FUN_00508650
    0x83, 0xC4, 0x08,                   // ADD ESP, 8
    0x83, 0xC0, 0x3C                    // +53: ADD EAX, 60 -> 30
};

// ============================================================================
// Patch #10: Regeneration (0x39) — Swap Rank 3/4 Duration + 25ms Tick Floor
// ============================================================================

static constexpr uintptr_t RVA_REGEN_SWAP      = 0x0003A7FCu;
static constexpr size_t    REGEN_SWAP_LEN      = 6;
static uintptr_t           g_addrRegenResume   = 0x0043A842u;
static BYTE                g_savedRegenSwap[REGEN_SWAP_LEN] = {};
static const BYTE kSigRegenSwap[12] = {
    0x83, 0x7D, 0x24, 0x04, // CMP [EBP + 0x24], 4
    0x7C, 0x21,             // JL 0x0043A823
    0x8B, 0x45, 0x20,       // MOV EAX, [EBP + 0x20]
    0x6B, 0xC0, 0x0A        // IMUL EAX, EAX, 10
};

static void __stdcall HandleRegenerationParams(int32_t skillLevel, int32_t skillRank, int32_t* pTickMs, int32_t* pDurMs) {
    SpellFixesComputeRegeneration(skillLevel, skillRank, pTickMs, pDurMs);
}

__declspec(naked) static void HookRegenerationParams() {
    __asm {
        pushad
        lea eax, dword ptr [ebp - 0x8A0] // &durationMs (EBP + 0xFFFFF760)
        push eax
        lea eax, dword ptr [ebp - 0x14]  // &tickMs
        push eax
        push dword ptr [ebp + 0x24]      // skillRank
        push dword ptr [ebp + 0x20]      // skillLevel
        call HandleRegenerationParams
        popad
        jmp dword ptr [g_addrRegenResume]
    }
}

// ============================================================================
// Patch #11: Storm (0x38) — All 3 Rank/Level Bugs
// ============================================================================

static constexpr uintptr_t RVA_STORM_DUR    = 0x0003A480u;
static const BYTE kSigStormDur[14] = {
    0x83, 0x7D, 0x24, 0x04,             // CMP [EBP + 0x24], 4
    0x7F, 0x0E,                         // +4: JG -> JL (0x7C)
    0x8B, 0x85, 0x64, 0xF7, 0xFF, 0xFF, // MOV EAX, [EBP - 0x89C]
    0xD1, 0xE0                          // SHL EAX, 1
};

static constexpr uintptr_t RVA_STORM_STAT3A = 0x0003A6CBu;
static const BYTE kSigStormStat3A[12] = {
    0x33, 0xD2,             // XOR EDX, EDX
    0x83, 0x7D, 0x20, 0x04, // +4: CMP [EBP + 0x20] -> [EBP + 0x24]
    0x0F, 0x9C, 0xC2,       // SETL DL
    0x83, 0xEA, 0x01        // SUB EDX, 1
};

static constexpr uintptr_t RVA_STORM_RANGED = 0x0003A737u;
static const BYTE kSigStormRanged[14] = {
    0x83, 0x7D, 0x24, 0x04, // CMP [EBP + 0x24], 4
    0x7F, 0x10,             // +4: JG -> JL (0x7C)
    0x8B, 0x55, 0x20,       // MOV EDX, [EBP + 0x20]
    0xF7, 0xDA,             // NEG EDX
    0x6B, 0xD2, 0x03        // IMUL EDX, EDX, 3
};

// ============================================================================
// Patch #12, #13, #14: Stone Skin (0x35), Levitation Mana (0x40), Shatter Mana (0x37)
// ============================================================================

static constexpr uintptr_t RVA_STONESKIN_RANK = 0x0003A14Au;
static const BYTE kSigStoneSkinRank[12] = {
    0x83, 0x7D, 0x20, 0x04, // +2: 0x20 (level) -> 0x24 (rank)
    0x7C, 0x16,
    0x8B, 0x45, 0x20,
    0x6B, 0xC0, 0x0A
};

static constexpr uintptr_t RVA_LEVITATION_MANA = 0x00066627u;
static const BYTE kSigLevitationMana[15] = {
    0x0F, 0xB6, 0x45, 0xFC,       // MOVZX EAX, byte ptr [EBP - 4]
    0x6B, 0xC0, 0x03,             // IMUL EAX, EAX, 3
    0x99,                         // CDQ
    0xB9, 0x03, 0x00, 0x00, 0x00, // +9: MOV ECX, 3 -> 2
    0xF7, 0xF9                    // IDIV ECX
};

static constexpr uintptr_t RVA_SHATTER_MANA1 = 0x000663EDu;
static const BYTE kSigShatterMana1[9] = { 0x0F, 0xB6, 0x45, 0xFC, 0x83, 0xF8, 0x02, 0x7F, 0x12 };

static constexpr uintptr_t RVA_SHATTER_MANA2 = 0x00066408u;
static const BYTE kSigShatterMana2[9] = { 0x0F, 0xB6, 0x4D, 0xFC, 0x83, 0xF9, 0x03, 0x7F, 0x1A };

// ============================================================================
// Patch #15: Insight (0x3C) — Prevent Stacking + Add Mana Regeneration (stat 0x14)
// ============================================================================

static constexpr uintptr_t RVA_INSIGHT_PRE     = 0x0003AF96u;
static constexpr size_t    INSIGHT_PRE_LEN     = 9;
static uintptr_t           g_addrInsightResume = 0x0043AFA8u;
static BYTE                g_savedInsightPre[INSIGHT_PRE_LEN] = {};
static const BYTE kSigInsightPre[18] = {
    0x8B, 0x4D, 0x20,                   // MOV ECX, [EBP + 0x20]
    0x69, 0xC9, 0x88, 0x13, 0x00, 0x00, // IMUL ECX, ECX, 5000
    0x81, 0xC1, 0x30, 0x75, 0x00, 0x00, // ADD ECX, 30000
    0x89, 0x4D, 0xF0                    // MOV [EBP - 0x10], ECX
};

static int32_t __stdcall HandleInsightPre(BYTE* pTarget, int32_t casterIdx, int32_t skillLevel, int32_t skillRank) {
    const int32_t durationMs = skillLevel * 5000 + 30000;
    __try {
        if (!pTarget) return durationMs;
        auto removeBuffs = reinterpret_cast<PFN_RemoveSpellBuffs>(ADDR_REMOVE_SPELL_BUFFS);
        removeBuffs(pTarget, nullptr, 0x3Cu);

        auto addEffect = reinterpret_cast<PFN_AddEffect>(ADDR_ADD_EFFECT);
        const float manaRegen = SpellFixesComputeInsightManaRegen(skillRank);
        const int32_t idx = addEffect(
            pTarget, nullptr,
            0u, 0u, 0xFFu, 0x14u, 0u, casterIdx, manaRegen,
            static_cast<uint32_t>(durationMs), 0,
            0, 0u, 0, 0u, 0, 0u);
        if (idx != -1) {
            BYTE* arr = *reinterpret_cast<BYTE**>(pTarget + 0x9E8);
            if (arr) {
                arr[static_cast<size_t>(idx) * 0x58u + 0x0Du] = 0x3Cu;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return durationMs;
}

__declspec(naked) static void HookInsightPre() {
    __asm {
        pushad
        push dword ptr [ebp + 0x24] // skillRank
        push dword ptr [ebp + 0x20] // skillLevel
        push dword ptr [ebp + 0x0C] // casterIdx
        push dword ptr [ebp - 0x20] // pTarget
        call HandleInsightPre
        mov dword ptr [ebp - 0x10], eax
        popad
        jmp dword ptr [g_addrInsightResume]
    }
}

// ============================================================================
// Patch #16 & #17: Halo (0x43), Light (0x17), Endurance (0x29) — No Stacking + Halo Tag
// ============================================================================

static void __stdcall HandleRemoveSpellBuff(BYTE* pChar, uint32_t spellId) {
    __try {
        if (!pChar) return;
        auto removeBuffs = reinterpret_cast<PFN_RemoveSpellBuffs>(ADDR_REMOVE_SPELL_BUFFS);
        removeBuffs(pChar, nullptr, spellId);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static constexpr uintptr_t RVA_HALO_PRE       = 0x0003B7EEu;
static constexpr size_t    HALO_PRE_LEN       = 6;
static uintptr_t           g_addrHaloR4       = 0x0043B7F4u;
static uintptr_t           g_addrHaloR3       = 0x0043B80Bu;
static BYTE                g_savedHaloPre[HALO_PRE_LEN] = {};
static const BYTE kSigHaloPre[9] = { 0x83, 0x7D, 0x24, 0x04, 0x7C, 0x17, 0x8B, 0x55, 0x20 };

static constexpr uintptr_t RVA_HALO_TAG = 0x0003B876u;
static const BYTE kSigHaloTag[5] = { 0xC6, 0x44, 0x02, 0x0D, 0x1D };

__declspec(naked) static void HookHaloPre() {
    __asm {
        pushad
        push 0x43
        push dword ptr [ebp - 0x18] // pCaster
        call HandleRemoveSpellBuff
        push 0x1D                   // Also clean legacy 0x1D-tagged Halo from old saves
        push dword ptr [ebp - 0x18]
        call HandleRemoveSpellBuff
        popad
        cmp dword ptr [ebp + 0x24], 4
        jl short halo_r3
        jmp dword ptr [g_addrHaloR4]
    halo_r3:
        jmp dword ptr [g_addrHaloR3]
    }
}

static constexpr uintptr_t RVA_LIGHT_PRE     = 0x00037F14u;
static constexpr size_t    LIGHT_PRE_LEN     = 7;
static uintptr_t           g_addrLightResume = 0x00437F1Bu;
static BYTE                g_savedLightPre[LIGHT_PRE_LEN] = {};
static const BYTE kSigLightPre[11] = {
    0xC7, 0x45, 0xF0, 0x0A, 0x00, 0x00, 0x00, // MOV [EBP - 0x10], 10
    0x83, 0x7D, 0x24, 0x03                    // CMP [EBP + 0x24], 3
};

__declspec(naked) static void HookLightPre() {
    __asm {
        pushad
        push 0x17
        push dword ptr [ebp - 0x18] // pCaster
        call HandleRemoveSpellBuff
        popad
        mov dword ptr [ebp - 0x10], 0x0A
        jmp dword ptr [g_addrLightResume]
    }
}

static constexpr uintptr_t RVA_ENDURANCE_PRE     = 0x00039307u;
static constexpr size_t    ENDURANCE_PRE_LEN     = 7;
static uintptr_t           g_addrEnduranceResume = 0x0043930Eu;
static BYTE                g_savedEndurancePre[ENDURANCE_PRE_LEN] = {};
static const BYTE kSigEndurancePre[9] = {
    0x6A, 0x00,                   // PUSH 0
    0x68, 0xFF, 0xFF, 0xFF, 0x7F, // PUSH 0x7FFFFFFF
    0x6A, 0xFF                    // PUSH -1
};

__declspec(naked) static void HookEndurancePre() {
    __asm {
        pushad
        push 0x29
        push dword ptr [ebp - 0x20] // pTarget
        call HandleRemoveSpellBuff
        popad
        push 0
        push 0x7FFFFFFF
        jmp dword ptr [g_addrEnduranceResume]
    }
}

// ============================================================================
// Patch #18: Mana Cost uint8 Underflow Guard @ FUN_004655d0 (0x00466790)
// ============================================================================

static constexpr uintptr_t RVA_MANA_CLAMP      = 0x00066790u;
static constexpr size_t    MANA_CLAMP_LEN      = 10;
static uintptr_t           g_addrManaResume    = 0x0046679Au;
static uintptr_t           g_addrManaExit      = 0x0046699Fu;
static BYTE                g_savedManaClamp[MANA_CLAMP_LEN] = {};
static const BYTE kSigManaClamp[10] = {
    0x83, 0x7D, 0x08, 0x00,             // CMP [EBP + 8], 0
    0x0F, 0x8C, 0x05, 0x02, 0x00, 0x00  // JL 0x0046699F
};

__declspec(naked) static void HookManaCostClamp() {
    __asm {
        mov eax, dword ptr [ebp + 0x18] // outSpellInfo*
        test eax, eax
        jz short done_clamp
        movzx ecx, byte ptr [eax]
        test ecx, ecx
        jz short clamp_to_one
        cmp ecx, 180
        jb short done_clamp
    clamp_to_one:
        mov byte ptr [eax], 1
    done_clamp:
        cmp dword ptr [ebp + 0x08], 0
        jl short exit_fn
        jmp dword ptr [g_addrManaResume]
    exit_fn:
        jmp dword ptr [g_addrManaExit]
    }
}

// ============================================================================
// Patch #19: Turn to Ashes (0x1D) — 2*Xd10 -> 5*Xd10
// ============================================================================

static constexpr uintptr_t RVA_TURN_TO_ASHES = 0x00038581u;
static const BYTE kSigTurnToAshes[8] = {
    0x6A, 0x0A,       // PUSH 10
    0x8B, 0x45, 0x20, // +2: MOV EAX, [EBP + 0x20]
    0xD1, 0xE0,       // +5: SHL EAX, 1
    0x50              // PUSH EAX
};
// Replace 5 bytes at +2: IMUL EAX, dword ptr [EBP + 0x20], 5; NOP
static const BYTE kPatchTurnToAshes[5] = { 0x6B, 0x45, 0x20, 0x05, 0x90 };

// ============================================================================
// Patch #20: Vampirism (0x05) — 2*X + (rank-1)d6 Scaling Damage
// ============================================================================

static constexpr uintptr_t RVA_VAMPIRISM_DMG     = 0x0003663Du;
static constexpr size_t    VAMPIRISM_DMG_LEN     = 8;
static uintptr_t           g_addrVampirismResume = 0x0043666Fu;
static BYTE                g_savedVampirismDmg[VAMPIRISM_DMG_LEN] = {};
static const BYTE kSigVampirismDmg[9] = {
    0xBE, 0x12, 0x00, 0x00, 0x00, // MOV ESI, 0x12
    0x83, 0xC6, 0xFE,             // ADD ESI, -2
    0xE8                          // CALL _rand
};

static int32_t __stdcall HandleVampirismDamage(int32_t skillLevel, int32_t skillRank) {
    const int32_t lvl  = (skillLevel < 1) ? 1 : skillLevel;
    const int32_t dice = (skillRank > 1) ? (skillRank - 1) : 1; // R2: 1d6, R3: 2d6, R4: 3d6
    auto rollDice = reinterpret_cast<PFN_RollDice>(ADDR_ROLL_DICE);
    return lvl * 2 + rollDice(dice, 6);
}

__declspec(naked) static void HookVampirismDamage() {
    __asm {
        push dword ptr [ebp + 0x24] // skillRank
        push dword ptr [ebp + 0x20] // skillLevel
        call HandleVampirismDamage
        push 0                      // flags = 0
        push 0                      // dmgType = 0 (Physical)
        mov edx, eax                // positive damage -> 0x0043666F does NEG EDX; PUSH EDX
        jmp dword ptr [g_addrVampirismResume]
    }
}

// ============================================================================
// Patch #21: Breath of Death (0x02) — Restore Rank 1 Stamina Drain (rank * X)
// ============================================================================

static constexpr uintptr_t RVA_BREATH_STAM = 0x000361E2u;
static const BYTE kSigBreathStam[18] = {
    0x83, 0x7D, 0x24, 0x02,       // +0:  CMP [EBP + 0x24], 2   -> NOPs (6B)
    0x7C, 0x17,                   // +4:  JL 0x004361FF
    0x6A, 0x01,                   // +6:  PUSH 1
    0x8B, 0x45, 0x24,             // +8:  MOV EAX, [EBP + 0x24]
    0x83, 0xE8, 0x01,             // +11: SUB EAX, 1            -> NOPs (3B)
    0x0F, 0xAF, 0x45, 0x20        // +14: IMUL EAX, [EBP + 0x20]
};

// ============================================================================
// Patch #22: Sacrifice (0x42) — Skip Draining Stamina When Already at Full HP
// ============================================================================

static constexpr uintptr_t RVA_SACRIFICE_GUARD   = 0x0003B761u;
static constexpr size_t    SACRIFICE_GUARD_LEN   = 6;
static uintptr_t           g_addrSacrificeR4     = 0x0043B767u;
static uintptr_t           g_addrSacrificeR3     = 0x0043B77Cu;
static uintptr_t           g_addrSacrificeSkip   = 0x0043B7DFu;
static BYTE                g_savedSacrificeGuard[SACRIFICE_GUARD_LEN] = {};
static const BYTE kSigSacrificeGuard[9] = {
    0x83, 0x7D, 0x24, 0x04, // CMP [EBP + 0x24], 4
    0x7C, 0x15,             // JL 0x0043B77C
    0x8B, 0x45, 0xEC        // MOV EAX, [EBP - 0x14]
};

__declspec(naked) static void HookSacrificeFullHpGuard() {
    __asm {
        cmp dword ptr [ebp - 0x14], 0
        jle short skip_sac
        cmp dword ptr [ebp + 0x24], 4
        jl short sac_r3
        jmp dword ptr [g_addrSacrificeR4]
    sac_r3:
        jmp dword ptr [g_addrSacrificeR3]
    skip_sac:
        jmp dword ptr [g_addrSacrificeSkip]
    }
}

// ============================================================================
// Patch #23: Reflect Wounds (0x2D) — Physical Damage (0) + Recursion Guard
// ============================================================================

static constexpr uintptr_t RVA_REFLECT_WOUNDS    = 0x00062913u;
static constexpr size_t    REFLECT_WOUNDS_LEN    = 7;
static uintptr_t           g_addrReflectResume   = 0x0046293Fu;
static BYTE                g_savedReflectWounds[REFLECT_WOUNDS_LEN] = {};
static const BYTE kSigReflectWounds[13] = {
    0x6A, 0x01,                         // PUSH 1
    0x6A, 0x03,                         // PUSH 3 (Lightning)
    0xDB, 0x45, 0x14,                   // FILD dword ptr [EBP + 0x14]
    0xD8, 0x8D, 0xDC, 0xFE, 0xFF, 0xFF  // FMUL float ptr [EBP - 0x124]
};

static volatile LONG g_reflectWoundsActive = 0;

static void __stdcall HandleReflectWounds(void* pWorld, int32_t mapIdx, int32_t attackerIdx,
                                          int32_t defenderIdx, int32_t damageTaken, float reflectFactor) {
    if (!pWorld || damageTaken <= 0 || reflectFactor <= 0.0f) return;
    if (InterlockedCompareExchange(&g_reflectWoundsActive, 1, 0) != 0) return; // Prevent Reflect-vs-Reflect ping-pong

    __try {
        const int32_t reflected = static_cast<int32_t>(
            static_cast<double>(damageTaken) * static_cast<double>(reflectFactor));
        if (reflected > 0) {
            auto applyHp = reinterpret_cast<PFN_ApplyHpChange>(ADDR_APPLY_HP_CHANGE);
            applyHp(pWorld, nullptr, mapIdx, attackerIdx, defenderIdx, -reflected, 0u /* Physical */, 1u);
        }
    } __finally {
        InterlockedExchange(&g_reflectWoundsActive, 0);
    }
}

__declspec(naked) static void HookReflectWounds() {
    __asm {
        pushad
        push dword ptr [ebp - 0x124] // float reflectFactor (EBP + 0xFFFFFEDC)
        push dword ptr [ebp + 0x14]  // int32_t damageTaken
        push dword ptr [ebp + 0x0C]  // int32_t defenderIdx
        push dword ptr [ebp + 0x10]  // int32_t attackerIdx
        push dword ptr [ebp + 0x08]  // int32_t mapIdx
        push dword ptr [ebp - 0x158] // void* pWorld (EBP + 0xFFFFFEA8)
        call HandleReflectWounds
        popad
        jmp dword ptr [g_addrReflectResume]
    }
}

// ============================================================================
// Patch #24: Holy Ground (0x2F) — Meaningful Undead/Demon DoT + Spell Tag 0x2F
// ============================================================================

static constexpr uintptr_t RVA_HOLY_GROUND_DOT   = 0x00039B5Au;
static constexpr size_t    HOLY_GROUND_DOT_LEN   = 7;
static uintptr_t           g_addrHolyGroundNext  = 0x00439BB3u;
static BYTE                g_savedHolyGroundDot[HOLY_GROUND_DOT_LEN] = {};
static const BYTE kSigHolyGroundDot[11] = {
    0x6A, 0x00,                   // PUSH 0
    0x68, 0xFF, 0xFF, 0xFF, 0x7F, // PUSH 0x7FFFFFFF
    0x6A, 0xFF,                   // PUSH -1
    0x33, 0xC0                    // XOR EAX, EAX
};

static int32_t __stdcall HandleHolyGroundDoT(const BYTE* pMap, int32_t targetIdx, int32_t casterIdx,
                                             int32_t skillLevel, int32_t skillRank) {
    __try {
        if (!pMap || targetIdx < 0 || targetIdx >= 0xD8) return -1;
        BYTE* pTarget = *reinterpret_cast<BYTE* const*>(pMap + 4 + static_cast<size_t>(targetIdx) * 4u);
        if (!pTarget) return -1;

        auto removeBuffs = reinterpret_cast<PFN_RemoveSpellBuffs>(ADDR_REMOVE_SPELL_BUFFS);
        removeBuffs(pTarget, nullptr, 0x2Fu);

        const int32_t lvl        = (skillLevel < 1) ? 1 : skillLevel;
        const int32_t tickDmg    = SpellFixesComputeHolyGroundTickDamage(lvl);
        const int32_t intervalMs = SpellFixesComputeHolyGroundTickIntervalMs(skillRank);
        const int32_t durMs      = lvl * 1000;

        auto addEffect = reinterpret_cast<PFN_AddEffect>(ADDR_ADD_EFFECT);
        const int32_t idx = addEffect(
            pTarget, nullptr,
            0u, 0u, 0xFFu, 0x05u, 0u, casterIdx, 0.0f,
            static_cast<uint32_t>(durMs), 0,
            tickDmg,
            static_cast<uint32_t>(intervalMs), 0,
            0xFFFFFFFFu, 0x7FFFFFFF, 0u);
        if (idx != -1) {
            BYTE* arr = *reinterpret_cast<BYTE**>(pTarget + 0x9E8);
            if (arr) {
                arr[static_cast<size_t>(idx) * 0x58u + 0x0Du] = 0x2Fu;
            }
        }
        return idx;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

__declspec(naked) static void HookHolyGroundDoT() {
    __asm {
        pushad
        push dword ptr [ebp + 0x24] // skillRank
        push dword ptr [ebp + 0x20] // skillLevel
        push dword ptr [ebp + 0x0C] // casterIdx
        push dword ptr [ebp - 0x10] // targetIdx
        push dword ptr [ebp - 0x04] // pMap
        call HandleHolyGroundDoT
        mov dword ptr [ebp - 0x14], eax
        popad
        jmp dword ptr [g_addrHolyGroundNext]
    }
}

// ============================================================================
// Patch #25: Ball of Lightning (0x3A) — Spawn Offset x2-x2 -> x2-x1
// ============================================================================

static constexpr uintptr_t RVA_BALL_LIGHTNING_RAD = 0x000DCE15u;
static const BYTE kSigBallLightningRad[12] = {
    0x8B, 0x89, 0x30, 0x01, 0x00, 0x00, // MOV ECX, [ECX + 0x130]
    0x2B, 0x88, 0x30, 0x01, 0x00, 0x00  // +8: SUB ECX, [EAX + 0x130] -> 0x128
};

// ============================================================================
// Init / Shutdown
// ============================================================================

void SpellFixesInit() {
    if (!g_config.fixAllSpellBugs) {
        LogInfo("[SpellFixes] Disabled via INI (FixAllSpellBugs=0).");
        return;
    }

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    g_exeBase = reinterpret_cast<uintptr_t>(hExe);

    // Verify executable base matches expected non-ASLR 0x00400000
    if (g_exeBase != 0x00400000u) {
        LogWarn("[SpellFixes] Unexpected exe base 0x%08X (expected 0x00400000); skipping patches.",
                static_cast<unsigned>(g_exeBase));
        return;
    }

    int applied = 0;
    BYTE* ptr = nullptr;

    // 1 & 2. Crucifixion (0x19)
    {
        BYTE* pDmg = nullptr;
        BYTE* pDur = nullptr;
        if (VerifySig(RVA_CRUCIFIXION_DMG, kSigCrucifixionDmg, sizeof(kSigCrucifixionDmg), &pDmg) &&
            VerifySig(RVA_CRUCIFIXION_R4DUR, kSigCrucifixionR4Dur, sizeof(kSigCrucifixionR4Dur), &pDur)) {
            const BYTE push2 = 0x02;
            if (InstallJumpDetour(pDmg, CRUCIFIXION_DMG_LEN, &HookCrucifixionDamage, g_savedCrucifixionDmg) &&
                PatchBytes(pDur + 11, &push2, 1)) {
                g_status.crucifixionPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Crucifixion (0x19): negated heal->damage + R4 duration X+2dX.");
            }
        }
    }

    // 3. Plague (0x07)
    if (VerifySig(RVA_PLAGUE_DUR, kSigPlagueDur, sizeof(kSigPlagueDur), &ptr)) {
        if (PatchBytes(ptr, kPatchPlagueDur, sizeof(kPatchPlagueDur))) {
            g_status.plaguePatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Plague (0x07): replaced __alldiv with __allmul in FUN_0048b2b0 case 0.");
        }
    }

    // 4 & 5. Divine Wrath (0x45)
    {
        BYTE* pObj = nullptr;
        BYTE* pDmg = nullptr;
        if (VerifySig(RVA_DIVINE_WRATH_OBJX, kSigDivineWrathObjX, sizeof(kSigDivineWrathObjX), &pObj) &&
            VerifySig(RVA_DIVINE_WRATH_DMG, kSigDivineWrathDmg, sizeof(kSigDivineWrathDmg), &pDmg)) {
            if (PatchBytes(pObj + 5, kPatchDivineWrathObjX, sizeof(kPatchDivineWrathObjX)) &&
                InstallJumpDetour(pDmg + DIVINE_WRATH_DMG_OFF, DIVINE_WRATH_DMG_LEN, &HookDivineWrathDamage, g_savedDivineWrathDmg)) {
                g_status.divineWrathPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Divine Wrath (0x45): preserved objX for door/barrel destruction + 3*Xd10 damage.");
            }
        }
    }

    // 6. Purge (0x20)
    if (VerifySig(RVA_PURGE_LOOP, kSigPurgeLoop, sizeof(kSigPurgeLoop), &ptr)) {
        if (InstallJumpDetour(ptr, PURGE_LOOP_LEN, &HookPurgeEvaluateBuff, g_savedPurgeLoop)) {
            g_status.purgePatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Purge (0x20): preserves positive buffs + enabled 0x0C/0x0F/0x10/0x23 debuff removal.");
        }
    }

    // 7 & 8. Protection (0x21) & Levitation (0x40) OOB checks
    {
        BYTE* pProt = nullptr;
        BYTE* pLevi = nullptr;
        if (VerifySig(RVA_PROTECTION_OOB, kSigProtectionOob, sizeof(kSigProtectionOob), &pProt) &&
            VerifySig(RVA_LEVITATION_OOB, kSigLevitationOob, sizeof(kSigLevitationOob), &pLevi)) {
            const BYTE ff = 0xFF;
            if (PatchBytes(pProt + 6, &ff, 1) && PatchBytes(pLevi + 6, &ff, 1)) {
                g_status.oobChecksPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Protection (0x21) & Levitation (0x40): 0x0FFFFFFF -> -1 OOB guard.");
            }
        }
    }

    // 9. Infernal Hounds (0x11)
    if (VerifySig(RVA_INFERNAL_HOUNDS, kSigInfernalHounds, sizeof(kSigInfernalHounds), &ptr)) {
        const BYTE b3 = 0x03, b60 = 0x3C, b2 = 0x02, b30 = 0x1E;
        if (PatchBytes(ptr + 11, &b3, 1) && PatchBytes(ptr + 22, &b60, 1) &&
            PatchBytes(ptr + 42, &b2, 1) && PatchBytes(ptr + 53, &b30, 1)) {
            g_status.infernalHoundsPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Infernal Hounds (0x11): swapped inverted Rank 3/4 durations (R3 2dX+30s, R4 3dX+60s).");
        }
    }

    // 10. Regeneration (0x39)
    if (VerifySig(RVA_REGEN_SWAP, kSigRegenSwap, sizeof(kSigRegenSwap), &ptr)) {
        if (InstallJumpDetour(ptr, REGEN_SWAP_LEN, &HookRegenerationParams, g_savedRegenSwap)) {
            g_status.regenerationPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Regeneration (0x39): swapped Rank 3/4 durations + 25ms tick floor.");
        }
    }

    // 11. Storm (0x38)
    {
        BYTE* pDur = nullptr;
        BYTE* p3A  = nullptr;
        BYTE* pRng = nullptr;
        if (VerifySig(RVA_STORM_DUR, kSigStormDur, sizeof(kSigStormDur), &pDur) &&
            VerifySig(RVA_STORM_STAT3A, kSigStormStat3A, sizeof(kSigStormStat3A), &p3A) &&
            VerifySig(RVA_STORM_RANGED, kSigStormRanged, sizeof(kSigStormRanged), &pRng)) {
            const BYTE jl = 0x7C, rankOff = 0x24;
            if (PatchBytes(pDur + 4, &jl, 1) &&
                PatchBytes(p3A + 4, &rankOff, 1) &&
                PatchBytes(pRng + 4, &jl, 1)) {
                g_status.stormPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Storm (0x38): all 3 rank/level comparisons corrected.");
            }
        }
    }

    // 12. Stone Skin (0x35)
    if (VerifySig(RVA_STONESKIN_RANK, kSigStoneSkinRank, sizeof(kSigStoneSkinRank), &ptr)) {
        const BYTE rankOff = 0x24;
        if (PatchBytes(ptr + 2, &rankOff, 1)) {
            g_status.stoneSkinPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Stone Skin (0x35): duration check level>=4 -> rank>=4.");
        }
    }

    // 13. Levitation (0x40) Mana Cost
    if (VerifySig(RVA_LEVITATION_MANA, kSigLevitationMana, sizeof(kSigLevitationMana), &ptr)) {
        const BYTE div2 = 0x02;
        if (PatchBytes(ptr + 9, &div2, 1)) {
            g_status.levitationManaPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Levitation (0x40): Rank 3 mana discount (X*3)/3 -> (X*3)/2.");
        }
    }

    // 14. Shatter (0x37) Mana Cost
    {
        BYTE* p1 = nullptr;
        BYTE* p2 = nullptr;
        if (VerifySig(RVA_SHATTER_MANA1, kSigShatterMana1, sizeof(kSigShatterMana1), &p1) &&
            VerifySig(RVA_SHATTER_MANA2, kSigShatterMana2, sizeof(kSigShatterMana2), &p2)) {
            const BYTE rankOff = 0xFD; // [EBP - 3] = mastery rank
            if (PatchBytes(p1 + 3, &rankOff, 1) && PatchBytes(p2 + 3, &rankOff, 1)) {
                g_status.shatterManaPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Shatter (0x37): mana cost now checks mastery rank instead of skill level.");
            }
        }
    }

    // 15. Insight (0x3C)
    if (VerifySig(RVA_INSIGHT_PRE, kSigInsightPre, sizeof(kSigInsightPre), &ptr)) {
        if (InstallJumpDetour(ptr, INSIGHT_PRE_LEN, &HookInsightPre, g_savedInsightPre)) {
            g_status.insightPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Insight (0x3C): prevented infinite stacking + added Mana Regeneration (+0.5..2.0/s).");
        }
    }

    // 16. Halo (0x43)
    {
        BYTE* pPre = nullptr;
        BYTE* pTag = nullptr;
        if (VerifySig(RVA_HALO_PRE, kSigHaloPre, sizeof(kSigHaloPre), &pPre) &&
            VerifySig(RVA_HALO_TAG, kSigHaloTag, sizeof(kSigHaloTag), &pTag)) {
            const BYTE tag43 = 0x43;
            if (InstallJumpDetour(pPre, HALO_PRE_LEN, &HookHaloPre, g_savedHaloPre) &&
                PatchBytes(pTag + 4, &tag43, 1)) {
                g_status.haloPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Halo (0x43): spell tag 0x1D->0x43 + non-stacking refresh.");
            }
        }
    }

    // 17. Light (0x17) & Endurance (0x29) non-stacking
    {
        BYTE* pLight = nullptr;
        BYTE* pEndur = nullptr;
        if (VerifySig(RVA_LIGHT_PRE, kSigLightPre, sizeof(kSigLightPre), &pLight) &&
            VerifySig(RVA_ENDURANCE_PRE, kSigEndurancePre, sizeof(kSigEndurancePre), &pEndur)) {
            if (InstallJumpDetour(pLight, LIGHT_PRE_LEN, &HookLightPre, g_savedLightPre) &&
                InstallJumpDetour(pEndur, ENDURANCE_PRE_LEN, &HookEndurancePre, g_savedEndurancePre)) {
                g_status.lightEnduranceNoStackPatched = true;
                ++applied;
                LogInfo("[SpellFixes] Fixed Light (0x17) & Endurance (0x29): prevented infinite buff stacking.");
            }
        }
    }

    // 18. Mana Cost uint8 Underflow Guard
    if (VerifySig(RVA_MANA_CLAMP, kSigManaClamp, sizeof(kSigManaClamp), &ptr)) {
        if (InstallJumpDetour(ptr, MANA_CLAMP_LEN, &HookManaCostClamp, g_savedManaClamp)) {
            g_status.manaUnderflowGuardPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Added FUN_004655d0 mana-cost uint8 underflow clamp (min 1 mana).");
        }
    }

    // 19. Turn to Ashes (0x1D)
    if (VerifySig(RVA_TURN_TO_ASHES, kSigTurnToAshes, sizeof(kSigTurnToAshes), &ptr)) {
        if (PatchBytes(ptr + 2, kPatchTurnToAshes, sizeof(kPatchTurnToAshes))) {
            g_status.turnToAshesPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Adjusted Turn to Ashes (0x1D): Fire damage 2*Xd10 -> 5*Xd10 per description.");
        }
    }

    // 20. Vampirism (0x05)
    if (VerifySig(RVA_VAMPIRISM_DMG, kSigVampirismDmg, sizeof(kSigVampirismDmg), &ptr)) {
        if (InstallJumpDetour(ptr, VAMPIRISM_DMG_LEN, &HookVampirismDamage, g_savedVampirismDmg)) {
            g_status.vampirismPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Adjusted Vampirism (0x05): damage 2*X + (rank-1)d6 per description.");
        }
    }

    // 21. Breath of Death (0x02)
    if (VerifySig(RVA_BREATH_STAM, kSigBreathStam, sizeof(kSigBreathStam), &ptr)) {
        const BYTE nops6[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        const BYTE nops3[3] = { 0x90, 0x90, 0x90 };
        if (PatchBytes(ptr, nops6, 6) && PatchBytes(ptr + 11, nops3, 3)) {
            g_status.breathOfDeathPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Adjusted Breath of Death (0x02): restored Rank 1 stamina drain (rank*X).");
        }
    }

    // 22. Sacrifice (0x42)
    if (VerifySig(RVA_SACRIFICE_GUARD, kSigSacrificeGuard, sizeof(kSigSacrificeGuard), &ptr)) {
        if (InstallJumpDetour(ptr, SACRIFICE_GUARD_LEN, &HookSacrificeFullHpGuard, g_savedSacrificeGuard)) {
            g_status.sacrificePatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Sacrifice (0x42): no stamina drain when already at full HP.");
        }
    }

    // 23. Reflect Wounds (0x2D)
    if (VerifySig(RVA_REFLECT_WOUNDS, kSigReflectWounds, sizeof(kSigReflectWounds), &ptr)) {
        if (InstallJumpDetour(ptr, REFLECT_WOUNDS_LEN, &HookReflectWounds, g_savedReflectWounds)) {
            g_status.reflectWoundsPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Reflect Wounds (0x2D): Physical damage type + anti-recursion guard.");
        }
    }

    // 24. Holy Ground (0x2F)
    if (VerifySig(RVA_HOLY_GROUND_DOT, kSigHolyGroundDot, sizeof(kSigHolyGroundDot), &ptr)) {
        if (InstallJumpDetour(ptr, HOLY_GROUND_DOT_LEN, &HookHolyGroundDoT, g_savedHolyGroundDot)) {
            g_status.holyGroundPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Adjusted Holy Ground (0x2F): -X HP/s (R3) / -2X HP/s (R4) DoT + tag 0x2F.");
        }
    }

    // 25. Ball of Lightning (0x3A)
    if (VerifySig(RVA_BALL_LIGHTNING_RAD, kSigBallLightningRad, sizeof(kSigBallLightningRad), &ptr)) {
        const BYTE off128 = 0x28;
        if (PatchBytes(ptr + 8, &off128, 1)) {
            g_status.ballOfLightningPatched = true;
            ++applied;
            LogInfo("[SpellFixes] Fixed Ball of Lightning (0x3A): spawn radius x2-x2 -> x2-x1.");
        }
    }

    LogInfo("[SpellFixes] Initialization complete (%d/22 spell fix groups active).", applied);
}

void SpellFixesShutdown() {
    if (g_exeBase != 0x00400000u) return;
    if (g_status.crucifixionPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_CRUCIFIXION_DMG), g_savedCrucifixionDmg, CRUCIFIXION_DMG_LEN);
        const BYTE push1 = 0x01;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_CRUCIFIXION_R4DUR + 11), &push1, 1);
    }
    if (g_status.plaguePatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_PLAGUE_DUR), kSigPlagueDur, sizeof(kSigPlagueDur));
    }
    if (g_status.divineWrathPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_WRATH_OBJX + 5), kSigDivineWrathObjX + 5, 6);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_DIVINE_WRATH_DMG + DIVINE_WRATH_DMG_OFF), g_savedDivineWrathDmg, DIVINE_WRATH_DMG_LEN);
    }
    if (g_status.purgePatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_PURGE_LOOP), g_savedPurgeLoop, PURGE_LOOP_LEN);
    }
    if (g_status.oobChecksPatched) {
        const BYTE b0f = 0x0F;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_PROTECTION_OOB + 6), &b0f, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_LEVITATION_OOB + 6), &b0f, 1);
    }
    if (g_status.infernalHoundsPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_INFERNAL_HOUNDS), kSigInfernalHounds, sizeof(kSigInfernalHounds));
    }
    if (g_status.regenerationPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_REGEN_SWAP), g_savedRegenSwap, REGEN_SWAP_LEN);
    }
    if (g_status.stormPatched) {
        const BYTE jg = 0x7F, lvlOff = 0x20;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STORM_DUR + 4), &jg, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STORM_STAT3A + 4), &lvlOff, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STORM_RANGED + 4), &jg, 1);
    }
    if (g_status.stoneSkinPatched) {
        const BYTE lvlOff = 0x20;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STONESKIN_RANK + 2), &lvlOff, 1);
    }
    if (g_status.levitationManaPatched) {
        const BYTE div3 = 0x03;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_LEVITATION_MANA + 9), &div3, 1);
    }
    if (g_status.shatterManaPatched) {
        const BYTE lvlOff = 0xFC;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SHATTER_MANA1 + 3), &lvlOff, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SHATTER_MANA2 + 3), &lvlOff, 1);
    }
    if (g_status.insightPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_INSIGHT_PRE), g_savedInsightPre, INSIGHT_PRE_LEN);
    }
    if (g_status.haloPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_HALO_PRE), g_savedHaloPre, HALO_PRE_LEN);
        const BYTE tag1d = 0x1D;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_HALO_TAG + 4), &tag1d, 1);
    }
    if (g_status.lightEnduranceNoStackPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_LIGHT_PRE), g_savedLightPre, LIGHT_PRE_LEN);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_ENDURANCE_PRE), g_savedEndurancePre, ENDURANCE_PRE_LEN);
    }
    if (g_status.manaUnderflowGuardPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_MANA_CLAMP), g_savedManaClamp, MANA_CLAMP_LEN);
    }
    if (g_status.turnToAshesPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_TURN_TO_ASHES + 2), kSigTurnToAshes + 2, 5);
    }
    if (g_status.vampirismPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_VAMPIRISM_DMG), g_savedVampirismDmg, VAMPIRISM_DMG_LEN);
    }
    if (g_status.breathOfDeathPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_BREATH_STAM), kSigBreathStam, sizeof(kSigBreathStam));
    }
    if (g_status.sacrificePatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SACRIFICE_GUARD), g_savedSacrificeGuard, SACRIFICE_GUARD_LEN);
    }
    if (g_status.reflectWoundsPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_REFLECT_WOUNDS), g_savedReflectWounds, REFLECT_WOUNDS_LEN);
    }
    if (g_status.holyGroundPatched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_HOLY_GROUND_DOT), g_savedHolyGroundDot, HOLY_GROUND_DOT_LEN);
    }
    if (g_status.ballOfLightningPatched) {
        const BYTE off130 = 0x30;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_BALL_LIGHTNING_RAD + 8), &off130, 1);
    }
    g_status = {};
}

SpellFixStatus SpellFixesGetStatus() {
    return g_status;
}
