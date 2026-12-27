#include "skill_fixes.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR)
static constexpr uintptr_t ADDR_GET_STAT        = 0x004853A0u; // FUN_004853a0 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_GET_SKILL_RANK  = 0x00485FD0u; // FUN_00485fd0 (__thiscall, RET 0x4)
static constexpr uintptr_t ADDR_ADD_EFFECT      = 0x004878D0u; // FUN_004878d0 (__thiscall, RET 0x3C)
static constexpr uintptr_t ADDR_GAME_RAND       = 0x00621D7Au; // _rand (__cdecl)

using PFN_GetStat      = uint32_t (__fastcall*)(void* pChar, void* unusedEdx, uint32_t statId, uint32_t* pOutBase, uint32_t flags);
using PFN_GetSkillRank = uint8_t  (__fastcall*)(void* pChar, void* unusedEdx, uint32_t skillId);
using PFN_AddEffect    = int32_t  (__fastcall*)(void* pChar, void* unusedEdx,
                                                uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4,
                                                uint32_t a5, int32_t a6, float a7, uint32_t a8,
                                                int32_t a9, uint32_t a10, uint32_t a11, uint32_t a12,
                                                uint32_t a13, uint32_t a14, uint32_t a15);
using PFN_GameRand     = int (__cdecl*)();

static SkillFixStatus g_status = {};
static uintptr_t      g_exeBase = 0;

// ============================================================================
// Pure-logic formulas (shared between live hooks and unit tests)
// ============================================================================

int SkillFixesComputeDefenseRank4Penalty(int hp, int damage, int skillLevel) {
    if (hp <= 0 || damage < hp) return 0;
    int overkill = damage - (hp - 1);
    int denom = skillLevel - 15;
    if (denom < 1) denom = 1; // Prevents divide-by-zero crash when debuffed <= 15
    int penalty = (overkill * 2) / denom;
    if (penalty < 1) penalty = 1;
    return -penalty;
}

int SkillFixesComputeHolyAuraReducedAttack(int baseAttack, int skillLevel, int skillRank) {
    if (skillLevel <= 0 || skillRank <= 0) return baseAttack;
    int reduction = 10;
    if (skillRank > 1) {
        int extra = skillLevel - 5;
        if (extra < 0) extra = 0;
        reduction += extra;
    }
    if (reduction > 100) reduction = 100;
    return (baseAttack * (100 - reduction)) / 100;
}

int SkillFixesComputeFlagellantismR4ResistChance(int skillLevel, int skillRank) {
    if (skillRank < 4) return 0;
    int extra = skillLevel - 15;
    if (extra < 1) return 0;
    int chance = extra * 10;
    if (chance > 100) chance = 100;
    return chance;
}

int SkillFixesComputeThievingStaminaDiscountPct(int skillLevel, int skillRank) {
    int pct = 0;
    if (skillRank > 1) {
        int extra = skillLevel - 5;
        if (extra < 0) extra = 0;
        pct = extra * 4;
    }
    if (skillRank > 3) {
        pct += skillLevel;
    }
    if (pct > 100) pct = 100;
    return pct;
}

bool SkillFixesComputeStealthR4StayHidden(int roll1To100, int skillLevel, int skillRank) {
    if (skillRank < 4) return false;
    int extra = skillLevel - 15;
    if (extra < 1) return false;
    return roll1To100 <= (extra * 9);
}

bool SkillFixesComputeStealingR3Discovered(int roll1To100, int skillLevel, int skillRank) {
    if (skillRank < 3) return true;
    int extra = skillLevel - 10;
    if (extra < 1) return true;
    return roll1To100 > (extra * 6);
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
    if (patchLen < 5) return false;
    memcpy(savedOrig, site, patchLen);
    BYTE buf[16];
    if (patchLen > sizeof(buf)) return false;
    buf[0] = 0xE9; // JMP rel32
    intptr_t rel = reinterpret_cast<intptr_t>(target) - (reinterpret_cast<intptr_t>(site) + 5);
    int32_t rel32 = static_cast<int32_t>(rel);
    memcpy(buf + 1, &rel32, 4);
    for (size_t i = 5; i < patchLen; ++i) buf[i] = 0x90;
    return PatchBytes(site, buf, patchLen);
}

// ============================================================================
// FIX #6: Defense (0x5D) Rank 4 Detour @ FUN_00461bb0 (0x00461F22 -> 0x004620CD)
// ============================================================================

static constexpr uintptr_t RVA_DEFENSE_R4_SIG     = 0x00061F16u;
static constexpr size_t    DEFENSE_R4_JMP_OFF     = 12; // VA 0x00461F22
static constexpr size_t    DEFENSE_R4_JMP_LEN     = 9;  // Replaces 00461f22 (3) + 00461f25 (6)
static constexpr uintptr_t ADDR_DEFENSE_R4_RESUME = 0x004620CDu;

