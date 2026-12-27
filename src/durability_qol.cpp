#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "durability_qol.h"
#include "config.h"
#include "logger.h"
#include <cmath>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR):
//
// 1. Pre-hit Armor/Shield/Helm/Boots/Gloves durability wear in FUN_0043d680:
//    - 0x0043DB1D..0x0043DCA6 runs BEFORE the hit/miss roll (0x0043E0DC) and Swiftness dodge (0x0043DD85),
//      degrading equipped armor/shield on EVERY incoming attack attempt even when the enemy misses!
//    - Fix: patch 0x0043DB1D to JMP 0x0043DCA7 and move the exact cascading wear check to 0x0043E153
//      (the entry point of the confirmed-HIT branch).
//
// 2. Duplicate Melee Weapon Wear on Miss in FUN_0043d680:
//    - FUN_0043cbe0 @ 0x0043CC43 already calls FUN_00441220(..., 12) on every melee swing.
//    - FUN_0043d680 @ 0x0043E0FD..0x0043E14B calls FUN_00441220(..., 12) a SECOND time whenever a
//      melee attack misses (~20.8% wear chance on miss vs 11% on hit!).
//    - Fix: patch 0x0043E0FD to JMP 0x0043E14C (skip duplicate miss wear, return miss cleanly).
//
// 3. Durability Wear Rate & Difficulty Compensation (FUN_00476810 DamageItemDurability):
//    - Prologue: 55 8B EC 81 EC 10 08 00 00 (9 bytes, RET 0x0C).
//    - On Hard/Inquisitor difficulty (*(*(uint8_t**)0x006FFA50 + 0x38) == 2), enemies have 2x HP
//      (4x vs Easy), causing 2x-4x more swings and incoming attacks per dungeon.
//    - Detour scales durability loss by DurabilityWearScale and optionally compensates 2x enemy HP on Hard.
//
// 4. Shop Repair Price Bug & Rebalance (FUN_0047dd60 CalculateRepairPrice):
//    - Prologue: 55 8B EC 83 EC 0C 89 4D F4 (9 bytes, RET 0x0C).
//    - Vanilla passes isSell=1 to FUN_0047d6f0 -> FUN_0047de00 computes (100 + disp + Trading*5)/300,
//      which INCREASES repair cost as Trading skill and merchant disposition increase!
//    - Detour queries clean base value (shopMod = 0x7FFFFFFF), applies Trading/disposition as a proper
//      DISCOUNT (up to 50% off), dampens extreme magic-mod inflation above 2,500g, and applies RepairCostScale.

static constexpr uintptr_t EXPECTED_EXE_BASE         = 0x00400000u;
static constexpr uintptr_t ADDR_GLOBAL_GAME_PTR      = 0x006FFA50u;
static constexpr size_t    WORLD_OFF_GAME_DIFFICULTY = 0x0038u; // 0=Easy, 1=Normal, 2=Hard

static constexpr uintptr_t ADDR_PREHIT_ARMOR_WEAR    = 0x0043DB1Du;
static constexpr uintptr_t ADDR_PREHIT_ARMOR_SKIP_TO = 0x0043DCA7u;
static constexpr uintptr_t ADDR_HIT_BRANCH_ENTRY     = 0x0043E153u;
static constexpr uintptr_t ADDR_HIT_BRANCH_RESUME    = 0x0043E15Cu;
static constexpr uintptr_t ADDR_MISS_WEAPON_WEAR     = 0x0043E0FDu;
static constexpr uintptr_t ADDR_MISS_WEAPON_SKIP_TO  = 0x0043E14Cu;

