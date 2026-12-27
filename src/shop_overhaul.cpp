#include "shop_overhaul.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include "magic_lore.h"
#include "stackable_items.h"
#include <algorithm>
#include <cstdint>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR            = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_GET_ACTIVE_HERO     = 0x00444570u; // FUN_00444570 (__thiscall, 0 args)
static constexpr uintptr_t ADDR_ADD_ITEM_TO_CHAR    = 0x0045ED70u; // FUN_0045ed70 (__thiscall, 4 args)
static constexpr uintptr_t ADDR_FILL_SHOP_INV       = 0x0046A440u; // FUN_0046a440 (__thiscall, 2 args)
static constexpr uintptr_t ADDR_VEC_REMOVE_AT       = 0x0047F240u; // FUN_0047f240 (__thiscall, 2 args)
static constexpr uintptr_t ADDR_CALC_ITEM_PRICE     = 0x0052C9B0u; // FUN_0052c9b0 (__thiscall, 1 arg)
static constexpr uintptr_t ADDR_ENCHANT_ITEM        = 0x0052D350u; // FUN_0052d350 (__thiscall, 4 args)

// Hook #1 inside FUN_0045b130: gate the shop wipe loop at 0x0045B250 -> skip to 0x0045B3A5 if no restock needed
static constexpr uintptr_t ADDR_WIPE_SIG            = 0x0045B237u;
static constexpr uintptr_t ADDR_WIPE_ENTRY          = 0x0045B250u; // 8 bytes: 8B 45 10 25 FF FF FF 0F
static constexpr uintptr_t ADDR_WIPE_SKIP_TARGET    = 0x0045B3A5u; // PUSH 0; ... CALL FUN_004e5c60

// Hook #2 inside FUN_0045b130: CALL 0x0046a440 at 0x0045B3A0 (explicit restock fill + sort)
static constexpr uintptr_t ADDR_RESTOCK_CALL_SIG    = 0x0045B38Au;
static constexpr uintptr_t ADDR_RESTOCK_CALL        = 0x0045B3A0u;

// Hook #3 inside FUN_004e5c60: CALL 0x0046a440 at 0x004E5DA7 (prevent top-up on shop open when persistent)
static constexpr uintptr_t ADDR_OPENSHOP_SIG        = 0x004E5D95u;
static constexpr uintptr_t ADDR_OPENSHOP_CALL       = 0x004E5DA7u;

// Hook #4 inside FUN_00469e40: CALL 0x0052c9b0 at 0x0046A3A6 (scale enchantment quality by hero + vendor level)
static constexpr uintptr_t ADDR_FINALIZE_ITEM_SIG   = 0x0046A399u;
static constexpr uintptr_t ADDR_FINALIZE_ITEM_CALL  = 0x0046A3A6u;

static const uint8_t kSigWipeGate[36] = {
    0x8B, 0x4D, 0x0C,
    0x69, 0xC9, 0x30, 0x12, 0x00, 0x00,
    0x0F, 0xB6, 0x94, 0x08, 0xED, 0x00, 0x00, 0x00,
    0x85, 0xD2,
    0x0F, 0x84, 0x70, 0x01, 0x00, 0x00,
    0x8B, 0x45, 0x10,
    0x25, 0xFF, 0xFF, 0xFF, 0x0F,
    0x8B, 0x4D, 0xFC
};

static const uint8_t kSigRestockCall[27] = {
    0x8B, 0x45, 0x10,
    0x25, 0xFF, 0xFF, 0xFF, 0x0F,
    0x50,
    0x8B, 0x4D, 0x08,
    0x51,
    0x8B, 0x15, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x4A, 0x0C,
    0xE8, 0x9B, 0xF0, 0x00, 0x00
};

static const uint8_t kSigOpenShopCall[28] = {
    0x0F, 0x52,
    0x8B, 0x45, 0xF4,
    0x8B, 0x48, 0x08,
    0x51,
    0x8B, 0x15, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x4A, 0x0C,
    0xE8, 0x94, 0x46, 0xF8, 0xFF,
    0x8B, 0x45, 0x08,
    0x69, 0xC0
};

