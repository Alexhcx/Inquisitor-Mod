#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Phase 6D: Quest Item Softlock Protection (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// In vanilla Inquisitor, FUN_0047e210 allows manually destroying ANY item in the inventory,
// open container, or on the ground — including critical quest items and keys — permanently
// softlocking the campaign.
//
// This module hooks FUN_0047e210 (used BOTH by the item infobox UI to show/hide itemdestroy_btr
// via dryRun=1, AND by the destroy button click via dryRun=0):
//   - Protects all 112 non-ScriptDestroy Quest Items (flags & 4), all 58 Keys (itemType == 6),
//     and the 3 unique non-ScriptDestroy quest misc items (itemType == 14 && (flags & 2)).
//   - Automatically ALLOWS destroying any item that defines <ScriptDestroy> (ItemDef+0xA0 != NULL),
//     preserving all 5 destroy-script items so quests requiring destruction NEVER softlock:
//       * SrdceHerbertius  (Cursed Heart -> makes vampire Herbertius mortal)
//       * SoskaRaubsticht  (Wax figurine of Raubsticht -> quest destruction)
//       * NahrdelnikSmrti  (Necklace of Death -> quest destruction)
//       * CertuvKoren      (Devil's Root -> heal 1000)
//       * KamenMudrcu      (Magical Box -> summons Genie)
//   - Quest/dialogue scripts (destroyplayeritem in FUN_00556000) bypass FUN_0047e210 and continue
//     removing turned-in quest items normally.
void QuestItemGuardInit();
void QuestItemGuardShutdown();
bool QuestItemGuardIsActive();