static constexpr uintptr_t ADDR_DAMAGE_ITEM_DUR      = 0x00476810u;
static constexpr uintptr_t ADDR_CALC_REPAIR_PRICE    = 0x0047DD60u;
static constexpr uintptr_t ADDR_CALC_ITEM_PRICE      = 0x0047D6F0u;
static constexpr uintptr_t ADDR_GET_PLAYER_CHAR      = 0x0044BC30u;
static constexpr uintptr_t ADDR_GET_SKILL_RANK       = 0x00485FD0u;
static constexpr uintptr_t ADDR_GET_CHAR_STAT        = 0x004853A0u;
static constexpr uintptr_t ADDR_GET_DURABILITY_TYPE  = 0x0052F870u;
static constexpr uintptr_t ADDR_GET_MAX_DURABILITY   = 0x0052C9B0u;

static constexpr uint32_t  SKILL_TRADING             = 0x5Fu;

using PFN_DamageItemDurability = void     (__fastcall*)(void* self, void* edx, void* pChar, void* pItem, uint32_t amount);
using PFN_CalculateRepairPrice = uint32_t (__fastcall*)(void* self, void* edx, int shopOwnerIdx, void* pItem, int shopModArg);
using PFN_CalculateItemPrice   = uint32_t (__fastcall*)(void* self, void* edx, int shopOwnerIdx, void* pItem, int shopMod, uint8_t isSell, uint8_t ignoreDur);
using PFN_GetPlayerChar        = void*    (__fastcall*)(void* pWorld, void* edx, int shopOwnerIdx);
using PFN_GetSkillRank         = uint8_t  (__fastcall*)(void* pChar, void* edx, uint32_t skillId);
using PFN_GetCharStat          = int32_t  (__fastcall*)(void* pChar, void* edx, uint32_t statId, int a2, int a3);
using PFN_GetDurabilityType    = uint8_t  (__fastcall*)(void* pItemMgr, void* edx, void* pItem, int typeId, uint32_t* outMax);
using PFN_GetMaxDurability     = uint32_t (__fastcall*)(void* pItemMgr, void* edx, void* pItem);

static DurabilityQoLStatus      g_status             = {};
static uint8_t*                 g_trampPage          = nullptr;
static PFN_DamageItemDurability g_origDamageItemDur  = nullptr;
static PFN_CalculateRepairPrice g_origCalcRepair     = nullptr;
static uintptr_t                g_hitBranchResumeVA  = ADDR_HIT_BRANCH_RESUME;
static uint32_t                 g_rngState           = 0x9E3779B9u;

// ============================================================================
// Pure-logic helpers (unit-tested directly)
// ============================================================================

double DurabilityComputeEffectiveWearScale(float baseWearScale,
                                           bool compensateDifficulty,
                                           uint8_t difficulty) {
    double scale = static_cast<double>(baseWearScale);
    if (scale < 0.0) scale = 0.0;
    if (scale > 2.0) scale = 2.0;

    if (compensateDifficulty && difficulty >= 2) {
        // Hard / Inquisitor doubles enemy HP (2.0x), doubling hits exchanged per fight.
        scale *= 0.5;
    }
    return scale;
}

uint32_t DurabilityRollScaledAmount(uint32_t rawAmount,
                                    double effScale,
                                    double rngUnit) {
    if (rawAmount == 0 || effScale <= 0.0) {
        return 0;
    }
    // Preserve intentional instant-shatter modifiers (1,000,000) unless indestructible (effScale == 0).
    if (rawAmount >= 10000u) {
        return rawAmount;
    }
    if (effScale >= 0.999999 && effScale <= 1.000001) {
        return rawAmount;
    }

    double expected = static_cast<double>(rawAmount) * effScale;
    uint32_t whole = static_cast<uint32_t>(std::floor(expected));
    double frac = expected - static_cast<double>(whole);

    double u = rngUnit;
    if (u < 0.0) u = 0.0;
    if (u >= 1.0) u = 0.9999999;

    if (u < frac) {
        return whole + 1u;
    }
    return whole;
}