static const uint8_t kSigFinalizeItem[24] = {
    0x8D, 0x45, 0xD0,
    0x50,
    0x8B, 0x0D, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x49, 0x10,
    0xE8, 0x05, 0x26, 0x0C, 0x00,
    0x89, 0x45, 0xD4,
    0x8B, 0x15, 0x50
};

struct VendorRestockRecord {
    int   mapIdx = -1;
    int   charIdx = -1;
    int   lastRestockHeroLevel = -1;
    DWORD lastRestockTickMs = 0;
    bool  valid = false;
};

struct SortableShopItem {
    uint8_t  raw[0x26];
    uint32_t categoryRank;
    uint32_t itemType;
    uint32_t sortPrice;
    int32_t  itemId;
};

static constexpr size_t MAX_TRACKED_VENDORS = 64;

using PFN_GetActiveHero   = BYTE*    (__fastcall*)(void* pGame, void* unusedEdx);
using PFN_AddItemToChar   = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int mapIdx, int charIdx, const void* pItem, uint32_t flags);
using PFN_FillShopInv     = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int mapIdx, int charIdx);
using PFN_VecRemoveAt     = uint32_t (__fastcall*)(void* pVec, void* unusedEdx, uint32_t index, int count);
using PFN_CalcItemPrice   = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, void* pItem);
using PFN_EnchantItem     = void     (__fastcall*)(void* pItemMgr, void* unusedEdx, void* pItem, int tier, uint32_t allowCurse, uint32_t updateDur);

static bool                g_shopInit = false;
static bool                g_persistHooksActive = false;
static bool                g_scalingHookActive = false;
static uint8_t*            g_execPage = nullptr;

static uint8_t             g_savedWipeEntry[8] = {0};
static uint8_t             g_savedRestockDisp[4] = {0};
static uint8_t             g_savedOpenShopDisp[4] = {0};
static uint8_t             g_savedFinalizeDisp[4] = {0};

static VendorRestockRecord g_vendorRecords[MAX_TRACKED_VENDORS];
static int                 g_activeShopMapIdx = -1;
static int                 g_activeShopCharIdx = -1;
static bool                g_inExplicitRestock = false;
static uint32_t            g_shopRngState = 0x2468ACE1u;

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool PatchRel32Call(uintptr_t callAddr, uintptr_t targetAddr, uint8_t savedDisp[4]) {
    uint8_t* pDisp = reinterpret_cast<uint8_t*>(callAddr + 1);
    memcpy(savedDisp, pDisp, 4);
    DWORD oldProt = 0;
    if (!VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    const int32_t newDisp = static_cast<int32_t>(targetAddr - (callAddr + 5));
    memcpy(pDisp, &newDisp, 4);
    VirtualProtect(pDisp, 4, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(callAddr), 5);
    return true;
}

static void RestoreRel32Call(uintptr_t callAddr, const uint8_t savedDisp[4]) {
    uint8_t* pDisp = reinterpret_cast<uint8_t*>(callAddr + 1);
    DWORD oldProt = 0;
    if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(pDisp, savedDisp, 4);
        VirtualProtect(pDisp, 4, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(callAddr), 5);
    }
}

static uint32_t NextShopRand() {
    g_shopRngState = g_shopRngState * 1664525u + 1013904223u + GetTickCount();
    return (g_shopRngState >> 16) & 0x7FFFu;
}

static int GetHeroLevelSEH() {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return 1;
        void* pGame = *reinterpret_cast<void* const*>(pRoot);
        auto fnGetHero = reinterpret_cast<PFN_GetActiveHero>(ADDR_GET_ACTIVE_HERO);
        BYTE* pHero = fnGetHero(pGame, nullptr);
        if (!pHero) return 1;
        int lvl = *reinterpret_cast<const int32_t*>(pHero + 0xB4);
        if (lvl < 1) lvl = 1;
        if (lvl > 100) lvl = 100;
        return lvl;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1;
    }
}

static int GetVendorLevelSEH(int mapIdx, int charIdx) {
    __try {
        if (mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0x10 || charIdx >= 0xD8) return 1;
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return 1;
        const BYTE* pGame = *reinterpret_cast<const BYTE* const*>(pRoot);
        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return 1;
        const BYTE* pChar = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return 1;
        int lvl = *reinterpret_cast<const int32_t*>(pChar + 0xB4);
        if (lvl < 1) lvl = 1;
        if (lvl > 100) lvl = 100;
        return lvl;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1;
    }
}

