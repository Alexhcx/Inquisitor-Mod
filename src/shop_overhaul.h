#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

// Phase 6F: Persistent, Scaled & Organized Merchant Shops (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Fixes three vanilla merchant issues:
//   1. Infinite shop wipe/re-roll on every conversation (FUN_0045b130 @ 0x0045B250):
//      Vanilla wiped every vendor's entire inventory and rolled 50 new items every time the player
//      clicked Trade, destroying sold items and enabling infinite shop re-rolling.
//      Now vendor stock persists across conversations and ONLY restocks when:
//        - The vendor's stock is empty, OR
//        - The hero has leveled up since the vendor's last restock (ShopRestockOnLevelUp=1), OR
//        - At least ShopRestockMinutes real minutes have elapsed (default 30 min).
//   2. Poor item scaling across cities/acts & hero levels (FUN_00469e40):
//      Vanilla picked base weapons/armors/shields uniformly regardless of hero level or city,
//      and always used flat 50% plain / 37.5% weak-magic / 12.5% rare odds even in Act 3.
//      Now base item tiers and enchantment quality scale smoothly with Hero Level + Vendor Level.
//   3. Disorganized shop grids:
//      Freshly restocked shop inventories are sorted cleanly by category and value (Armors, Shields,
//      Weapons, Helm/Boots/Gloves/Belts, Jewelry, Books/Scrolls, Potions/Seals/Arrows) so items are
//      neatly grouped and packed across shop tabs.
void ShopOverhaulInit();
void ShopOverhaulShutdown();
bool ShopOverhaulIsActive();

// Called by magic_lore.cpp's shared hook at 0x0046A270 (FUN_00469e40 -> FUN_0052fe00)
// to perform level/city-scaled base item selection for Weapons, Armors, and Shields.
// Returns 0xFFFFFFFF if scaling is not applicable (caller falls back to vanilla pick).
uint32_t ShopOverhaulTryPickScaledBaseItem(void* pItemMgr, int itemType);