uint32_t DurabilityComputeRepairPrice(uint32_t baseItemValue,
                                      uint32_t curDurability,
                                      uint32_t maxDurability,
                                      int32_t shopDisposition,
                                      int32_t tradingLevel,
                                      bool fixTradingDiscountBug,
                                      float repairCostScale) {
    if (maxDurability == 0 || curDurability >= maxDurability) {
        return 1u;
    }
    if (repairCostScale <= 0.0f) {
        return 1u;
    }

    const uint32_t missingDur = maxDurability - curDurability;
    const double missingRatio = static_cast<double>(missingDur) / static_cast<double>(maxDurability);

    // Dampen extreme magic-enchantment value inflation above 2,500 gold so mid/late-game
    // unique & enchanted gear stays affordable while preserving clear tier progression.
    double effValue = static_cast<double>(baseItemValue);
    static constexpr double kSoftCap = 2500.0;
    if (effValue > kSoftCap) {
        effValue = kSoftCap + (effValue - kSoftCap) * 0.35;
    }

    // Vanilla baseline at neutral disposition & 0 Trading is (baseItemValue * 100 / 300) / 2 = baseItemValue / 6.
    double baseFullRepair = effValue / 6.0;

    // Trading & merchant friendliness modifier:
    //   Vanilla bug: (100 + disp + trading * 5) / 100 -> INCREASED cost as Trading went up!
    //   Fixed:       1.0 - clamp(disp + trading * 5, 0, 200) / 400.0 -> up to 50% DISCOUNT!
    double tradingFactor = 1.0;
    const double rawBonus = static_cast<double>(shopDisposition) + static_cast<double>(tradingLevel) * 5.0;
    if (fixTradingDiscountBug) {
        double clamped = rawBonus;
        if (clamped < 0.0) clamped = 0.0;
        if (clamped > 200.0) clamped = 200.0;
        tradingFactor = 1.0 - (clamped / 400.0); // 1.00 .. 0.50
    } else {
        double clamped = rawBonus;
        if (clamped < -50.0) clamped = -50.0;
        tradingFactor = (100.0 + clamped) / 100.0;
    }

    double scale = static_cast<double>(repairCostScale);
    if (scale > 5.0) scale = 5.0;

    double finalCost = baseFullRepair * missingRatio * tradingFactor * scale;
    uint32_t rounded = static_cast<uint32_t>(std::floor(finalCost + 0.5));
    return (rounded < 1u) ? 1u : rounded;
}

// ============================================================================
// Live x86 Hooks & Detours
// ============================================================================

static uint32_t NextRng32() {
    uint32_t x = g_rngState;
    if (x == 0) x = GetTickCount() ^ 0xA5A55A5Au;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rngState = x;
    return x;
}

static double NextRngUnit() {
    return static_cast<double>(NextRng32() & 0x00FFFFFFu) / 16777216.0;
}

static int32_t NextRoll1To100() {
    return static_cast<int32_t>(NextRng32() % 100u) + 1;
}

static uint8_t ReadGameDifficultySafe() {
    auto** ppGame = reinterpret_cast<uint8_t***>(ADDR_GLOBAL_GAME_PTR);
    if (!ppGame || !*ppGame) return 1;
    uint8_t* pWorld = **ppGame;
    if (!pWorld) return 1;
    return *(pWorld + WORLD_OFF_GAME_DIFFICULTY);
}

static bool IsTargetInquisitorExe() {
    HMODULE hMain = GetModuleHandleW(nullptr);
    if (reinterpret_cast<uintptr_t>(hMain) != EXPECTED_EXE_BASE) {
        return false;
    }
    return true;
}

