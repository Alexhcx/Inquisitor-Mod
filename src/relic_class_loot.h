#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Phase 6E: Class-Tailored Deterministic Unique/Relic Attributes (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// In vanilla Inquisitor, all 74 named unique/relic items (NumRelictAttribs > 0) roll completely
// random attributes from 0xA0..0xD1 inside FUN_0052d6e0 every time an item is spawned (including
// when initiating the reward dialogue), producing dead off-class stats (+Mana on Paladin, +STR on
// Priest, off-class skills on RAbilOne) and encouraging save-scumming.
//
// This module hooks FUN_0052d6e0 (0x0052D6E0):
//   - Detects the active player's class (Paladin/Knight, Priest, or Thief).
//   - Uses a deterministic hash seeded by (itemId, heroClass, slotIdx) so the same unique item
//     always generates the exact same strong, class-appropriate bonuses (eliminating save-scum reloads).
//   - Excludes off-class/dead attributes and restricts RAbilOne (0xCE) to the hero's actual class skills
//     and RAbilMagicOne (0xD0) to learned/allowed magic schools.
//   - Preserves Cinemax's signature bonus on relikvie_Inkvizitor (slot 0 -> RDamageDaemon 0xBC).
void RelicClassLootInit();
void RelicClassLootShutdown();
bool RelicClassLootIsActive();
