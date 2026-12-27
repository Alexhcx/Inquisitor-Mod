#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Phase 10: Complete Enemy AI, Engine & CharType Data Bugfix Suite
// (All 10 byte signatures and struct offsets verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Engine & AI Fixes:
//   1. Patrol Waypoint Distance (FUN_005632d0 @ 0x0056347F):
//      Computed wp.x^2 + wp.y^2 (distance from map origin 0,0) instead of
//      (wp.x - enemy.x)^2 + (wp.y - enemy.y)^2. Fixed using 64-bit Euclidean distance.
//   2. Enemy Infinite Ground-Potion Pickup Loop (FUN_00562160 @ 0x005623EF):
//      Idle enemies spotted ground Health Potions (FUN_00455080) and walked to them,
//      but FUN_00560790 refused pickup for charId >= 16, trapping enemies forever.
//   3. StrategyTrap2 Ambush Trigger (FUN_00562c50 @ 0x00562C74):
//      Checked numPoints < 2 (copied from StrategyTrap1) instead of < 1 despite only
//      using points[0], preventing 1-point ambush enemies from ever triggering.
//   4. Enemy Vision Cone Bounding-Box Y Bug (FUN_00450690 @ 0x00450C25):
//      Always read points[0].y instead of points[i].y inside the 5-point vision loop.
//   5. Follower/Companion AI Disengage Bug (FUN_00563a10 @ 0x00563B3D):
//      Read distance matrix using unguarded nearestEnemy (OOB when -1) and wrote
//      targetCharIdx = 0 (Player slot 0!) instead of -1 (0xFFFFFFFF).
//   6. Monster On-Hit Stamina Drain Bug (FUN_0043d680 @ 0x0043EF5E):
//      Passed hardcoded 0xF0000001 (-268M stamina wipe) instead of -power.
//   7. Party XP Multiplier Compounding (FUN_00441830 @ 0x004418E3 & 0x004419AE):
//      Overwrote base XP inside the party member loop, compounding XP modifiers.
//   8. Flee Direction Stack Overread (FUN_0042dfd0 @ 0x0042E23C):
//      Loop iterated 0..7 over a 7-element direction array (fixed to < 7).
//
// CharType Data & chtdesc.txt Display Name Fixes (patched in memory right after load):
//   9.  2H Weapon + Shield Auto-Equip Conflict (all 8 Cursed Knights / Paladins /
//       Cursed Knights of Chaos L40-50) + Schultz's unequipped Broadsword:
//       Shields equipped before 2H axes blocked the axes so elites fought with NoWeapon (1-2 dmg).
//   10. Frost Bat (bat04) copy-pasted Fire Bat resistances (90% Fire / 0% Frost -> 0% Fire / 90% Frost).
//   11. Uncastable Spells (Harph & YulliettinoDite02 had 0 magic skill for their assigned spells).
//   12. Swapped/Zero Combat Skills (Hulph Mel=0/Rng=50 with Saber; 4 archer soldiers Mel=15/Rng=0
//       with Shortbow+Arrows; Downay & Gerbert 0 Melee skill).
//   13. Broken Zero-Power/Zero-Duration On-Hit Effects (spider01 Poison pwr 0->25,
//       Vallarian/Vallarian2 Confusion pwr 0->30, 13 Inquisitors + Montreaux + HerbertiuvPoskok03
//       bogus 0-power/0-duration debuff spam cleared).
//   14. Missing Undead/Demon Flags & Broken Resistances (trpajzlik_king_se_sekerou +Undead,
//       Blutenreich Demon->Undead, bat02_super +Demon, Mansfeld +90% Poison,
//       TrevoriuvDuch +90% Phys & +90% Poison).
//   15. Scrambled & Missing Display Names in chtdesc.txt (all 12 zena_* Act 3 brides unscrambled,
//       plus missing names restored for vlkodlak02_wiz and Hill_duch01..03).

void EnemyFixesInit();
void EnemyFixesShutdown();

struct EnemyFixStatus {
    bool patrolDistancePatched      = false;
    bool potionLoopPatched          = false;
    bool strategyTrap2Patched       = false;
    bool visionConeYPatched         = false;
    bool followerDisengagePatched   = false;
    bool staminaDrainOnHitPatched   = false;
    bool xpLoopCompoundingPatched   = false;
    bool fleeLoopBoundsPatched      = false;
    bool charTypePostLoadHooked     = false;
    uint32_t charTypesPatchedCount  = 0;
    uint32_t visNamesPatchedCount   = 0;
    uint32_t twoHandShieldSwaps     = 0;
};

EnemyFixStatus EnemyFixesGetStatus();

// Pure-logic helpers exposed for unit testing:
struct EnemyWaypoint {
    int32_t x;
    int32_t y;
};

int32_t EnemyFixesFindClosestWaypoint(const EnemyWaypoint* waypoints, uint32_t count,
                                      int32_t enemyX, int32_t enemyY);

// Callback type for querying item (itemType, twoHanded) by itemTypeId during CharType patching
using PFN_QueryItemInfo = bool (*)(int32_t itemTypeId, uint32_t* outType, uint8_t* outTwoHanded);

struct CharTypePatchSummary {
    uint32_t entriesModified     = 0;
    uint32_t visNamesFixed       = 0;
    uint32_t twoHandShieldSwaps  = 0;
    uint32_t schultzFixed        = 0;
    uint32_t resistFixed         = 0;
    uint32_t flagsFixed          = 0;
    uint32_t skillsFixed         = 0;
    uint32_t onHitFixed          = 0;
};

// Applies all data & visname fixes to an array of CharType records (stride 0x1040 bytes).
// Works identically against live game memory and synthetic unit-test buffers.
CharTypePatchSummary EnemyFixesPatchCharTypeArray(uint8_t* charTypesBase, uint32_t charTypeCount,
                                                  PFN_QueryItemInfo queryItemInfo);