static const BYTE kSigDefenseR4[30] = {
    0x8B, 0x55, 0xE4,                   // MOV EDX, [EBP - 0x1C]
    0x3B, 0x55, 0xDC,                   // CMP EDX, [EBP - 0x24]
    0x0F, 0x8D, 0xAB, 0x01, 0x00, 0x00, // JGE 0x004620CD
    0x8B, 0x45, 0xF8,                   // MOV EAX, [EBP - 0x08]
    0x8B, 0x88, 0xC4, 0x09, 0x00, 0x00, // MOV ECX, [EAX + 0x9C4]
    0x83, 0xE9, 0x01,                   // SUB ECX, 1
    0x2B, 0x4D, 0x14,                   // SUB ECX, [EBP + 0x14]
    0x89, 0x4D, 0xE0                    // MOV [EBP - 0x20], ECX
};

static BYTE g_savedDefenseR4[DEFENSE_R4_JMP_LEN] = {};

static void __stdcall HandleDefenseRank4Survive(BYTE* pTarget, int32_t targetIdx, int32_t* pDamage) {
    __try {
        if (!pTarget || !pDamage) return;
        const int32_t hp = *reinterpret_cast<const int32_t*>(pTarget + 0x9C4);
        const int32_t dmg = *pDamage;
        if (hp <= 0 || dmg < hp) return;

        auto fnGetStat   = reinterpret_cast<PFN_GetStat>(ADDR_GET_STAT);
        auto fnAddEffect = reinterpret_cast<PFN_AddEffect>(ADDR_ADD_EFFECT);

        const int32_t skillLvl = static_cast<int32_t>(fnGetStat(pTarget, nullptr, 0x5Du, nullptr, 0));
        const int32_t penalty  = SkillFixesComputeDefenseRank4Penalty(hp, dmg, skillLvl);

        const int32_t con   = static_cast<int32_t>(fnGetStat(pTarget, nullptr, 2u, nullptr, 0));
        int32_t durMs       = (100 - con) * 1000;
        if (durMs < 1000) durMs = 1000;

        // Search existing Attack (0x16) debuff from Defense R4 WITH proper loop increment & break!
        const uint32_t count = *reinterpret_cast<const uint32_t*>(pTarget + 0x9EC);
        BYTE* buffs = *reinterpret_cast<BYTE**>(pTarget + 0x9E8);
        bool updated = false;
        if (buffs && count < 4096u) {
            for (uint32_t i = 0; i < count; ++i) {
                BYTE* entry = buffs + i * 0x58u;
                if (entry[0x04] == 0x00 &&
                    static_cast<int8_t>(entry[0x0C]) == -1 &&
                    entry[0x14] == 0x16) {
                    float* pVal = reinterpret_cast<float*>(entry + 0x18);
                    if (static_cast<float>(penalty) < *pVal) {
                        *pVal = static_cast<float>(penalty);
                    }
                    int64_t* pExp = reinterpret_cast<int64_t*>(entry + 0x20);
                    *pExp += static_cast<int64_t>(durMs);
                    updated = true;
                    break;
                }
            }
        }

        if (!updated) {
            fnAddEffect(pTarget, nullptr,
                        0u, 0u, 0xFFu, 0x16u, 0u, targetIdx,
                        static_cast<float>(penalty),
                        static_cast<uint32_t>(durMs),
                        durMs >> 31,
                        0u, 0u, 0u, 0u, 0u, 0u);
        }

        // Actually save the paladin from the lethal blow (leaves at 1 HP, matching Spiritual Shield!)
        *pDamage = hp - 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("[SkillFixes] Exception inside HandleDefenseRank4Survive!");
    }
}

static __declspec(naked) void Detour_DefenseRank4() {
    __asm {
        lea  eax, [ebp + 0x14]       // &damage (param_5)
        push eax
        push dword ptr [ebp + 0x0C]  // targetIdx (param_3)
        push dword ptr [ebp - 0x08]  // pTarget (local_c)
        call HandleDefenseRank4Survive
        mov  eax, ADDR_DEFENSE_R4_RESUME
        jmp  eax
    }
}

// ============================================================================
// FIX #10: Flagellantism (0x52) Rank 4 Detour @ FUN_0043d680 (0x0043F677 -> 0x0043F6D3)
// ============================================================================

static constexpr uintptr_t RVA_FLAGELLANT_R4_SIG     = 0x0003F677u;
static constexpr size_t    FLAGELLANT_R4_JMP_LEN     = 6; // Replaces 0043f677 (4) + 0043f67b (2)
static constexpr uintptr_t ADDR_FLAGELLANT_R4_RESUME = 0x0043F6D3u;

