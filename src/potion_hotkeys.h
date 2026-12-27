#pragma once
#include <cstdint>

enum class PotionHotkeyKind : uint8_t {
    Health  = 0, // Effect code 0xF5 (-11), current stat 5, max stat 14 (0x0E)
    Stamina = 1, // Effect code 0xF7 (-9),  current stat 6, max stat 15 (0x0F)
    Mana    = 2  // Effect code 0xF6 (-10), current stat 7, max stat 16 (0x10)
};

struct PotionCandidate {
    int32_t  slotX = -1;        // -3 = quickbar, >= 0 = inventory X
    uint32_t slotY = 0;         // 0..9 = quickbar index, or inventory Y
    bool     inQuickbar = false;
    bool     isPure = false;    // Single-effect potion (only the requested effect)
    uint32_t quality = 0;       // Potion quality tier (1..5)
};

// Pure, unit-testable helpers
int8_t PotionHotkeysEffectCode(PotionHotkeyKind kind);
uint32_t PotionHotkeysCurrentStatId(PotionHotkeyKind kind);
uint32_t PotionHotkeysMaxStatId(PotionHotkeyKind kind);
bool PotionHotkeysIsResourceFull(int32_t currentVal, int32_t maxVal);
bool PotionHotkeysIsBlockedNumpadDik(uint8_t dikCode);

// Returns true iff itemBytes is a PURE single-effect Health, Stamina, or Mana potion
// and outputs its kind. Hybrid or buff/resistance/purify potions return false.
bool PotionHotkeysDetectPureResource(
    const uint8_t itemBytes[0x26],
    PotionHotkeyKind* outKind);

// Inspects a raw 38-byte (0x26) Inquisitor ItemInstance (already confirmed itemType == 3).
// Returns true if the potion grants the requested effect; sets outIsPure and outQuality.
bool PotionHotkeysAnalyzeInstance(
    const uint8_t itemBytes[0x26],
    PotionHotkeyKind kind,
    bool* outIsPure,
    uint32_t* outQuality);

// Selects the best candidate index from `candidates[0..count-1]`, or -1 if none.
// Priority: Pure Quickbar > Pure Inventory > Hybrid Quickbar > Hybrid Inventory.
// Within Quickbar: leftmost slot wins. Within Inventory: highest (or lowest) quality wins.
int PotionHotkeysSelectBest(
    const PotionCandidate* candidates,
    uint32_t count,
    bool preferStrongest);

#ifndef POTION_HOTKEYS_UNIT_TEST
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void PotionHotkeysInit();
void PotionHotkeysShutdown();
void PotionHotkeysOnPresent(HWND gameHwnd);
#endif
