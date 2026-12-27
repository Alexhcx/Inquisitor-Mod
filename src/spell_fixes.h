#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Phase 9: Complete 70-Spell Bugfix & Description-Alignment Suite
// (All 30 byte signatures verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Critical & Broken-Spell Fixes:
//   - Crucifixion (0x19): Fixed missing NEG causing the spell to HEAL enemies instead of
//     dealing damage, and fixed Rank 4 duration (X+1dX -> X+2dX, matching Blinding).
//   - Plague (0x07): Fixed __alldiv((stat-1)*1000, interval) -> __allmul(stat-1, interval)
//     in FUN_0048b2b0 case 0 (vanilla expired in ~5ms before the first tick ever fired!).
//   - Divine Wrath (0x45): Fixed object-destruction bug overwriting objX with bool 1 from
//     FUN_0053e080 (doors/barrels never broke except X<500), and aligned damage 1*Xd10 -> 3*Xd10.
//   - Purge (0x20): Preserves positive spell buffs instead of dispelling everything, removes
//     negative DoTs/stat-debuffs/statuses, and fixes all 4 unreachable dead-code debuff types
//     (0x0C Attack debuff, 0x0F, 0x10 Slow, 0x23).
//   - Protection (0x21) & Levitation (0x40): Fixed 0x0FFFFFFF -> 0xFFFFFFFF (-1) OOB write check.
//
// Scaling, Rank & Stack Fixes:
//   - Infernal Hounds (0x11): Swapped inverted Rank 3/4 durations (R3 2dX+30s, R4 3dX+60s).
//   - Regeneration (0x39): Swapped inverted Rank 3/4 durations (R3 1.0*Xs, R4 1.5*Xs) and
//     clamped tick interval >= 25ms (prevents 0/underflow breaking healing at skill >= 30).
//   - Storm (0x38): Fixed all 3 bugs: impossible rank<=4 duration check, level<4 -> rank<4 on
//     stat 0x3A, and impossible/inverted rank>4 ranged-attack debuff (-2X R2/3, -3X R4).
//   - Stone Skin (0x35): Fixed level>=4 -> rank>=4 check for doubled Magister duration.
//   - Levitation (0x40): Fixed (level*3)/3 -> (level*3)/2 Rank 3 mana cost typo.
//   - Shatter (0x37): Fixed level -> rank checks in mana cost calculation.
//   - Insight (0x3C): Added missing Mana Regeneration bonus (+0.5..+2.0 Mana/s via stat 0x14)
//     and prevented infinite buff stacking on recast.
//   - Halo (0x43): Fixed wrong spellId tag (0x1D Turn to Ashes -> 0x43) and prevented stacking.
//   - Light (0x17) & Endurance (0x29): Prevented infinite Perception / Stamina-tick stacking.
//   - Mana Cost Underflow Guard (FUN_004655d0): Clamps uint8 underflow (0 or >=180) to 1 mana.
//
// Description-Alignment & Polish Fixes:
//   - Turn to Ashes (0x1D): Aligned Fire damage 2*Xd10 -> 5*Xd10 per SpellDesc_29.
//   - Vampirism (0x05): Aligned damage X+rand(3..18) -> 2*X + (rank-1)d6 per SpellDesc_5.
//   - Breath of Death (0x02): Restored Rank 1 stamina drain (rank*X instead of (rank-1)*X).
//   - Sacrifice (0x42): Avoids draining 1 stamina for 0 healing when already at full HP.
//   - Reflect Wounds (0x2D): Changed reflected damage type Lightning(3) -> Physical(0) and
//     added a recursion guard against Reflect-vs-Reflect ping-pong.
//   - Holy Ground (0x2F): Upgraded surviving undead/demon DoT from -1 HP/500ms to -X HP/s
//     (Rank 3) / -2X HP/s (Rank 4), tagged with spellId 0x2F and non-stacking.
//   - Ball of Lightning (0x3A): Fixed x2-x2 (=0) -> x2-x1 spawn-radius typo in FUN_004dcb30.

void SpellFixesInit();
void SpellFixesShutdown();

struct SpellFixStatus {
    bool crucifixionPatched = false;
    bool plaguePatched = false;
    bool divineWrathPatched = false;
    bool purgePatched = false;
    bool oobChecksPatched = false;
    bool infernalHoundsPatched = false;
    bool regenerationPatched = false;
    bool stormPatched = false;
    bool stoneSkinPatched = false;
    bool levitationManaPatched = false;
    bool shatterManaPatched = false;
    bool insightPatched = false;
    bool haloPatched = false;
    bool lightEnduranceNoStackPatched = false;
    bool manaUnderflowGuardPatched = false;
    bool turnToAshesPatched = false;
    bool vampirismPatched = false;
    bool breathOfDeathPatched = false;
    bool sacrificePatched = false;
    bool reflectWoundsPatched = false;
    bool holyGroundPatched = false;
    bool ballOfLightningPatched = false;
};

SpellFixStatus SpellFixesGetStatus();

// Pure-logic helpers exposed for unit testing:
bool     SpellFixesShouldPurgeRemoveBuff(const uint8_t* buff58Bytes, int32_t power);
void     SpellFixesComputeRegeneration(int32_t skillLevel, int32_t skillRank, int32_t* outTickMs, int32_t* outDurationMs);
float    SpellFixesComputeInsightManaRegen(int32_t skillRank);
uint8_t  SpellFixesClampManaCost(uint8_t rawByte);
int32_t  SpellFixesComputeHolyGroundTickDamage(int32_t skillLevel);
int32_t  SpellFixesComputeHolyGroundTickIntervalMs(int32_t skillRank);