static bool PatchBytesVerified(uintptr_t va, const uint8_t* expected, size_t expectedLen,
                               const uint8_t* replacement, size_t replaceLen) {
    if (memcmp(reinterpret_cast<const void*>(va), expected, expectedLen) != 0) {
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(va), replaceLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    memcpy(reinterpret_cast<void*>(va), replacement, replaceLen);
    VirtualProtect(reinterpret_cast<void*>(va), replaceLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(va), replaceLen);
    return true;
}

static bool InstallDetourWithTrampoline(uintptr_t targetVA,
                                        const uint8_t* expectedPrologue,
                                        size_t prologueLen,
                                        void* detourFn,
                                        uint8_t* trampSlot,
                                        void** outOrigTrampoline) {
    if (prologueLen < 5 || !trampSlot || !detourFn) return false;
    if (memcmp(reinterpret_cast<const void*>(targetVA), expectedPrologue, prologueLen) != 0) {
        return false;
    }

    // Build trampoline: [original prologue bytes] + JMP (targetVA + prologueLen)
    memcpy(trampSlot, expectedPrologue, prologueLen);
    trampSlot[prologueLen] = 0xE9;
    int32_t jmpBackRel = static_cast<int32_t>((targetVA + prologueLen) -
                                              (reinterpret_cast<uintptr_t>(trampSlot) + prologueLen + 5));
    memcpy(trampSlot + prologueLen + 1, &jmpBackRel, 4);
    FlushInstructionCache(GetCurrentProcess(), trampSlot, prologueLen + 5);

    if (outOrigTrampoline) {
        *outOrigTrampoline = trampSlot;
    }

    // Patch target entry: JMP detourFn + NOPs
    uint8_t patch[16] = {};
    patch[0] = 0xE9;
    int32_t jmpToRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(detourFn) - (targetVA + 5));
    memcpy(patch + 1, &jmpToRel, 4);
    for (size_t i = 5; i < prologueLen; ++i) {
        patch[i] = 0x90;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(targetVA), prologueLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    memcpy(reinterpret_cast<void*>(targetVA), patch, prologueLen);
    VirtualProtect(reinterpret_cast<void*>(targetVA), prologueLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(targetVA), prologueLen);
    return true;
}

// Executed ONLY when an incoming attack actually HITS (replaces pre-hit armor/shield wear)
static void __stdcall OnHitArmorDurabilityWear(uintptr_t ebp) {
    void*    pSelf          = *reinterpret_cast<void**>(ebp - 0x23C);
    void*    pDefender      = *reinterpret_cast<void**>(ebp - 0x04C);
    int32_t  totalDef       = *reinterpret_cast<int32_t*>(ebp - 0x038);
    void*    pShield        = *reinterpret_cast<void**>(ebp - 0x00C);
    uint32_t shieldAC       = *reinterpret_cast<uint32_t*>(ebp - 0x05C);
    void*    pArmor         = *reinterpret_cast<void**>(ebp - 0x050);
    uint8_t  armorIsDefault = *reinterpret_cast<uint8_t*>(ebp - 0x002);
    uint32_t armorAC        = *reinterpret_cast<uint32_t*>(ebp - 0x040);
    void*    pHelm          = *reinterpret_cast<void**>(ebp - 0x044);
    void*    pBoots         = *reinterpret_cast<void**>(ebp - 0x048);
    void*    pGloves        = *reinterpret_cast<void**>(ebp - 0x010);

    if (!pSelf || !pDefender || totalDef <= 0) return;

    auto fnDamageDur = reinterpret_cast<PFN_DamageItemDurability>(ADDR_DAMAGE_ITEM_DUR);

    // Exact cascading priority from FUN_0043d680 (at most 1 piece degrades per hit):
    if (pShield) {
        int32_t chance = static_cast<int32_t>(shieldAC * 25u) / totalDef;
        if (NextRoll1To100() < chance) {
            fnDamageDur(pSelf, nullptr, pDefender, pShield, 1u);
            return;
        }
    }
    if (pArmor && armorIsDefault == 0) {
        int32_t chance = static_cast<int32_t>(armorAC * 25u) / totalDef;
        if (NextRoll1To100() < chance) {
            fnDamageDur(pSelf, nullptr, pDefender, pArmor, 1u);
            return;
        }
    }
    if (pHelm && NextRoll1To100() <= 10) {
        fnDamageDur(pSelf, nullptr, pDefender, pHelm, 1u);
        return;
    }
    if (pBoots && NextRoll1To100() <= 10) {
        fnDamageDur(pSelf, nullptr, pDefender, pBoots, 1u);
        return;
    }
    if (pGloves && NextRoll1To100() <= 10) {
        fnDamageDur(pSelf, nullptr, pDefender, pGloves, 1u);
        return;
    }
}

static __declspec(naked) void HookHitBranchArmorWearTrampoline() {
    __asm {
        pushad
        pushfd
        push ebp
        call OnHitArmorDurabilityWear
        popfd
        popad
        mov byte ptr [ebp - 0x31], 0
        push 3
        mov ecx, dword ptr [ebp - 0x4C]
        jmp dword ptr [g_hitBranchResumeVA]
    }
}

static void __fastcall HookedDamageItemDurability(void* self, void* /*unusedEdx*/,
                                                  void* pChar, void* pItem, uint32_t amount) {
    if (!g_origDamageItemDur) return;

    uint8_t diff = ReadGameDifficultySafe();
    double effScale = DurabilityComputeEffectiveWearScale(
        g_config.durabilityWearScale,
        g_config.compensateDifficultyWear,
        diff);

    uint32_t scaled = DurabilityRollScaledAmount(amount, effScale, NextRngUnit());
    if (scaled == 0) {
        return;
    }
    g_origDamageItemDur(self, nullptr, pChar, pItem, scaled);
}

static uint32_t __fastcall HookedCalculateRepairPrice(void* self, void* /*unusedEdx*/,
                                                      int shopOwnerIdx, void* pItem, int shopModArg) {
    if (!pItem) {
        return g_origCalcRepair ? g_origCalcRepair(self, nullptr, shopOwnerIdx, pItem, shopModArg) : 1u;
    }

    auto** ppGame = reinterpret_cast<uintptr_t**>(ADDR_GLOBAL_GAME_PTR);
    if (!ppGame || !*ppGame) {
        return g_origCalcRepair ? g_origCalcRepair(self, nullptr, shopOwnerIdx, pItem, shopModArg) : 1u;
    }
    uintptr_t* gameObj  = *ppGame;
    void*      pWorld   = reinterpret_cast<void*>(gameObj[0]);
    void*      pItemMgr = reinterpret_cast<void*>(gameObj[4]);
    if (!pWorld || !pItemMgr) {
        return g_origCalcRepair ? g_origCalcRepair(self, nullptr, shopOwnerIdx, pItem, shopModArg) : 1u;
    }

    // 1. Query clean un-warped BaseItemValue via FUN_0047d6f0(..., shopMod=0x7FFFFFFF, isSell=0, ignoreDur=1)
    auto fnCalcPrice = reinterpret_cast<PFN_CalculateItemPrice>(ADDR_CALC_ITEM_PRICE);
    uint32_t baseValue = fnCalcPrice(self, nullptr, shopOwnerIdx, pItem, 0x7FFFFFFF, 0, 1);

    // 2. Query item durability state
    auto fnDurType = reinterpret_cast<PFN_GetDurabilityType>(ADDR_GET_DURABILITY_TYPE);
    uint8_t durKind = fnDurType(pItemMgr, nullptr, pItem, -1, nullptr);
    uint32_t curDur = 0;
    uint32_t maxDur = 1;
    if (durKind == 1) {
        auto fnMaxDur = reinterpret_cast<PFN_GetMaxDurability>(ADDR_GET_MAX_DURABILITY);
        maxDur = fnMaxDur(pItemMgr, nullptr, pItem);
        curDur = *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(pItem) + 4);
    }

    // 3. Query merchant disposition and player Trading skill (0x5f)
    int32_t shopDisp = *reinterpret_cast<const int32_t*>(
        reinterpret_cast<const uint8_t*>(pWorld) + 0xE4 + shopOwnerIdx * 0x1230);

    int32_t tradingLvl = 0;
    auto fnGetPlayer = reinterpret_cast<PFN_GetPlayerChar>(ADDR_GET_PLAYER_CHAR);
    void* pPlayer = fnGetPlayer(pWorld, nullptr, shopOwnerIdx);
    if (pPlayer) {
        auto fnGetRank = reinterpret_cast<PFN_GetSkillRank>(ADDR_GET_SKILL_RANK);
        uint8_t rank = fnGetRank(pPlayer, nullptr, SKILL_TRADING);
        if (rank >= 2) {
            auto fnGetStat = reinterpret_cast<PFN_GetCharStat>(ADDR_GET_CHAR_STAT);
            tradingLvl = fnGetStat(pPlayer, nullptr, SKILL_TRADING, 0, 0);
        }
    }

    return DurabilityComputeRepairPrice(
        baseValue,
        curDur,
        maxDur,
        shopDisp,
        tradingLvl,
        g_config.fixRepairTradingBug,
        g_config.repairCostScale);
}