static uint32_t GetVendorItemCountSEH(int mapIdx, int charIdx) {
    __try {
        if (mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0x10 || charIdx >= 0xD8) return 0;
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return 0;
        const BYTE* pGame = *reinterpret_cast<const BYTE* const*>(pRoot);
        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return 0;
        const BYTE* pChar = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return 0;
        return *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Computes shop progression tier in [0..100] from Hero Level + Vendor Level (city/act progression)
static int ComputeCurrentShopTier() {
    const int heroLvl = GetHeroLevelSEH();
    int vendorLvl = heroLvl;
    if (g_activeShopMapIdx >= 0 && g_activeShopCharIdx >= 0x10) {
        vendorLvl = GetVendorLevelSEH(g_activeShopMapIdx, g_activeShopCharIdx);
    }
    // Blend Hero Level (65%) + Vendor/City Level (35%), with floor at Hero Level
    int effLvl = (heroLvl * 65 + vendorLvl * 35) / 100;
    if (effLvl < heroLvl) effLvl = heroLvl;

    // Map effLvl 1..30 -> tier 0..100
    int tier = ((effLvl - 1) * 100) / 29;
    if (tier < 0) tier = 0;
    if (tier > 100) tier = 100;
    return tier;
}

static VendorRestockRecord* FindOrAllocVendorRecord(int mapIdx, int charIdx) {
    for (size_t i = 0; i < MAX_TRACKED_VENDORS; ++i) {
        if (g_vendorRecords[i].valid &&
            g_vendorRecords[i].mapIdx == mapIdx &&
            g_vendorRecords[i].charIdx == charIdx) {
            return &g_vendorRecords[i];
        }
    }
    for (size_t i = 0; i < MAX_TRACKED_VENDORS; ++i) {
        if (!g_vendorRecords[i].valid) {
            g_vendorRecords[i].valid = true;
            g_vendorRecords[i].mapIdx = mapIdx;
            g_vendorRecords[i].charIdx = charIdx;
            return &g_vendorRecords[i];
        }
    }
    // Evict oldest slot if >64 vendors ever visited in one session
    size_t oldest = 0;
    DWORD now = GetTickCount();
    DWORD maxAge = 0;
    for (size_t i = 0; i < MAX_TRACKED_VENDORS; ++i) {
        DWORD age = now - g_vendorRecords[i].lastRestockTickMs;
        if (age >= maxAge) {
            maxAge = age;
            oldest = i;
        }
    }
    g_vendorRecords[oldest].valid = true;
    g_vendorRecords[oldest].mapIdx = mapIdx;
    g_vendorRecords[oldest].charIdx = charIdx;
    return &g_vendorRecords[oldest];
}

// Category ordering for clean, organized shop tabs (large equipment first for optimal grid packing!)
static uint32_t GetShopCategoryRank(uint32_t itemType) {
    switch (itemType) {
        case 0u:  return 1u;  // Body Armor
        case 1u:  return 2u;  // Shields
        case 2u:  return 3u;  // Weapons
        case 7u:  return 4u;  // Helmets
        case 8u:  return 5u;  // Boots
        case 9u:  return 6u;  // Gloves
        case 12u: return 7u;  // Belts
        case 10u: return 8u;  // Amulets
        case 11u: return 9u;  // Rings
        case 15u: return 10u; // Magic Books
        case 16u: return 11u; // Spell Scrolls
        case 4u:  return 12u; // Seals
        case 3u:  return 13u; // Potions
        case 5u:  return 14u; // Arrows
        case 14u: return 15u; // Gems / Misc
        default:  return 16u;
    }
}

static void SortVendorInventorySEH(int mapIdx, int charIdx) {
    __try {
        if (mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0x10 || charIdx >= 0xD8) return;

        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return;
        const BYTE* pGame = *reinterpret_cast<const BYTE* const*>(pRoot);
        void* pMgr = *reinterpret_cast<void* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x0C);
        const BYTE* pItemMgr = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pMgr || !pItemMgr) return;

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return;
        BYTE* pChar = *reinterpret_cast<BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return;

        const uint32_t count = *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
        if (count < 2u || count > 128u) return;

        const BYTE* pItems = *reinterpret_cast<const BYTE* const*>(pChar + 0x9BC);
        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(pItemMgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(pItemMgr + 0xA0);
        const uint32_t itemDefCount = *reinterpret_cast<const uint32_t*>(pItemMgr + 0xA4);
        if (!pItems || !pDataBuf || !pOffsets) return;

        SortableShopItem buf[128];
        uint32_t n = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const BYTE* entry = pItems + static_cast<size_t>(i) * 0x30u;
            const int32_t id = *reinterpret_cast<const int32_t*>(entry);
            if (id < 0 || static_cast<uint32_t>(id) >= itemDefCount) continue;

            memcpy(buf[n].raw, entry, 0x26);
            const BYTE* pDef = pDataBuf + pOffsets[id];
            const uint32_t tp = *reinterpret_cast<const uint32_t*>(pDef);
            const uint32_t basePrice = *reinterpret_cast<const uint32_t*>(pDef + 0x96);
            const uint32_t hasEnchant = (entry[0x0D] != 0xFFu) ? 1u : 0u;
            buf[n].itemType = tp;
            buf[n].categoryRank = GetShopCategoryRank(tp);
            buf[n].sortPrice = basePrice * (1u + hasEnchant * 2u);
            buf[n].itemId = id;
            ++n;
        }
        if (n < 2u) return;

        std::sort(buf, buf + n, [](const SortableShopItem& a, const SortableShopItem& b) {
            if (a.categoryRank != b.categoryRank) return a.categoryRank < b.categoryRank;
            if (a.sortPrice != b.sortPrice)       return a.sortPrice > b.sortPrice;
            return a.itemId < b.itemId;
        });

        auto fnRemoveAt = reinterpret_cast<PFN_VecRemoveAt>(ADDR_VEC_REMOVE_AT);
        for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
            fnRemoveAt(pChar + 0x9B0, nullptr, static_cast<uint32_t>(i), 1);
        }

        auto fnAddItem = reinterpret_cast<PFN_AddItemToChar>(ADDR_ADD_ITEM_TO_CHAR);
        for (uint32_t i = 0; i < n; ++i) {
            fnAddItem(pMgr, nullptr, mapIdx, charIdx, buf[i].raw, 2u);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Called from Hook #1 stub at 0x0045B250 inside FUN_0045b130.
// Returns 1 to execute full shop wipe + restock, or 0 to preserve existing inventory and open shop directly.
static uint32_t __stdcall ShouldRestockVendorOnTalk(int mapIdx, uint32_t targetId) {
    const int vendorIdx = static_cast<int>(targetId & 0x0FFFFFFFu);
    g_activeShopMapIdx = mapIdx;
    g_activeShopCharIdx = vendorIdx;

    if (!g_config.noShopRefreshOnTalk) {
        return 1u;
    }

    const uint32_t curCount = GetVendorItemCountSEH(mapIdx, vendorIdx);
    const int heroLvl = GetHeroLevelSEH();
    const DWORD nowTick = GetTickCount();

    VendorRestockRecord* rec = FindOrAllocVendorRecord(mapIdx, vendorIdx);

    // Empty shop -> always restock
    if (curCount == 0u) {
        rec->lastRestockHeroLevel = heroLvl;
        rec->lastRestockTickMs = nowTick;
        LogInfo("[ShopOverhaul] Vendor (map=%d, charIdx=%d) inventory empty -> initial scaled restock (heroLvl=%d).",
                mapIdx, vendorIdx, heroLvl);
        return 1u;
    }

    // First time visiting this vendor in the current session (already has items from spawn or save):
    // Do ONE clean scaled & sorted restock if never tracked before? Wait: if they came straight from
    // spawn/save, record their baseline so reopening dialogue immediately NEVER refreshes them,
    // while still purging forbidden magic!
    if (rec->lastRestockHeroLevel < 0) {
        rec->lastRestockHeroLevel = heroLvl;
        rec->lastRestockTickMs = nowTick;
        // If vanilla spawn generated unsorted items (e.g. fresh map load), still keep them persistent on talk!
        if (g_config.sortShopInventory) {
            MagicLorePurgeVendorShop(mapIdx, vendorIdx);
            SortVendorInventorySEH(mapIdx, vendorIdx);
        }
        LogInfo("[ShopOverhaul] Registered vendor (map=%d, charIdx=%d, items=%u, heroLvl=%d) - stock locked against re-talk refresh.",
                mapIdx, vendorIdx, curCount, heroLvl);
        return 0u;
    }

    // Check Hero Level-Up trigger
    if (g_config.shopRestockOnLevelUp && heroLvl > rec->lastRestockHeroLevel) {
        LogInfo("[ShopOverhaul] Hero leveled up (%d -> %d) -> restocking vendor (map=%d, charIdx=%d).",
                rec->lastRestockHeroLevel, heroLvl, mapIdx, vendorIdx);
        rec->lastRestockHeroLevel = heroLvl;
        rec->lastRestockTickMs = nowTick;
        return 1u;
    }

    // Check real-time cooldown trigger (ShopRestockMinutes)
    if (g_config.shopRestockMinutes > 0u) {
        const DWORD cooldownMs = g_config.shopRestockMinutes * 60000u;
        if ((nowTick - rec->lastRestockTickMs) >= cooldownMs) {
            LogInfo("[ShopOverhaul] Restock timer (%u min) elapsed -> restocking vendor (map=%d, charIdx=%d, heroLvl=%d).",
                    g_config.shopRestockMinutes, mapIdx, vendorIdx, heroLvl);
            rec->lastRestockHeroLevel = heroLvl;
            rec->lastRestockTickMs = nowTick;
            return 1u;
        }
    }

    // Preserve existing stock! (No wipe, no re-roll!)
    return 0u;
}

// Hook #2: Replaces CALL 0x0046a440 at 0x0045B3A0 inside FUN_0045b130 (explicit restock)
static uint32_t __fastcall HookedRestockFillShop(void* pMgr, void* unusedEdx, int mapIdx, int charIdx) {
    g_activeShopMapIdx = mapIdx;
    g_activeShopCharIdx = charIdx;
    g_inExplicitRestock = true;

    auto fnFill = reinterpret_cast<PFN_FillShopInv>(ADDR_FILL_SHOP_INV);
    const uint32_t res = fnFill(pMgr, unusedEdx, mapIdx, charIdx);

    if (g_config.sortShopInventory) {
        SortVendorInventorySEH(mapIdx, charIdx);
    }

    g_inExplicitRestock = false;
    return res;
}

// Hook #3: Replaces CALL 0x0046a440 at 0x004E5DA7 inside FUN_004e5c60 (opening shop UI)
static uint32_t __fastcall HookedOpenShopFill(void* pMgr, void* unusedEdx, int mapIdx, int charIdx) {
    g_activeShopMapIdx = mapIdx;
    g_activeShopCharIdx = charIdx;

    // Always clean any forbidden magic books/scrolls on old saves
    if (g_config.removeForbiddenMagicFromShops) {
        MagicLorePurgeVendorShop(mapIdx, charIdx);
    }

    if (g_config.noShopRefreshOnTalk && !g_inExplicitRestock) {
        const uint32_t curCount = GetVendorItemCountSEH(mapIdx, charIdx);
        if (curCount > 0u) {
            // Do NOT auto-top-up bought slots when reopening dialogue!
            return 1u;
        }
    }

    auto fnFill = reinterpret_cast<PFN_FillShopInv>(ADDR_FILL_SHOP_INV);
    const uint32_t res = fnFill(pMgr, unusedEdx, mapIdx, charIdx);
    if (g_config.sortShopInventory) {
        SortVendorInventorySEH(mapIdx, charIdx);
    }
    return res;
}

// Hook #4: Replaces CALL 0x0052c9b0 at 0x0046A3A6 inside FUN_00469e40 (enhance item enchant odds by level/city)
static uint32_t __fastcall HookedShopFinalizeItem(void* pItemMgr, void* unusedEdx, void* pItemVoid) {
    if (g_config.betterShopScaling && pItemMgr && pItemVoid) {
        __try {
            BYTE* pItem = reinterpret_cast<BYTE*>(pItemVoid);
            const int32_t itemId = *reinterpret_cast<const int32_t*>(pItem);
            const BYTE* mgr = reinterpret_cast<const BYTE*>(pItemMgr);
            const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(mgr + 0xA4);

            if (itemId >= 0 && static_cast<uint32_t>(itemId) < itemCount) {
                const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(mgr + 0x8C);
                const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(mgr + 0xA0);
                const BYTE* pDef = pDataBuf + pOffsets[itemId];
                const uint32_t tp = *reinterpret_cast<const uint32_t*>(pDef);
                const uint8_t numRelict = pDef[0xA4];

                const bool isEquip = (tp == 0u || tp == 1u || tp == 2u ||
                                      (tp >= 7u && tp <= 12u));
                if (isEquip && numRelict == 0u) {
                    const int tier = ComputeCurrentShopTier(); // 0..100
                    auto fnEnchant = reinterpret_cast<PFN_EnchantItem>(ADDR_ENCHANT_ITEM);

                    const uint8_t firstAttr = pItem[0x0D];
                    if (firstAttr == 0xFFu) {
                        // Plain item: upgrade chance scales from 0% (tier 0) up to 75% (tier 100)
                        const uint32_t upgradePct = static_cast<uint32_t>((tier * 75) / 100);
                        if ((NextShopRand() % 100u) < upgradePct) {
                            const uint32_t rarePct = static_cast<uint32_t>(15 + (tier * 45) / 100);
                            const int enchTier = ((NextShopRand() % 100u) < rarePct) ? 6 : 5;
                            fnEnchant(pItemMgr, nullptr, pItemVoid, enchTier, 1u, 1u);
                        }
                    } else if (firstAttr < 0x50u) {
                        // Basic tier-5 magic item: chance to promote to strong tier-6 scales 0% -> 55%
                        const uint32_t promotePct = static_cast<uint32_t>((tier * 55) / 100);
                        if ((NextShopRand() % 100u) < promotePct) {
                            fnEnchant(pItemMgr, nullptr, pItemVoid, 6, 1u, 1u);
                        }
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }

    auto fnCalcPrice = reinterpret_cast<PFN_CalcItemPrice>(ADDR_CALC_ITEM_PRICE);
    const uint32_t retVal = fnCalcPrice(pItemMgr, unusedEdx, pItemVoid);
    return StackableItemsAdjustShopFinalizeSEH(pItemMgr, pItemVoid, retVal);
}

// Level/city-scaled base item selector for Armor (0), Shields (1), Weapons (2).
uint32_t ShopOverhaulTryPickScaledBaseItem(void* pItemMgr, int itemType) {
    if (!g_config.betterShopScaling || !pItemMgr) return 0xFFFFFFFFu;
    if (itemType != 0 && itemType != 1 && itemType != 2) return 0xFFFFFFFFu;

    __try {
        const BYTE* mgr = reinterpret_cast<const BYTE*>(pItemMgr);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(mgr + 0xA4);
        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(mgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(mgr + 0xA0);
        if (!pDataBuf || !pOffsets || itemCount == 0u) return 0xFFFFFFFFu;

        struct Cand {
            uint32_t id;
            uint32_t price;
        };
        Cand cands[64];
        uint32_t n = 0;
        for (uint32_t id = 0; id < itemCount && n < 64u; ++id) {
            const BYTE* pDef = pDataBuf + pOffsets[id];
            const uint32_t tp = *reinterpret_cast<const uint32_t*>(pDef);
            const uint32_t fl = *reinterpret_cast<const uint32_t*>(pDef + 0x9A);
            if (tp == static_cast<uint32_t>(itemType) && (fl & 2u) == 0u) {
                cands[n].id = id;
                cands[n].price = *reinterpret_cast<const uint32_t*>(pDef + 0x96);
                ++n;
            }
        }
        if (n < 2u) return 0xFFFFFFFFu;

        std::sort(cands, cands + n, [](const Cand& a, const Cand& b) {
            return a.price < b.price;
        });

        const int tier = ComputeCurrentShopTier(); // 0..100
        // Target normalized rank in [0..1000] based on progression tier
        // tier 0 (Act 1 lvl 1)   -> target ~250 (low/mid gear)
        // tier 50 (Act 2 lvl 15) -> target ~625 (mid/high gear)
        // tier 100 (Act 3 lvl 30)-> target ~920 (top-tier gear)
        const int targetPos = 250 + (tier * 670) / 100;

        uint32_t weights[64];
        uint32_t totalW = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const int pos = static_cast<int>((i * 1000u) / (n - 1u));
            int dist = pos - targetPos;
            if (dist < 0) dist = -dist;
            // Smooth bell-shaped weight peaking at targetPos; sharply suppresses bottom junk in high-tier shops
            int w = 100 - (dist * 100) / 550;
            if (tier >= 50 && pos < 200) {
                w = 1; // Virtually eliminate 1g-40g starter trash in Act 2/3 shops
            }
            if (w < 2) w = 2;
            weights[i] = static_cast<uint32_t>(w);
            totalW += weights[i];
        }
        if (totalW == 0u) return 0xFFFFFFFFu;

        uint32_t roll = NextShopRand() % totalW;
        for (uint32_t i = 0; i < n; ++i) {
            if (roll < weights[i]) {
                return cands[i].id;
            }
            roll -= weights[i];
        }
        return cands[n - 1u].id;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFFu;
    }
}

void ShopOverhaulInit() {
    if (g_shopInit) return;
    g_shopInit = true;

    if (!g_config.noShopRefreshOnTalk && !g_config.betterShopScaling &&
        !g_config.sortShopInventory && !g_config.enableStackableConsumables) {
        LogInfo("[ShopOverhaul] Disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    // --- Part A: Persistent Stock + Restock Gate + Sorting (Hooks #1, #2, #3) ---
    if (g_config.noShopRefreshOnTalk || g_config.sortShopInventory) {
        const bool sig1 = VerifySignatureSEH(ADDR_WIPE_SIG, kSigWipeGate, sizeof(kSigWipeGate));
        const bool sig2 = VerifySignatureSEH(ADDR_RESTOCK_CALL_SIG, kSigRestockCall, sizeof(kSigRestockCall));
        const bool sig3 = VerifySignatureSEH(ADDR_OPENSHOP_SIG, kSigOpenShopCall, sizeof(kSigOpenShopCall));

        if (sig1 && sig2 && sig3) {
            g_execPage = static_cast<uint8_t*>(
                VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (g_execPage) {
                memcpy(g_savedWipeEntry, reinterpret_cast<const void*>(ADDR_WIPE_ENTRY), 8);

                // Stub at g_execPage for 0x0045B250:
                //   push [ebp+10h] (targetId)
                //   push [ebp+08h] (mapIdx)
                //   call ShouldRestockVendorOnTalk
                //   test eax, eax
                //   jz   skip_to_open
                //   <original 8 bytes: 8B 45 10 25 FF FF FF 0F>
                //   jmp  0x0045B258
                // skip_to_open:
                //   jmp  0x0045B3A5
                uint8_t* stub = g_execPage;
                size_t k = 0;
                stub[k++] = 0xFF; stub[k++] = 0x75; stub[k++] = 0x10; // push [ebp+10h]
                stub[k++] = 0xFF; stub[k++] = 0x75; stub[k++] = 0x08; // push [ebp+08h]
                stub[k++] = 0xE8;                                     // call ShouldRestockVendorOnTalk
                int32_t relFn = static_cast<int32_t>(
                    reinterpret_cast<uintptr_t>(&ShouldRestockVendorOnTalk) - (reinterpret_cast<uintptr_t>(stub + k - 1) + 5));
                memcpy(stub + k, &relFn, 4);
                k += 4;
                stub[k++] = 0x85; stub[k++] = 0xC0;                   // test eax, eax
                stub[k++] = 0x74; stub[k++] = 13;                     // jz +13 (skip 8 orig bytes + 5 byte jmp)
                memcpy(stub + k, g_savedWipeEntry, 8);
                k += 8;
                stub[k++] = 0xE9;                                     // jmp 0x0045B258 (do full wipe & restock)
                int32_t relContinue = static_cast<int32_t>(
                    (ADDR_WIPE_ENTRY + 8) - (reinterpret_cast<uintptr_t>(stub + k - 1) + 5));
                memcpy(stub + k, &relContinue, 4);
                k += 4;
                // skip_to_open:
                stub[k++] = 0xE9;                                     // jmp 0x0045B3A5 (open shop directly!)
                int32_t relSkip = static_cast<int32_t>(
                    ADDR_WIPE_SKIP_TARGET - (reinterpret_cast<uintptr_t>(stub + k - 1) + 5));
                memcpy(stub + k, &relSkip, 4);
                k += 4;

                bool ok1 = false;
                DWORD oldProt = 0;
                if (VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    uint8_t* p = reinterpret_cast<uint8_t*>(ADDR_WIPE_ENTRY);
                    p[0] = 0xE9;
                    int32_t relStub = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stub) - (ADDR_WIPE_ENTRY + 5));
                    memcpy(p + 1, &relStub, 4);
                    p[5] = 0x90; p[6] = 0x90; p[7] = 0x90;
                    VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, oldProt, &oldProt);
                    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8);
                    ok1 = true;
                }

                bool ok2 = ok1 && PatchRel32Call(ADDR_RESTOCK_CALL, reinterpret_cast<uintptr_t>(&HookedRestockFillShop), g_savedRestockDisp);
                bool ok3 = ok2 && PatchRel32Call(ADDR_OPENSHOP_CALL, reinterpret_cast<uintptr_t>(&HookedOpenShopFill), g_savedOpenShopDisp);

                if (ok1 && ok2 && ok3) {
                    FlushInstructionCache(GetCurrentProcess(), g_execPage, 64);
                    g_persistHooksActive = true;
                    LogInfo("[ShopOverhaul] Persistent shops active! NoRefreshOnTalk=%d RestockOnLevelUp=%d RestockMin=%u SortStock=%d.",
                            g_config.noShopRefreshOnTalk ? 1 : 0,
                            g_config.shopRestockOnLevelUp ? 1 : 0,
                            g_config.shopRestockMinutes,
                            g_config.sortShopInventory ? 1 : 0);
                } else {
                    if (ok2) RestoreRel32Call(ADDR_RESTOCK_CALL, g_savedRestockDisp);
                    if (ok1 && VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
                        memcpy(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), g_savedWipeEntry, 8);
                        VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, oldProt, &oldProt);
                    }
                    VirtualFree(g_execPage, 0, MEM_RELEASE);
                    g_execPage = nullptr;
                    LogError("[ShopOverhaul] Failed to install persistent shop hooks (ok=%d,%d,%d).", ok1, ok2, ok3);
                }
            }
        } else {
            LogWarn("[ShopOverhaul] Persistent shop signature mismatch (sig=%d,%d,%d) - skipping.", sig1, sig2, sig3);
        }
    }

    // --- Part B: Level/City Item Enchantment Scaling + Stackable Shop Count Guard (Hook #4) ---
    if (g_config.betterShopScaling || g_config.enableStackableConsumables) {
        if (VerifySignatureSEH(ADDR_FINALIZE_ITEM_SIG, kSigFinalizeItem, sizeof(kSigFinalizeItem))) {
            if (PatchRel32Call(ADDR_FINALIZE_ITEM_CALL, reinterpret_cast<uintptr_t>(&HookedShopFinalizeItem), g_savedFinalizeDisp)) {
                g_scalingHookActive = true;
                LogInfo("[ShopOverhaul] FinalizeItem hook active (BetterShopScaling=%d, StackableShopGuard=%d).",
                        g_config.betterShopScaling ? 1 : 0,
                        g_config.enableStackableConsumables ? 1 : 0);
            }
        } else {
            LogWarn("[ShopOverhaul] FinalizeItem signature mismatch at 0x%08X - skipping finalize hook.",
                    static_cast<unsigned>(ADDR_FINALIZE_ITEM_SIG));
        }
    }
}

void ShopOverhaulShutdown() {
    if (!g_shopInit) return;
    if (g_scalingHookActive) {
        RestoreRel32Call(ADDR_FINALIZE_ITEM_CALL, g_savedFinalizeDisp);
        g_scalingHookActive = false;
    }
    if (g_persistHooksActive) {
        RestoreRel32Call(ADDR_OPENSHOP_CALL, g_savedOpenShopDisp);
        RestoreRel32Call(ADDR_RESTOCK_CALL, g_savedRestockDisp);
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), g_savedWipeEntry, 8);
            VirtualProtect(reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_WIPE_ENTRY), 8);
        }
        g_persistHooksActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    g_shopInit = false;
}

bool ShopOverhaulIsActive() {
    return g_persistHooksActive || g_scalingHookActive;
}
