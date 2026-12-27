#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Phase 6B: Out-of-Combat Fast Stamina Regeneration (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// In vanilla Inquisitor (FUN_00486810 @ 0x00486F9B..0x004871B3):
//   - Natural stamina regeneration uses stat 0x13 (base 100%) and formula:
//       msPerPoint = 10,000,000 / (MaxStamina * regenRate)
//     which takes 100 full seconds (1% MaxStamina/sec) to recover from 0% to 100%.
//   - Walking or running constantly pushes Character+0xCD8 forward (FUN_00430960 @ 0x004322A7),
//     completely pausing natural stamina regeneration while moving and for 500ms after stopping.
//
// This module hooks the single CALL 0x004853a0(stat=0x13) at 0x00486FA4 inside FUN_00486810:
//   - Only affects Player Party members (owner/faction byte Character+0xD1E < 0x10).
//   - Only activates when OUT OF COMBAT (no living hostile enemies visible on screen,
//     aggroed on any party member, or in close proximity).
//   - Multiplies stamina regeneration rate by OutOfCombatStaminaRegenMultiplier,
//     prevents the vanilla ticks>=2 timer-overshoot stall, and optionally allows
//     stamina to regenerate while walking/running out of combat (never during Stealth or attacks).
void StaminaQoLInit();
void StaminaQoLShutdown();
bool StaminaQoLIsActive();
bool StaminaQoLIsOutOfCombat();