static const BYTE kSigFlagellantR4[24] = {
    0x83, 0x7D, 0xE8, 0x00,             // CMP [EBP - 0x18], 0
    0x74, 0x56,                         // JZ 0x0043F6D3
    0x6A, 0x52,                         // PUSH 0x52
    0x8B, 0x4D, 0xE8,                   // MOV ECX, [EBP - 0x18]
    0xE8, 0x49, 0x69, 0x04, 0x00,       // CALL 0x00485fd0
    0x0F, 0xB6, 0xD0,                   // MOVZX EDX, AL
    0x83, 0xFA, 0x04,                   // CMP EDX, 4
    0x7C, 0x44                          // JL 0x0043F6D3
};

static BYTE g_savedFlagellantR4[FLAGELLANT_R4_JMP_LEN] = {};

static uint32_t __stdcall HandleFlagellantismR4Resist(BYTE* pDefender) {
    __try {
        if (!pDefender) return 0;
        auto fnGetRank = reinterpret_cast<PFN_GetSkillRank>(ADDR_GET_SKILL_RANK);
        auto fnGetStat = reinterpret_cast<PFN_GetStat>(ADDR_GET_STAT);
        auto fnRand    = reinterpret_cast<PFN_GameRand>(ADDR_GAME_RAND);

        const uint8_t rank = fnGetRank(pDefender, nullptr, 0x52u);
        if (rank < 4) return 0;

        const int32_t lvl = static_cast<int32_t>(fnGetStat(pDefender, nullptr, 0x52u, nullptr, 0));
        const int chance  = SkillFixesComputeFlagellantismR4ResistChance(lvl, rank);
        if (chance <= 0) return 0;

        const int r    = fnRand();
        const int roll = ((r * 100) / 32768) + 1;
        return (roll <= chance) ? 1u : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static __declspec(naked) void Detour_FlagellantismR4() {
    __asm {
        push dword ptr [ebp - 0x4C]  // pDefender (local_50) - NOT attacker [ebp-0x18]!
        call HandleFlagellantismR4Resist
        mov  dword ptr [ebp - 0x58], eax // local_5c = 1 if resisted interrupt, else 0
        mov  eax, ADDR_FLAGELLANT_R4_RESUME
        jmp  eax
    }
}

// ============================================================================
// Inline byte-patch signatures (all verified byte-for-byte via Ghidra)
// ============================================================================

// FIX #7: Shield Use (0x58) Ranks 2 & 3 @ FUN_0043d130
static constexpr uintptr_t RVA_SHIELD_R2_SIG = 0x0003D34Bu;
static const BYTE kSigShieldR2[34] = {
    0x6A, 0x4F,                         // PUSH 0x4F -> 0x58 (+1)
    0x8B, 0x4D, 0xE4,                   // MOV ECX, [EBP - 0x1C]
    0xE8, 0x7B, 0x8C, 0x04, 0x00,       // CALL 0x00485fd0
    0x0F, 0xB6, 0xC0,                   // MOVZX EAX, AL
    0x83, 0xF8, 0x02,                   // CMP EAX, 2
    0x0F, 0x8C, 0x8F, 0x00, 0x00, 0x00, // JL 0x0043D3F0
    0x8B, 0x4D, 0x10,                   // MOV ECX, [EBP + 0x10]
    0x83, 0xE1, 0x01,                   // AND ECX, 1
    0x0F, 0x84, 0x83, 0x00, 0x00, 0x00  // JZ 0x0043D3F0 -> 0x37 (0x0043D3A4 Rank 3) (+30)
};

static constexpr uintptr_t RVA_SHIELD_R3_SIG = 0x0003D3A4u;
static const BYTE kSigShieldR3[24] = {
    0x6A, 0x4F,                         // PUSH 0x4F -> 0x58 (+1)
    0x8B, 0x4D, 0xE4,                   // MOV ECX, [EBP - 0x1C]
    0xE8, 0x22, 0x8C, 0x04, 0x00,       // CALL 0x00485fd0
    0x0F, 0xB6, 0xC0,                   // MOVZX EAX, AL
    0x83, 0xF8, 0x03,                   // CMP EAX, 3
    0x7C, 0x3A,                         // JL 0x0043D3F0
    0x83, 0x7D, 0xF8, 0x00,             // CMP [EBP - 0x08], 0
    0x74, 0x34                          // JZ 0x0043D3F0
};

// FIX #8: Enemy Estimation (0x5B) Rank 3 Defense @ FUN_0043d470
static constexpr uintptr_t RVA_ESTIM_R3_SIG = 0x0003D545u;
static const BYTE kSigEstimR3[14] = {
    0x8B, 0x55, 0xF4,                   // MOV EDX, [EBP - 0x0C]
    0x8B, 0x82, 0xEC, 0x0C, 0x00, 0x00, // MOV EAX, [EDX + 0xCEC]
    0x3B, 0x45, 0x0C,                   // CMP EAX, [EBP + 0x0C] -> 0x10 (+11)
    0x75, 0x37                          // JNZ 0x0043D58A
};

// FIX #9: Holy Aura (0x51) Ranks 1 & 2 @ FUN_0043d680
static constexpr uintptr_t RVA_HOLYAURA_ZERO_SIG = 0x0003DCC4u;
static const BYTE kSigHolyAuraZero[18] = {
    0xE8, 0xD7, 0x76, 0x04, 0x00,       // CALL 0x004853a0
    0x89, 0x45, 0xF8,                   // MOV [EBP - 0x08], EAX
    0x83, 0x7D, 0xF8, 0x00,             // CMP [EBP - 0x08], 0
    0x0F, 0x8C, 0x96, 0x00, 0x00, 0x00  // JL 0x0043DD6C -> 0x8E (JLE) (+13)
};

static constexpr uintptr_t RVA_HOLYAURA_MATH_SIG = 0x0003DD4Du;
static const BYTE kSigHolyAuraMath[31] = {
    0x83, 0x7D, 0xF8, 0x64,             // CMP [EBP - 0x08], 100
    0x7E, 0x07,                         // JLE +7
    0xC7, 0x45, 0xF8, 0x64, 0x00, 0x00, 0x00, // MOV [EBP - 0x08], 100
    0x8B, 0x45, 0x14,                   // MOV EAX, [EBP + 0x14]
    0x0F, 0xAF, 0x45, 0xF8,             // IMUL EAX, [EBP - 0x08]
    0x99,                               // CDQ
    0xB9, 0x64, 0x00, 0x00, 0x00,       // MOV ECX, 100
    0xF7, 0xF9,                         // IDIV ECX
    0x89, 0x45, 0x14                    // MOV [EBP + 0x14], EAX
};
static const BYTE kPatchHolyAuraMath[31] = {
    0x8B, 0x4D, 0xA0,                   // MOV ECX, [EBP - 0x60] (local_64 = reduction %)
    0x83, 0xF9, 0x64,                   // CMP ECX, 100
    0x7E, 0x03,                         // JLE +3
    0x6A, 0x64, 0x59,                   // PUSH 100; POP ECX
    0x6A, 0x64, 0x58,                   // PUSH 100; POP EAX
    0x2B, 0xC1,                         // SUB EAX, ECX (100 - reduction)
    0x0F, 0xAF, 0x45, 0x14,             // IMUL EAX, [EBP + 0x14]
    0x99,                               // CDQ
    0x6A, 0x64, 0x59,                   // PUSH 100; POP ECX
    0xF7, 0xF9,                         // IDIV ECX
    0x89, 0x45, 0x14,                   // MOV [EBP + 0x14], EAX
    0x90, 0x90                          // NOP; NOP
};

// FIX #11: Wisdom (0x54) Rank 3 @ FUN_004655d0
static constexpr uintptr_t RVA_WISDOM_R3_SIG = 0x00066890u;
static const BYTE kSigWisdomR3[19] = {
    0x8B, 0x4C, 0x88, 0x04,             // MOV ECX, [EAX+ECX*4+4]
    0xE8, 0x07, 0xEB, 0x01, 0x00,       // CALL 0x004853a0
    0x83, 0xE8, 0x0F,                   // SUB EAX, 0x0F -> 0x0A (+11)
    0x89, 0x45, 0xD4,                   // MOV [EBP - 0x2C], EAX
    0x83, 0x7D, 0xD4, 0x00              // CMP [EBP - 0x2C], 0
};

// FIX #12: Ambush (0x61) Rank 3 @ FUN_0043d680
static constexpr uintptr_t RVA_AMBUSH_R3_SIG = 0x0003E283u;
static const BYTE kSigAmbushR3[17] = {
    0x6A, 0x00,                         // PUSH 0
    0x6A, 0x00,                         // PUSH 0
    0x6A, 0x58,                         // PUSH 0x58 -> 0x61 (+5)
    0x8B, 0x4D, 0xB4,                   // MOV ECX, [EBP - 0x4C] -> 0xE8 pAttacker (+8)
    0xE8, 0x0F, 0x71, 0x04, 0x00,       // CALL 0x004853a0
    0x83, 0xE8, 0x0A                    // SUB EAX, 10
};

// FIX #13A: Stealth (0x62) Rank 4 @ FUN_0048db30
static constexpr uintptr_t RVA_STEALTH_R4_SIG = 0x0008DBAFu;
static const BYTE kSigStealthR4[16] = {
    0x8B, 0x45, 0xF4,                   // MOV EAX, [EBP - 0x0C]
    0x6B, 0xC0, 0x09,                   // IMUL EAX, EAX, 9
    0x39, 0x45, 0xFC,                   // CMP [EBP - 0x04], EAX
    0x7D, 0x47,                         // JGE 0x0048DC01 -> 0x7E (JLE) (+9)
    0x6A, 0x62,                         // PUSH 0x62
    0x8B, 0x4D, 0xE8                    // MOV ECX, [EBP - 0x18]
};

// FIX #13B: Stealth (0x62) Rank 2+ Stamina Cost @ FUN_0048cb70
static constexpr uintptr_t RVA_STEALTH_R2_SIG = 0x0008D09Cu;
static const BYTE kSigStealthR2[20] = {
    0xC7, 0x45, 0xF8, 0xE7, 0xFF, 0xFF, 0xFF, // MOV [EBP - 0x08], -25
    0x0F, 0xB6, 0x4D, 0xF3,                   // MOVZX ECX, byte ptr [EBP - 0x0D]
    0x83, 0xF9, 0x02,                         // CMP ECX, 2
    0x7F, 0x49,                               // JG 0x0048D0F5 -> 0x7C (JL) (+14)
    0x0F, 0xB6, 0x55, 0xF2                    // MOVZX EDX, byte ptr [EBP - 0x0E]
};

// FIX #14: Stealing (0x63) Rank 3 Undetected @ FUN_00561be0
static constexpr uintptr_t RVA_STEALING_R3_SIG = 0x00161F22u;
static const BYTE kSigStealingR3[17] = {
    0x8B, 0x4D, 0xA8,                   // MOV ECX, [EBP - 0x58]
    0x6B, 0xC9, 0x06,                   // IMUL ECX, ECX, 6
    0x33, 0xD2,                         // XOR EDX, EDX
    0x39, 0x4D, 0xB0,                   // CMP [EBP - 0x50], ECX
    0x0F, 0x9E, 0xC2,                   // SETLE DL -> 0x9F (SETG DL) (+12)
    0x88, 0x55, 0xF7                    // MOV [EBP - 0x09], DL
};

// FIX #15: Thieving (0x64) Rank 2 Stamina Cost @ FUN_0055ee10 (Lockpicking + Trap Disarming)
static constexpr uintptr_t RVA_THIEVING_LOCK_SIG = 0x0015FBCEu;
static const BYTE kSigThievingLock[61] = {
    0xE8, 0xCD, 0x57, 0xF2, 0xFF,             // CALL 0x004853a0
    0x83, 0xE8, 0x0A,                         // SUB EAX, 0x0A -> 0x05 (+7)
    0x89, 0x85, 0xAC, 0xFA, 0xFF, 0xFF,
    0x83, 0xBD, 0xAC, 0xFA, 0xFF, 0xFF, 0x00,
    0x7F, 0x0E,
    0xC7, 0x85, 0xA8, 0xFA, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xEB, 0x0E,
    0xEB, 0x0C,
    0x8B, 0x95, 0xAC, 0xFA, 0xFF, 0xFF,
    0x89, 0x95, 0xA8, 0xFA, 0xFF, 0xFF,
    0x8B, 0x85, 0xA8, 0xFA, 0xFF, 0xFF,
    0x6B, 0xC0, 0x06,                         // IMUL EAX, EAX, 6 -> 4 (+57)
    0x89, 0x45, 0x9C
};

static constexpr uintptr_t RVA_THIEVING_TRAP_SIG = 0x001605A4u;
static const BYTE kSigThievingTrap[61] = {
    0xE8, 0xF7, 0x4D, 0xF2, 0xFF,             // CALL 0x004853a0
    0x83, 0xE8, 0x0A,                         // SUB EAX, 0x0A -> 0x05 (+7)
    0x89, 0x85, 0x88, 0xFA, 0xFF, 0xFF,
    0x83, 0xBD, 0x88, 0xFA, 0xFF, 0xFF, 0x00,
    0x7F, 0x0E,
    0xC7, 0x85, 0x84, 0xFA, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xEB, 0x0E,
    0xEB, 0x0C,
    0x8B, 0x95, 0x88, 0xFA, 0xFF, 0xFF,
    0x89, 0x95, 0x84, 0xFA, 0xFF, 0xFF,
    0x8B, 0x85, 0x84, 0xFA, 0xFF, 0xFF,
    0x6B, 0xC0, 0x06,                         // IMUL EAX, EAX, 6 -> 4 (+57)
    0x89, 0x85, 0x68
};

// FIX #16: Inquisitorial Magic (0x49) Alignment Scaling @ FUN_004853a0
static constexpr uintptr_t RVA_INQ_MAGIC_ALIGN_SIG = 0x00085555u;
static const BYTE kSigInqMagicAlign[27] = {
    0x0F, 0xB6, 0x55, 0x08,             // MOVZX EDX, byte ptr [EBP + 0x08]
    0x83, 0xFA, 0x46,                   // CMP EDX, 0x46
    0x74, 0x12,                         // JZ 0x00485570
    0x0F, 0xB6, 0x45, 0x08,             // MOVZX EAX, byte ptr [EBP + 0x08]
    0x83, 0xF8, 0x47,                   // CMP EAX, 0x47
    0x74, 0x09,                         // JZ 0x00485570
    0x0F, 0xB6, 0x4D, 0x08,             // MOVZX ECX, byte ptr [EBP + 0x08]
    0x83, 0xF9, 0x48,                   // CMP ECX, 0x48 -> 0x49 (+24)
    0x75, 0x20                          // JNZ 0x00485590 -> 0x77 (JA) (+25)
};

// ============================================================================
// Init / Shutdown
// ============================================================================

void SkillFixesInit() {
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    g_exeBase = reinterpret_cast<uintptr_t>(hExe);

    if (g_config.fixAllHeroSkillBugs) {
        BYTE* p = nullptr;

        // FIX #6: Defense (0x5D) Rank 4 (infinite loop + lethal survival + sign + div-by-zero)
        if (VerifySig(RVA_DEFENSE_R4_SIG, kSigDefenseR4, sizeof(kSigDefenseR4), &p)) {
            if (InstallJumpDetour(p + DEFENSE_R4_JMP_OFF, DEFENSE_R4_JMP_LEN, &Detour_DefenseRank4, g_savedDefenseR4)) {
                g_status.defenseRank4Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #6: Defense (0x5D) Rank 4 infinite loop, lethal-hit survival, sign & div-by-zero patched at 0x%p!", p + DEFENSE_R4_JMP_OFF);
            }
        } else {
            LogWarn("[SkillFixes] Defense Rank 4 signature mismatch - skipping Fix #6.");
        }

        // FIX #7: Shield Use (0x58) Ranks 2 & 3
        BYTE* pR2 = nullptr;
        BYTE* pR3 = nullptr;
        if (VerifySig(RVA_SHIELD_R2_SIG, kSigShieldR2, sizeof(kSigShieldR2), &pR2) &&
            VerifySig(RVA_SHIELD_R3_SIG, kSigShieldR3, sizeof(kSigShieldR3), &pR3)) {
            const BYTE b58 = 0x58;
            const BYTE b37 = 0x37;
            if (PatchBytes(pR2 + 1, &b58, 1) &&
                PatchBytes(pR2 + 30, &b37, 1) &&
                PatchBytes(pR3 + 1, &b58, 1)) {
                g_status.shieldUsePatched = true;
                LogInfo("[SkillFixes] APPLIED FIX #7: Shield Use (0x58) Ranks 2 & 3 wrong skill (0x4F->0x58) & melee Rank 3 jump patched!");
            }
        } else {
            LogWarn("[SkillFixes] Shield Use signature mismatch - skipping Fix #7.");
        }

        // FIX #8: Enemy Estimation (0x5B) Rank 3 Defense
        if (VerifySig(RVA_ESTIM_R3_SIG, kSigEstimR3, sizeof(kSigEstimR3), &p)) {
            const BYTE b10 = 0x10;
            if (PatchBytes(p + 11, &b10, 1)) {
                g_status.enemyEstimationPatched = true;
                LogInfo("[SkillFixes] APPLIED FIX #8: Enemy Estimation (0x5B) Rank 3 Defense (self->attackerIdx) patched at 0x%p!", p + 11);
            }
        } else {
            LogWarn("[SkillFixes] Enemy Estimation signature mismatch - skipping Fix #8.");
        }

        // FIX #9: Holy Aura (0x51) Ranks 1 & 2
        BYTE* pZero = nullptr;
        BYTE* pMath = nullptr;
        if (VerifySig(RVA_HOLYAURA_ZERO_SIG, kSigHolyAuraZero, sizeof(kSigHolyAuraZero), &pZero) &&
            VerifySig(RVA_HOLYAURA_MATH_SIG, kSigHolyAuraMath, sizeof(kSigHolyAuraMath), &pMath)) {
            const BYTE bJle = 0x8E;
            if (PatchBytes(pZero + 13, &bJle, 1) &&
                PatchBytes(pMath, kPatchHolyAuraMath, sizeof(kPatchHolyAuraMath))) {
                g_status.holyAuraPatched = true;
                LogInfo("[SkillFixes] APPLIED FIX #9: Holy Aura (0x51) Ranks 1 & 2 inverted attack formula & level-0 trigger patched!");
            }
        } else {
            LogWarn("[SkillFixes] Holy Aura signature mismatch - skipping Fix #9.");
        }

        // FIX #10: Flagellantism (0x52) Rank 4
        if (VerifySig(RVA_FLAGELLANT_R4_SIG, kSigFlagellantR4, sizeof(kSigFlagellantR4), &p)) {
            if (InstallJumpDetour(p, FLAGELLANT_R4_JMP_LEN, &Detour_FlagellantismR4, g_savedFlagellantR4)) {
                g_status.flagellantismRank4Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #10: Flagellantism (0x52) Rank 4 crit-interrupt resist (attacker->defender & rank->level) patched at 0x%p!", p);
            }
        } else {
            LogWarn("[SkillFixes] Flagellantism Rank 4 signature mismatch - skipping Fix #10.");
        }

        // FIX #11: Wisdom (0x54) Rank 3
        if (VerifySig(RVA_WISDOM_R3_SIG, kSigWisdomR3, sizeof(kSigWisdomR3), &p)) {
            const BYTE b0A = 0x0A;
            if (PatchBytes(p + 11, &b0A, 1)) {
                g_status.wisdomRank3Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #11: Wisdom (0x54) Rank 3 cast chance offset (-15 -> -10) patched at 0x%p!", p + 11);
            }
        } else {
            LogWarn("[SkillFixes] Wisdom Rank 3 signature mismatch - skipping Fix #11.");
        }

        // FIX #12: Ambush (0x61) Rank 3
        if (VerifySig(RVA_AMBUSH_R3_SIG, kSigAmbushR3, sizeof(kSigAmbushR3), &p)) {
            const BYTE b61 = 0x61;
            const BYTE bE8 = 0xE8;
            if (PatchBytes(p + 5, &b61, 1) && PatchBytes(p + 8, &bE8, 1)) {
                g_status.ambushRank3Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #12: Ambush (0x61) Rank 3 crit bonus (defender ShieldUse -> attacker Ambush) patched at 0x%p!", p);
            }
        } else {
            LogWarn("[SkillFixes] Ambush Rank 3 signature mismatch - skipping Fix #12.");
        }

        // FIX #13: Stealth (0x62) Ranks 2 & 4
        BYTE* pStR4 = nullptr;
        BYTE* pStR2 = nullptr;
        if (VerifySig(RVA_STEALTH_R4_SIG, kSigStealthR4, sizeof(kSigStealthR4), &pStR4) &&
            VerifySig(RVA_STEALTH_R2_SIG, kSigStealthR2, sizeof(kSigStealthR2), &pStR2)) {
            const BYTE bJle = 0x7E;
            const BYTE bJl  = 0x7C;
            if (PatchBytes(pStR4 + 9, &bJle, 1) && PatchBytes(pStR2 + 14, &bJl, 1)) {
                g_status.stealthPatched = true;
                LogInfo("[SkillFixes] APPLIED FIX #13: Stealth (0x62) Rank 2 stamina discount (JG->JL) & Rank 4 stay-hidden (JGE->JLE) patched!");
            }
        } else {
            LogWarn("[SkillFixes] Stealth signature mismatch - skipping Fix #13.");
        }

        // FIX #14: Stealing (0x63) Rank 3 Undetected
        if (VerifySig(RVA_STEALING_R3_SIG, kSigStealingR3, sizeof(kSigStealingR3), &p)) {
            const BYTE bSetg = 0x9F;
            if (PatchBytes(p + 12, &bSetg, 1)) {
                g_status.stealingRank3Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #14: Stealing (0x63) Rank 3 undetected roll (SETLE->SETG) patched at 0x%p!", p + 12);
            }
        } else {
            LogWarn("[SkillFixes] Stealing Rank 3 signature mismatch - skipping Fix #14.");
        }

        // FIX #15: Thieving (0x64) Rank 2 Stamina Cost (Lockpicking + Trap Disarming)
        BYTE* pLock = nullptr;
        BYTE* pTrap = nullptr;
        if (VerifySig(RVA_THIEVING_LOCK_SIG, kSigThievingLock, sizeof(kSigThievingLock), &pLock) &&
            VerifySig(RVA_THIEVING_TRAP_SIG, kSigThievingTrap, sizeof(kSigThievingTrap), &pTrap)) {
            const BYTE b05 = 0x05;
            const BYTE b04 = 0x04;
            if (PatchBytes(pLock + 7, &b05, 1) && PatchBytes(pLock + 57, &b04, 1) &&
                PatchBytes(pTrap + 7, &b05, 1) && PatchBytes(pTrap + 57, &b04, 1)) {
                g_status.thievingRank2Patched = true;
                LogInfo("[SkillFixes] APPLIED FIX #15: Thieving (0x64) Rank 2 stamina discount (-10/*6 -> -5/*4) patched for locks & traps!");
            }
        } else {
            LogWarn("[SkillFixes] Thieving Rank 2 signature mismatch - skipping Fix #15.");
        }
    }

    if (g_config.fixInquisitorialMagicAlignment) {
        BYTE* p = nullptr;
        if (VerifySig(RVA_INQ_MAGIC_ALIGN_SIG, kSigInqMagicAlign, sizeof(kSigInqMagicAlign), &p)) {
            const BYTE patch2[2] = { 0x49, 0x77 }; // CMP ECX, 0x49; JA 0x00485590
            if (PatchBytes(p + 24, patch2, 2)) {
                g_status.inquisitorialAlignPatched = true;
                LogInfo("[SkillFixes] APPLIED FIX #16: Inquisitorial Magic (0x49) aligned with Good alignment (100+Align) at 0x%p!", p + 24);
            }
        } else {
            LogWarn("[SkillFixes] Inquisitorial Magic alignment signature mismatch - skipping Fix #16.");
        }
    }
}

void SkillFixesShutdown() {
    if (g_exeBase == 0) return;

    if (g_status.defenseRank4Patched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_DEFENSE_R4_SIG + DEFENSE_R4_JMP_OFF),
                   g_savedDefenseR4, sizeof(g_savedDefenseR4));
        g_status.defenseRank4Patched = false;
    }
    if (g_status.shieldUsePatched) {
        const BYTE b4F = 0x4F;
        const BYTE b83 = 0x83;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SHIELD_R2_SIG + 1), &b4F, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SHIELD_R2_SIG + 30), &b83, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_SHIELD_R3_SIG + 1), &b4F, 1);
        g_status.shieldUsePatched = false;
    }
    if (g_status.enemyEstimationPatched) {
        const BYTE b0C = 0x0C;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_ESTIM_R3_SIG + 11), &b0C, 1);
        g_status.enemyEstimationPatched = false;
    }
    if (g_status.holyAuraPatched) {
        const BYTE bJl = 0x8C;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_HOLYAURA_ZERO_SIG + 13), &bJl, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_HOLYAURA_MATH_SIG), kSigHolyAuraMath, sizeof(kSigHolyAuraMath));
        g_status.holyAuraPatched = false;
    }
    if (g_status.flagellantismRank4Patched) {
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_FLAGELLANT_R4_SIG),
                   g_savedFlagellantR4, sizeof(g_savedFlagellantR4));
        g_status.flagellantismRank4Patched = false;
    }
    if (g_status.wisdomRank3Patched) {
        const BYTE b0F = 0x0F;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_WISDOM_R3_SIG + 11), &b0F, 1);
        g_status.wisdomRank3Patched = false;
    }
    if (g_status.ambushRank3Patched) {
        const BYTE b58 = 0x58;
        const BYTE bB4 = 0xB4;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_AMBUSH_R3_SIG + 5), &b58, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_AMBUSH_R3_SIG + 8), &bB4, 1);
        g_status.ambushRank3Patched = false;
    }
    if (g_status.stealthPatched) {
        const BYTE bJge = 0x7D;
        const BYTE bJg  = 0x7F;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STEALTH_R4_SIG + 9), &bJge, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STEALTH_R2_SIG + 14), &bJg, 1);
        g_status.stealthPatched = false;
    }
    if (g_status.stealingRank3Patched) {
        const BYTE bSetle = 0x9E;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_STEALING_R3_SIG + 12), &bSetle, 1);
        g_status.stealingRank3Patched = false;
    }
    if (g_status.thievingRank2Patched) {
        const BYTE b0A = 0x0A;
        const BYTE b06 = 0x06;
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_THIEVING_LOCK_SIG + 7), &b0A, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_THIEVING_LOCK_SIG + 57), &b06, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_THIEVING_TRAP_SIG + 7), &b0A, 1);
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_THIEVING_TRAP_SIG + 57), &b06, 1);
        g_status.thievingRank2Patched = false;
    }
    if (g_status.inquisitorialAlignPatched) {
        const BYTE orig2[2] = { 0x48, 0x75 };
        PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_INQ_MAGIC_ALIGN_SIG + 24), orig2, 2);
        g_status.inquisitorialAlignPatched = false;
    }
}

SkillFixStatus SkillFixesGetStatus() {
    return g_status;
}
