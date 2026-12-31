#ifndef STACKABLE_ITEMS_UNIT_TEST
#define STACKABLE_ITEMS_UNIT_TEST
#endif
#include "../src/stackable_items.h"
#include <cstdio>

static int g_pass = 0;
static int g_fail = 0;

static void Expect(bool cond, const char* msg) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        printf("  [FAIL] %s\n", msg);
    }
}

int main() {
    printf("=== Stackable Consumables, Ammo & Gems Unit Tests ===\n");

    // 1. Cap clamping (uint8_t transfer limit in FUN_0052fb70)
    Expect(StackableItemsClampCap(0u) == 1u, "Clamp cap 0 -> 1");
    Expect(StackableItemsClampCap(99u) == 99u, "Clamp cap 99 -> 99");
    Expect(StackableItemsClampCap(255u) == 255u, "Clamp cap 255 -> 255");
    Expect(StackableItemsClampCap(999u) == 255u, "Clamp cap 999 -> 255");

    StackableItemsPolicy pol; // default: enabled=true, maxStack=99, all true
    uint32_t cap = 0;

    // 2. Classification of all item types
    Expect(StackableItemsClassify(3u, 0u, 1u, pol, &cap) && cap == 99u, "Type 3 Potion is stackable to 99");
    Expect(StackableItemsClassify(16u, 0u, 0u, pol, &cap) && cap == 99u, "Type 16 Spell Scroll is stackable to 99");
    Expect(StackableItemsClassify(15u, 0u, 0u, pol, &cap) && cap == 99u, "Type 15 Magic Book is stackable to 99");
    Expect(StackableItemsClassify(14u, 0u, 0u, pol, &cap) && cap == 99u, "Type 14 Gem (flags=0) is stackable to 99");
    Expect(StackableItemsClassify(5u, 0u, 0u, pol, &cap) && cap == 99u, "Type 5 Arrows are stackable to 99");
    Expect(StackableItemsClassify(2u, 0x1Fu, 0u, pol, &cap) && cap == 99u, "Type 2 Throwing Weapon (0x1F) stackable to 99");
    Expect(StackableItemsClassify(2u, 0x20u, 0u, pol, &cap) && cap == 99u, "Type 2 Throwing Weapon (0x20) stackable to 99");

    // 3. Non-stackable items MUST NEVER be classified as stackable
    Expect(!StackableItemsClassify(14u, 0u, 2u, pol, &cap), "Type 14 Unique Misc (flags=2) NOT stackable");
    Expect(!StackableItemsClassify(14u, 0u, 4u, pol, &cap), "Type 14 Quest Misc (flags=4) NOT stackable");
    Expect(!StackableItemsClassify(14u, 0u, 6u, pol, &cap), "Type 14 Quest+Unique Misc (flags=6) NOT stackable");
    Expect(!StackableItemsClassify(4u, 0u, 0u, pol, &cap), "Type 4 Seal (charges) NOT stackable");
    Expect(!StackableItemsClassify(6u, 0u, 0u, pol, &cap), "Type 6 Key NOT stackable");
    Expect(!StackableItemsClassify(13u, 0u, 0u, pol, &cap), "Type 13 Gold (mode 3) NOT overridden");
    Expect(!StackableItemsClassify(0u, 0u, 0u, pol, &cap), "Type 0 Armor NOT stackable");
    Expect(!StackableItemsClassify(1u, 0u, 0u, pol, &cap), "Type 1 Shield NOT stackable");
    Expect(!StackableItemsClassify(2u, 0x05u, 0u, pol, &cap), "Type 2 Melee Sword NOT stackable");
    Expect(!StackableItemsClassify(10u, 0u, 0u, pol, &cap), "Type 10 Amulet NOT stackable");
    Expect(!StackableItemsClassify(11u, 0u, 0u, pol, &cap), "Type 11 Ring NOT stackable");

    // 4. Individual toggle checks
    StackableItemsPolicy noGems = pol;
    noGems.stackGems = false;
    Expect(!StackableItemsClassify(14u, 0u, 0u, noGems, &cap), "Gem disabled when stackGems=false");
    Expect(StackableItemsClassify(3u, 0u, 1u, noGems, &cap), "Potion still enabled when stackGems=false");

    StackableItemsPolicy disabled = pol;
    disabled.enabled = false;
    Expect(!StackableItemsClassify(3u, 0u, 1u, disabled, &cap), "Master switch off disables all");

    // 5. Created item count adjustment (prevent 99-stack spawns for Scrolls/Books/Gems, keep arrow/throw drop balance)
    Expect(StackableItemsAdjustCreatedCount(3u, 0u, 1u, 99u, 99u, pol) == 1u, "Created Potion spawns with 1");
    Expect(StackableItemsAdjustCreatedCount(16u, 0u, 0u, 99u, 99u, pol) == 1u, "Created Scroll spawns with 1 (not 99)");
    Expect(StackableItemsAdjustCreatedCount(15u, 0u, 0u, 99u, 99u, pol) == 1u, "Created Magic Book spawns with 1 (not 99)");
    Expect(StackableItemsAdjustCreatedCount(14u, 0u, 0u, 99u, 99u, pol) == 1u, "Created Gem spawns with 1 (not 99)");
    Expect(StackableItemsAdjustCreatedCount(5u, 0u, 0u, 99u, 99u, pol) == 50u, "Created Arrows max roll 99 -> vanilla 50");
    Expect(StackableItemsAdjustCreatedCount(5u, 0u, 0u, 60u, 99u, pol) == 30u, "Created Arrows mid roll 60 -> 30");
    Expect(StackableItemsAdjustCreatedCount(5u, 0u, 0u, 25u, 99u, pol) == 25u, "Created Arrows <=50 preserved");
    Expect(StackableItemsAdjustCreatedCount(2u, 0x1Fu, 0u, 99u, 99u, pol) == 30u, "Created Throwing Weapon 99 -> vanilla 30");

    // 6. Shop finalize count adjustment (FUN_00469e40 @ 0x0046A3A6)
    Expect(StackableItemsAdjustShopSpawnCount(16u, 0u, 0u, 99u, pol) == 1u, "Shop Scroll spawns with 1");
    Expect(StackableItemsAdjustShopSpawnCount(15u, 0u, 0u, 99u, pol) == 1u, "Shop Magic Book spawns with 1");
    Expect(StackableItemsAdjustShopSpawnCount(14u, 0u, 0u, 99u, pol) == 1u, "Shop Gem spawns with 1");
    Expect(StackableItemsAdjustShopSpawnCount(5u, 0u, 0u, 99u, pol) == 50u, "Shop Arrow bundle stays 50");
    Expect(StackableItemsAdjustShopSpawnCount(2u, 0x20u, 0u, 99u, pol) == 30u, "Shop Throwing Weapon bundle stays 30");
    Expect(StackableItemsAdjustShopSpawnCount(3u, 0u, 1u, 99u, pol) == 99u, "Shop Potion keeps native FUN_00469e40 handling");

    // 6b. CharType starting item finalize adjustment (FUN_004a7c20 @ 0x004A7E3C - New Game starting potions!)
    Expect(StackableItemsAdjustCharTypeSpawnCount(3u, 0u, 1u, 99u, pol) == 1u, "CharType starting Potion spawns with 1 (not 99!)");
    Expect(StackableItemsAdjustCharTypeSpawnCount(16u, 0u, 0u, 99u, pol) == 1u, "CharType starting Scroll spawns with 1");
    Expect(StackableItemsAdjustCharTypeSpawnCount(15u, 0u, 0u, 99u, pol) == 1u, "CharType starting Magic Book spawns with 1");
    Expect(StackableItemsAdjustCharTypeSpawnCount(14u, 0u, 0u, 99u, pol) == 1u, "CharType starting Gem spawns with 1");
    Expect(StackableItemsAdjustCharTypeSpawnCount(5u, 0u, 0u, 99u, pol) == 50u, "CharType starting Arrows stay vanilla 50");
    Expect(StackableItemsAdjustCharTypeSpawnCount(2u, 0x1Fu, 0u, 99u, pol) == 30u, "CharType starting Throwing Weapon stays vanilla 30");
    Expect(StackableItemsAdjustCharTypeSpawnCount(0u, 0u, 0u, 70u, pol) == 70u, "CharType starting Armor durability untouched");

    // 7. Legacy save deserialization normalization (count 0 -> 1, existing count preserved)
    uint32_t cnt = 0u, mx = 0u;
    Expect(StackableItemsNormalizeDeserialized(3u, 0u, 1u, &cnt, &mx, pol) && cnt == 1u && mx == 99u,
           "Legacy save Potion (0/0) normalized to (1/99)");
    cnt = 0u; mx = 0u;
    Expect(StackableItemsNormalizeDeserialized(16u, 0u, 0u, &cnt, &mx, pol) && cnt == 1u && mx == 99u,
           "Legacy save Scroll (0/0) normalized to (1/99)");
    cnt = 42u; mx = 50u;
    Expect(StackableItemsNormalizeDeserialized(5u, 0u, 0u, &cnt, &mx, pol) && cnt == 42u && mx == 99u,
           "Existing Arrow stack (42/50) preserves 42 and upgrades max to 99");
    cnt = 0u; mx = 0u;
    Expect(!StackableItemsNormalizeDeserialized(14u, 0u, 6u, &cnt, &mx, pol) && cnt == 0u && mx == 0u,
           "Quest Misc item untouched during deserialization");

    // 8. Shop-open player potion pickup policy (FUN_00449050 @ 0x0044B917)
    Expect(!StackableItemsShouldSplitOnShopPlayerPickup(pol, false),
           "Normal click on player potion stack with shop open picks up whole stack");
    Expect(StackableItemsShouldSplitOnShopPlayerPickup(pol, true),
           "Shift+click on player potion stack with shop open splits 1 potion");
    StackableItemsPolicy noPotions = pol;
    noPotions.stackPotions = false;
    Expect(StackableItemsShouldSplitOnShopPlayerPickup(noPotions, false),
           "Preserves vanilla behavior when stackPotions=false");
    Expect(StackableItemsShouldSplitOnShopPlayerPickup(disabled, false),
           "Preserves vanilla behavior when master switch disabled");

    printf("Result: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
