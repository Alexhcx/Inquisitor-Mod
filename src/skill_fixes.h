#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Phase 7: Comprehensive Hero Skill & Magic Bugfixes (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Fixes implemented:
//   Paladin:
//     - Defense (0x5D) Rank 4: Fixes guaranteed infinite loop freeze, missing lethal-hit survival
//       (damage = HP - 1), inverted overkill sign ((HP-1)-dmg -> dmg-(HP-1)), and divide-by-zero crash.
//     - Shield Use (0x58) Ranks 2 & 3: Fixes wrong skill ID checked (0x4F Armor Use -> 0x58 Shield Use)
//       and allows Rank 3 flat shield defense bonus to apply against melee attacks too.
//     - Enemy Estimation (0x5B) Rank 3: Fixes dead Defense bonus (compared estimated target against
//       defenderIdx/self instead of attackerIdx).
//   Priest:
//     - Holy Aura (0x51) Ranks 1 & 2: Fixes unused reduction variable + inverted Attack formula
//       (atk * level / 100 -> atk * (100 - reduction) / 100) and prevents skillLevel==0 trigger.
//     - Flagellantism (0x52) Rank 4: Fixes dead crit-interrupt resistance (checked attacker instead
//       of defender AND called GetSkillRank instead of GetSkillLevel).
//     - Wisdom (0x54) Rank 3: Fixes off-by-five threshold (level - 15 -> level - 10) for cast chance.
//   Thief:
//     - Ambush (0x61) Rank 3: Fixes dead crit-chance bonus (read defender's 0x58 Shield Use instead
//       of attacker's 0x61 Ambush!).
//     - Stealth (0x62) Rank 2 & Rank 4: Fixes Rank 2 stamina discount turning off at Rank 3/4
//       (rank < 3 -> rank >= 2) and inverted Rank 4 stay-hidden roll (JGE -> JLE).
//     - Stealing (0x63) Rank 3: Fixes inverted undetected-on-failure check (SETLE -> SETG).
//     - Thieving (0x64) Rank 2: Fixes dead Rank 2 stamina discount on locks & traps (-10/*6 -> -5/*4,
//       preserving the exact 80% Rank 4 cap at level 20).
//   Magic Lore:
//     - Inquisitorial Magic (0x49): Aligns Church-sanctioned Inquisitorial Magic with Good alignment
//       (100 + alignment) alongside Divine, True Faith, and Miracles, leaving Heretical/Pagan/Infernal
//       as the 3 Evil-aligned forbidden schools (100 - alignment).

void SkillFixesInit();
void SkillFixesShutdown();

struct SkillFixStatus {
    bool defenseRank4Patched = false;
    bool shieldUsePatched = false;
    bool enemyEstimationPatched = false;
    bool holyAuraPatched = false;
    bool flagellantismRank4Patched = false;
    bool wisdomRank3Patched = false;
    bool ambushRank3Patched = false;
    bool stealthPatched = false;
    bool stealingRank3Patched = false;
    bool thievingRank2Patched = false;
    bool inquisitorialAlignPatched = false;
};

SkillFixStatus SkillFixesGetStatus();

// Pure-logic helpers exposed for unit testing:
int  SkillFixesComputeDefenseRank4Penalty(int hp, int damage, int skillLevel);
int  SkillFixesComputeHolyAuraReducedAttack(int baseAttack, int skillLevel, int skillRank);
int  SkillFixesComputeFlagellantismR4ResistChance(int skillLevel, int skillRank);
int  SkillFixesComputeThievingStaminaDiscountPct(int skillLevel, int skillRank);
bool SkillFixesComputeStealthR4StayHidden(int roll1To100, int skillLevel, int skillRank);
bool SkillFixesComputeStealingR3Discovered(int roll1To100, int skillLevel, int skillRank);