void DurabilityQoLInit() {
    memset(&g_status, 0, sizeof(g_status));
    if (!g_config.enableDurabilityRebalance) return;
    if (!IsTargetInquisitorExe()) {
        LogInfo("[Durability] Target executable does not match Inquisitor.exe base (skipping patches).");
        return;
    }

    g_rngState = GetTickCount() ^ 0x51F15E5u;

    g_trampPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_trampPage) {
        LogError("[Durability] Failed to allocate trampoline page.");
        return;
    }

    // 1. Fix Bug #1: Armor/Shield wear ONLY on hit (skip pre-hit block, hook hit entry)
    if (g_config.fixArmorWearOnMiss) {
        static const uint8_t kPreHitSig[10] = {
            0xC6, 0x45, 0xEF, 0x00,       // MOV byte ptr [EBP-0x11], 0
            0x83, 0x7D, 0xF4, 0x00,       // CMP dword ptr [EBP-0x0C], 0
            0x74, 0x4D                    // JZ 0x0043DB74
        };
        static const uint8_t kHitEntrySig[9] = {
            0xC6, 0x45, 0xCF, 0x00,       // MOV byte ptr [EBP-0x31], 0
            0x6A, 0x03,                   // PUSH 3
            0x8B, 0x4D, 0xB4              // MOV ECX, [EBP-0x4C]
        };

        if (memcmp(reinterpret_cast<const void*>(ADDR_PREHIT_ARMOR_WEAR), kPreHitSig, sizeof(kPreHitSig)) == 0 &&
            memcmp(reinterpret_cast<const void*>(ADDR_HIT_BRANCH_ENTRY), kHitEntrySig, sizeof(kHitEntrySig)) == 0) {
            uint8_t skipPatch[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
            int32_t skipRel = static_cast<int32_t>(ADDR_PREHIT_ARMOR_SKIP_TO - (ADDR_PREHIT_ARMOR_WEAR + 5));
            memcpy(skipPatch + 1, &skipRel, 4);

            uint8_t hitPatch[9] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90};
            int32_t hitRel = static_cast<int32_t>(
                reinterpret_cast<uintptr_t>(&HookHitBranchArmorWearTrampoline) - (ADDR_HIT_BRANCH_ENTRY + 5));
            memcpy(hitPatch + 1, &hitRel, 4);

            bool ok1 = PatchBytesVerified(ADDR_PREHIT_ARMOR_WEAR, kPreHitSig, sizeof(kPreHitSig), skipPatch, sizeof(skipPatch));
            bool ok2 = PatchBytesVerified(ADDR_HIT_BRANCH_ENTRY, kHitEntrySig, sizeof(kHitEntrySig), hitPatch, sizeof(hitPatch));
            g_status.armorWearOnHitOnlyApplied = (ok1 && ok2);
            LogInfo("[Durability] Fix #1 (Armor/Shield wear on HIT only, no dodge/miss wear): %s",
                    g_status.armorWearOnHitOnlyApplied ? "APPLIED" : "FAILED");
        } else {
            LogWarn("[Durability] Fix #1 signature mismatch in FUN_0043d680; skipped.");
        }
    }

    // 2. Fix Bug #2: Remove duplicate melee weapon wear roll on missed attacks
    if (g_config.fixDoubleWeaponWearOnMiss) {
        static const uint8_t kMissWeaponSig[8] = {
            0x8B, 0x55, 0x28,             // MOV EDX, [EBP+0x28]
            0x83, 0xE2, 0x01,             // AND EDX, 1
            0x75, 0x47                    // JNZ 0x0043E14C
        };
        const int8_t rel8 = static_cast<int8_t>(ADDR_MISS_WEAPON_SKIP_TO - (ADDR_MISS_WEAPON_WEAR + 2));
        const uint8_t skipMissPatch[2] = {0xEB, static_cast<uint8_t>(rel8)};
        g_status.noDoubleWeaponWearOnMissApplied = PatchBytesVerified(
            ADDR_MISS_WEAPON_WEAR, kMissWeaponSig, sizeof(kMissWeaponSig), skipMissPatch, sizeof(skipMissPatch));
        LogInfo("[Durability] Fix #2 (Remove duplicate melee weapon wear on miss): %s",
                g_status.noDoubleWeaponWearOnMissApplied ? "APPLIED" : "FAILED/MISMATCH");
    }

    // 3. Hook FUN_00476810 (DamageItemDurability) for wear scaling + Hard difficulty HP compensation
    {
        static const uint8_t kDamageDurPrologue[9] = {
            0x55,                         // PUSH EBP
            0x8B, 0xEC,                   // MOV EBP, ESP
            0x81, 0xEC, 0x10, 0x08, 0x00, 0x00 // SUB ESP, 0x810
        };
        g_status.wearRateHookApplied = InstallDetourWithTrampoline(
            ADDR_DAMAGE_ITEM_DUR,
            kDamageDurPrologue,
            sizeof(kDamageDurPrologue),
            reinterpret_cast<void*>(&HookedDamageItemDurability),
            g_trampPage + 0,
            reinterpret_cast<void**>(&g_origDamageItemDur));
        LogInfo("[Durability] Wear rate hook (WearScale=%.2f, CompensateHardDiff=%d): %s",
                g_config.durabilityWearScale,
                g_config.compensateDifficultyWear ? 1 : 0,
                g_status.wearRateHookApplied ? "APPLIED" : "FAILED/MISMATCH");
    }

    // 4. Fix Bug #3 + Rebalance Repair Price (Hook FUN_0047dd60 CalculateRepairPrice)
    {
        static const uint8_t kCalcRepairPrologue[9] = {
            0x55,                         // PUSH EBP
            0x8B, 0xEC,                   // MOV EBP, ESP
            0x83, 0xEC, 0x0C,             // SUB ESP, 0x0C
            0x89, 0x4D, 0xF4              // MOV [EBP-0x0C], ECX
        };
        g_status.repairPriceHookApplied = InstallDetourWithTrampoline(
            ADDR_CALC_REPAIR_PRICE,
            kCalcRepairPrologue,
            sizeof(kCalcRepairPrologue),
            reinterpret_cast<void*>(&HookedCalculateRepairPrice),
            g_trampPage + 64,
            reinterpret_cast<void**>(&g_origCalcRepair));
        LogInfo("[Durability] Repair cost hook (FixTradingBug=%d, RepairCostScale=%.2f): %s",
                g_config.fixRepairTradingBug ? 1 : 0,
                g_config.repairCostScale,
                g_status.repairPriceHookApplied ? "APPLIED" : "FAILED/MISMATCH");
    }
}

void DurabilityQoLShutdown() {
    // Trampoline memory kept until process exit so in-flight calls never fault
}

DurabilityQoLStatus DurabilityQoLGetStatus() {
    return g_status;
}
