#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Phase 8: High-Visibility Floating Combat Text & Critical Hit Differentiation
// (Verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Problems in vanilla Inquisitor:
//   - Floating damage uses tiny 1.0x NosferatuS font with no outline/shadow, making it hard to read.
//   - Normal hits and Critical Hits look 100% identical (same tiny red "-23", same 1.5s duration).
//   - Rapid hits within 750ms merge together, swallowing Critical Hits into normal damage numbers.
//
// Improvements:
//   - Crisp black outline + drop-shadow rendered natively around floating combat numbers only
//     (zero impact on menus, dialogs, or tooltips).
//   - Larger, configurable scale for Normal hits (default 1.25x) and Critical Hits (default 1.45x).
//   - Clear Critical Hit differentiation: "CRIT! -68" in vibrant Gold (on enemies) or bright
//     Crimson-Magenta (on hero/party), never merged into normal damage numbers, with longer duration.
//   - Vibrant high-contrast colors for Physical damage, Healing (+HP), and optional Elemental
//     damage colors (Fire orange, Frost cyan, Lightning blue-white, Poison toxic lime).

void FloatingDamageInit();
void FloatingDamageShutdown();
bool FloatingDamageIsActive();
