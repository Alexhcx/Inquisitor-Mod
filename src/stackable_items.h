#pragma once
#include <cstdint>

struct StackableItemsPolicy {
    bool     enabled = true;
    uint32_t maxStack = 99u;          // Valid range: 1..255 (FUN_0052fb70 uses uint8_t transfer count)
    bool     stackPotions = true;     // Type 3: All potions (Health, Mana, Stamina, Buff, Resist, Purify, etc.)
    bool     stackScrolls = true;     // Type 16: Identical Spell Scrolls (same spell ID & ident state)
    bool     stackMagicBooks = true;  // Type 15: Identical Magic Books (same school)
    bool     stackGems = true;        // Type 14 (flags & 6 == 0): The 10 non-quest sellable Gems
    bool     stackAmmoToMax = true;   // Type 5 Arrows & Type 2 (0x1F/0x20) Throwing Weapons up to maxStack
    bool     autoStackOnPickup = true;// Merge into existing Quickbar/Quiver/Inventory stacks before using empty slots
};

struct StackableItemsStatus {
    bool initialized = false;
    bool quantityModeHookActive = false;
    bool createItemHookActive = false;
    bool deserializeHookActive = false;
    bool mergeStacksHookActive = false;
    bool autoStackHookActive = false;
    bool charTypeFinalizeHookActive = false;
    bool shopPlayerPickupHookActive = false;
};

// Pure, unit-testable classification & balance helpers
uint32_t StackableItemsClampCap(uint32_t rawCap);

bool StackableItemsClassify(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    const StackableItemsPolicy& policy,
    uint32_t* outMaxStack);

uint32_t StackableItemsAdjustCreatedCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t currentCount,
    uint32_t maxCap,
    const StackableItemsPolicy& policy);

uint32_t StackableItemsAdjustShopSpawnCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t origCount,
    const StackableItemsPolicy& policy);

uint32_t StackableItemsAdjustCharTypeSpawnCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t origCount,
    const StackableItemsPolicy& policy);

bool StackableItemsNormalizeDeserialized(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t* pCount,
    uint32_t* pMax,
    const StackableItemsPolicy& policy);

// Returns true only when clicking a player potion stack with shop open should
// split off 1 potion (Shift held) instead of picking up the whole stack.
bool StackableItemsShouldSplitOnShopPlayerPickup(
    const StackableItemsPolicy& policy,
    bool shiftHeld);

#ifndef STACKABLE_ITEMS_UNIT_TEST
// Runtime engine integration (Inquisitor.exe v1.10.18)
void StackableItemsInit();
void StackableItemsShutdown();
StackableItemsStatus StackableItemsGetStatus();

// Called from shop_overhaul.cpp Hook #4 (0x0046A3A6) to keep shop Scrolls/Books/Gems at 1
// and shop Arrow/Throwing Weapon bundles at vanilla 50/30 counts.
uint32_t StackableItemsAdjustShopFinalizeSEH(void* pItemMgr, void* pItemVoid, uint32_t origReturn);
#endif
