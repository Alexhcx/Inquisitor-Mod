#include "stackable_items.h"

#ifndef STACKABLE_ITEMS_UNIT_TEST
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstring>
#endif

static constexpr uint32_t ITEM_TYPE_WEAPON      = 2u;
static constexpr uint32_t ITEM_TYPE_POTION      = 3u;
static constexpr uint32_t ITEM_TYPE_ARROW       = 5u;
static constexpr uint32_t ITEM_TYPE_MISC        = 14u;
static constexpr uint32_t ITEM_TYPE_MAGIC_BOOK  = 15u;
static constexpr uint32_t ITEM_TYPE_SPELL_SCROLL = 16u;

static constexpr uint32_t ITEM_FLAG_UNIQUE_OR_QUEST = 0x06u; // 0x02 (Unique) | 0x04 (Quest)
static constexpr uint8_t  WEAPON_SUBTYPE_THROW_1    = 0x1Fu;
static constexpr uint8_t  WEAPON_SUBTYPE_THROW_2    = 0x20u;

static constexpr uint32_t VANILLA_ARROW_STACK       = 50u;
static constexpr uint32_t VANILLA_ARROW_MIN_DROP    = 12u;
static constexpr uint32_t VANILLA_THROW_STACK       = 30u;

uint32_t StackableItemsClampCap(uint32_t rawCap) {
    if (rawCap < 1u) return 1u;
    if (rawCap > 255u) return 255u;
    return rawCap;
}

bool StackableItemsClassify(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    const StackableItemsPolicy& policy,
    uint32_t* outMaxStack) {
    if (!policy.enabled) return false;
    const uint32_t cap = StackableItemsClampCap(policy.maxStack);

    bool match = false;
    if (itemType == ITEM_TYPE_POTION && policy.stackPotions) {
        match = true;
    } else if (itemType == ITEM_TYPE_SPELL_SCROLL && policy.stackScrolls) {
        match = true;
    } else if (itemType == ITEM_TYPE_MAGIC_BOOK && policy.stackMagicBooks) {
        match = true;
    } else if (itemType == ITEM_TYPE_MISC && (itemFlags & ITEM_FLAG_UNIQUE_OR_QUEST) == 0u && policy.stackGems) {
        match = true;
    } else if (itemType == ITEM_TYPE_ARROW && policy.stackAmmoToMax) {
        match = true;
    } else if (itemType == ITEM_TYPE_WEAPON &&
               (subType == WEAPON_SUBTYPE_THROW_1 || subType == WEAPON_SUBTYPE_THROW_2) &&
               policy.stackAmmoToMax) {
        match = true;
    }

    if (match && outMaxStack) {
        *outMaxStack = cap;
    }
    return match;
}

uint32_t StackableItemsAdjustCreatedCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t currentCount,
    uint32_t maxCap,
    const StackableItemsPolicy& policy) {
    uint32_t cap = 0;
    if (!StackableItemsClassify(itemType, subType, itemFlags, policy, &cap)) {
        return currentCount;
    }
    if (maxCap > 0u) cap = StackableItemsClampCap(maxCap);

    // Potions, Scrolls, Magic Books, and Gems ALWAYS spawn as 1 unit (never a full 99-stack!).
    if (itemType == ITEM_TYPE_POTION ||
        itemType == ITEM_TYPE_SPELL_SCROLL ||
        itemType == ITEM_TYPE_MAGIC_BOOK ||
        itemType == ITEM_TYPE_MISC) {
        return 1u;
    }

    // Arrows: vanilla rolls random [cap/4 .. cap] in FUN_0052fef0.
    // Preserve vanilla loot drop balance (12..50) when cap > 50 so enemies/chests don't flood arrows.
    if (itemType == ITEM_TYPE_ARROW) {
        if (currentCount == 0u) return 1u;
        if (cap > VANILLA_ARROW_STACK && currentCount > VANILLA_ARROW_STACK) {
            uint32_t scaled = (currentCount * VANILLA_ARROW_STACK + (cap / 2u)) / cap;
            if (scaled < VANILLA_ARROW_MIN_DROP) scaled = VANILLA_ARROW_MIN_DROP;
            if (scaled > VANILLA_ARROW_STACK) scaled = VANILLA_ARROW_STACK;
            return scaled;
        }
        return (currentCount > cap) ? cap : currentCount;
    }

    // Throwing Weapons: vanilla sets initial stack = cap (30). Preserve 30-unit drops when cap > 30.
    if (itemType == ITEM_TYPE_WEAPON &&
        (subType == WEAPON_SUBTYPE_THROW_1 || subType == WEAPON_SUBTYPE_THROW_2)) {
        if (currentCount == 0u) return 1u;
        const uint32_t dropCap = (cap < VANILLA_THROW_STACK) ? cap : VANILLA_THROW_STACK;
        return (currentCount > dropCap) ? dropCap : currentCount;
    }

    return currentCount;
}

uint32_t StackableItemsAdjustShopSpawnCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t origCount,
    const StackableItemsPolicy& policy) {
    uint32_t cap = 0;
    if (!StackableItemsClassify(itemType, subType, itemFlags, policy, &cap)) {
        return origCount;
    }

    // Potions (Type 3): FUN_00469e40 handles them natively right after 0x0046A3A6
    // (basic Health/Mana/Stamina potions fill to cap & sell 1-by-1; special potions reset to 1).
    if (itemType == ITEM_TYPE_POTION) {
        return origCount;
    }

    // Scrolls, Magic Books, and Gems: shops must sell 1 unit per slot (not 99-stacks!).
    if (itemType == ITEM_TYPE_SPELL_SCROLL ||
        itemType == ITEM_TYPE_MAGIC_BOOK ||
        itemType == ITEM_TYPE_MISC) {
        return 1u;
    }

    // Arrows & Throwing Weapons: keep vanilla shop bundle sizes (50 / 30) so bundle prices stay fair.
    if (itemType == ITEM_TYPE_ARROW) {
        return (cap < VANILLA_ARROW_STACK) ? cap : VANILLA_ARROW_STACK;
    }
    if (itemType == ITEM_TYPE_WEAPON &&
        (subType == WEAPON_SUBTYPE_THROW_1 || subType == WEAPON_SUBTYPE_THROW_2)) {
        return (cap < VANILLA_THROW_STACK) ? cap : VANILLA_THROW_STACK;
    }

    return origCount;
}

uint32_t StackableItemsAdjustCharTypeSpawnCount(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t origCount,
    const StackableItemsPolicy& policy) {
    uint32_t cap = 0;
    if (!StackableItemsClassify(itemType, subType, itemFlags, policy, &cap)) {
        return origCount;
    }

    // Hero/companion/NPC starting items from main.cht (FUN_004a7c20 @ 0x004A7E3C):
    // Potions, Scrolls, Magic Books, and Gems MUST spawn with 1 unit (not maxStack = 99!).
    if (itemType == ITEM_TYPE_POTION ||
        itemType == ITEM_TYPE_SPELL_SCROLL ||
        itemType == ITEM_TYPE_MAGIC_BOOK ||
        itemType == ITEM_TYPE_MISC) {
        return 1u;
    }

    // Arrows & Throwing Weapons on CharTypes keep vanilla quiver/bundle sizes (50 / 30).
    if (itemType == ITEM_TYPE_ARROW) {
        return (cap < VANILLA_ARROW_STACK) ? cap : VANILLA_ARROW_STACK;
    }
    if (itemType == ITEM_TYPE_WEAPON &&
        (subType == WEAPON_SUBTYPE_THROW_1 || subType == WEAPON_SUBTYPE_THROW_2)) {
        return (cap < VANILLA_THROW_STACK) ? cap : VANILLA_THROW_STACK;
    }

    return origCount;
}

bool StackableItemsNormalizeDeserialized(
    uint32_t itemType,
    uint8_t  subType,
    uint32_t itemFlags,
    uint32_t* pCount,
    uint32_t* pMax,
    const StackableItemsPolicy& policy) {
    if (!pCount || !pMax) return false;
    uint32_t cap = 0;
    if (!StackableItemsClassify(itemType, subType, itemFlags, policy, &cap)) {
        return false;
    }
    if (*pCount == 0u) {
        *pCount = 1u;
    }
    *pMax = cap;
    return true;
}

bool StackableItemsShouldSplitOnShopPlayerPickup(
    const StackableItemsPolicy& policy,
    bool shiftHeld) {
    if (!policy.enabled || !policy.stackPotions) {
        return true; // Preserve vanilla behavior when potion stacking is disabled
    }
    // Pick up the full potion stack by default; hold Shift to split 1 potion off the stack.
    return shiftHeld;
}

#ifndef STACKABLE_ITEMS_UNIT_TEST

// ============================================================================
// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
// ============================================================================
static constexpr uintptr_t ADDR_ROOT_PTR                  = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_SHOP_PLAYER_PICKUP_SIG    = 0x0044B8FEu; // Inside FUN_00449050 (player potion pickup while shop open)
static constexpr uintptr_t ADDR_SHOP_PLAYER_PICKUP_CALL   = 0x0044B917u; // CALL 0x0052f870 (triggers split-to-1 when mode == 2)
static constexpr uintptr_t ADDR_PLACE_ITEM_AT             = 0x004561B0u; // FUN_004561b0 (__thiscall, RET 0x14)
static constexpr uintptr_t ADDR_ADD_ITEM_TO_CHAR       = 0x0045ED70u; // FUN_0045ed70 (__thiscall, RET 0x10)
static constexpr uintptr_t ADDR_IDENTIFY_ITEM          = 0x0047DFC0u; // FUN_0047dfc0 (__thiscall, RET 0x0C)
static constexpr uintptr_t ADDR_CHARTYPE_FINALIZE_SIG  = 0x004A7E30u; // Inside FUN_004a7c20 (CreateCharTypeItem)
static constexpr uintptr_t ADDR_CHARTYPE_FINALIZE_CALL = 0x004A7E3Cu; // CALL 0x0052c9b0
static constexpr uintptr_t ADDR_CALC_ITEM_MAX_DUR      = 0x0052C9B0u; // FUN_0052c9b0 (__thiscall, RET 0x04)
static constexpr uintptr_t ADDR_DESERIALIZE_ITEM       = 0x00527C50u; // FUN_00527c50 (__thiscall, RET 0x10)
static constexpr uintptr_t ADDR_GET_ITEM_QTY_MODE      = 0x0052F870u; // FUN_0052f870 (__thiscall, RET 0x0C)
static constexpr uintptr_t ADDR_CAN_STACK_ITEMS        = 0x0052FA90u; // FUN_0052fa90 (__thiscall, RET 0x0C)
static constexpr uintptr_t ADDR_MERGE_ITEM_STACKS      = 0x0052FB70u; // FUN_0052fb70 (__thiscall, RET 0x08)
static constexpr uintptr_t ADDR_CREATE_ITEM            = 0x0052FEF0u; // FUN_0052fef0 (__thiscall, RET 0x0C)

// Exact prologue signatures verified via Ghidra disassembly
static const uint8_t kSigGetItemQtyMode[12] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20,
    0x89, 0x4D, 0xE0, 0x83, 0x7D, 0x08
};
static const uint8_t kSigCreateItem[13] = {
    0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00,
    0x56, 0x89, 0x4D, 0x90
};
static const uint8_t kSigDeserializeItem[12] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10,
    0x89, 0x4D, 0xF0, 0xC7, 0x45, 0xFC
};
static const uint8_t kSigMergeStacks[12] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C,
    0x89, 0x4D, 0xF4, 0x8B, 0x45, 0x08
};
static const uint8_t kSigAddItemToChar[12] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x30,
    0x89, 0x4D, 0xD0, 0x83, 0x7D, 0x10
};
static const uint8_t kSigCharTypeFinalize[23] = {
    0x8B, 0x55, 0x08,                         // mov edx, [ebp+8]
    0x52,                                     // push edx
    0xA1, 0x50, 0xFA, 0x6F, 0x00,             // mov eax, [0x006FFA50]
    0x8B, 0x48, 0x10,                         // mov ecx, [eax+10h]
    0xE8, 0x6F, 0x4B, 0x08, 0x00,             // call 0x0052C9B0
    0x8B, 0x4D, 0x08,                         // mov ecx, [ebp+8]
    0x89, 0x41, 0x04                          // mov [ecx+4], eax
};
static const uint8_t kSigShopPlayerPickup[38] = {
    0x83, 0xBD, 0xEC, 0xF7, 0xFF, 0xFF, 0x03, // cmp dword ptr [ebp-814h], 3 (ITEM_TYPE_POTION)
    0x75, 0x79,                               // jnz 0x0044B980
    0x6A, 0x00,                               // push 0
    0x6A, 0xFF,                               // push -1
    0x8D, 0x55, 0xCC,                         // lea edx, [ebp-34h]
    0x52,                                     // push edx
    0xA1, 0x50, 0xFA, 0x6F, 0x00,             // mov eax, [0x006FFA50]
    0x8B, 0x48, 0x10,                         // mov ecx, [eax+10h]
    0xE8, 0x54, 0x3F, 0x0E, 0x00,             // call 0x0052F870
    0x0F, 0xB6, 0xC8,                         // movzx ecx, al
    0x83, 0xF9, 0x02,                         // cmp ecx, 2
    0x75, 0x5C                                // jnz 0x0044B980
};

using PFN_GetItemQtyMode = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int32_t* pItem, int32_t itemId, uint32_t* pOutMax);
using PFN_CreateItem     = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int32_t* pItemOut, uint32_t itemId, uint32_t flags);
using PFN_Deserialize    = uint32_t (__fastcall*)(void* pThis, void* unusedEdx, const void* pSrc, int32_t* pItemOut, uint32_t versionFlags, int32_t* pOutBytes);
using PFN_MergeStacks    = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int32_t* pDest, int32_t* pSrc);
using PFN_AddItemToChar  = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, int32_t* pItem, uint32_t flags);
using PFN_PlaceItemAt    = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, int32_t x, uint32_t y, int32_t* pItem);
using PFN_IdentifyItem   = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, int32_t* pItem);
using PFN_CanStackItems  = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, const int32_t* pItem1, const int32_t* pItem2, uint32_t* pOutMax);
using PFN_CalcItemMaxDur = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, void* pItem);

struct InlineHookState {
    uintptr_t targetAddr = 0;
    size_t    stolenLen = 0;
    uint8_t   savedBytes[16] = {0};
    bool      active = false;
};

static StackableItemsStatus g_status;
static uint8_t*             g_execPage = nullptr;
static size_t               g_execOffset = 0;

static InlineHookState      g_hkQtyMode;
static InlineHookState      g_hkCreateItem;
static InlineHookState      g_hkDeserialize;
static InlineHookState      g_hkMergeStacks;
static InlineHookState      g_hkAddItem;
static uint8_t              g_savedCharTypeDisp[4] = {0};
static uint8_t              g_savedShopPlayerPickupDisp[4] = {0};

static PFN_GetItemQtyMode   g_origGetItemQtyMode = nullptr;
static PFN_CreateItem       g_origCreateItem = nullptr;
static PFN_Deserialize      g_origDeserialize = nullptr;
static PFN_MergeStacks      g_origMergeStacks = nullptr;
static PFN_AddItemToChar    g_origAddItemToChar = nullptr;

static StackableItemsPolicy GetActivePolicy() {
    StackableItemsPolicy p;
    p.enabled           = g_config.enableStackableConsumables;
    p.maxStack          = StackableItemsClampCap(g_config.maxConsumableStack);
    p.stackPotions      = g_config.stackPotions;
    p.stackScrolls      = g_config.stackScrolls;
    p.stackMagicBooks   = g_config.stackMagicBooks;
    p.stackGems         = g_config.stackGems;
    p.stackAmmoToMax    = g_config.stackAmmoToMax;
    p.autoStackOnPickup = g_config.autoStackOnPickup;
    return p;
}

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool InstallInlineHook(
    InlineHookState& st,
    uintptr_t targetAddr,
    size_t stolenLen,
    void* hookFn,
    void** outTrampoline) {
    if (!g_execPage || stolenLen < 5 || stolenLen > sizeof(st.savedBytes) || g_execOffset + 32 > 4096) {
        return false;
    }

    uint8_t* tramp = g_execPage + g_execOffset;
    g_execOffset += 32;

    memcpy(st.savedBytes, reinterpret_cast<const void*>(targetAddr), stolenLen);
    memcpy(tramp, st.savedBytes, stolenLen);
    tramp[stolenLen] = 0xE9;
    const int32_t relBack = static_cast<int32_t>(
        (targetAddr + stolenLen) - (reinterpret_cast<uintptr_t>(tramp + stolenLen) + 5));
    memcpy(tramp + stolenLen + 1, &relBack, 4);

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(targetAddr), stolenLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }

    uint8_t* p = reinterpret_cast<uint8_t*>(targetAddr);
    p[0] = 0xE9;
    const int32_t relHook = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(hookFn) - (targetAddr + 5));
    memcpy(p + 1, &relHook, 4);
    for (size_t i = 5; i < stolenLen; ++i) {
        p[i] = 0x90;
    }
    VirtualProtect(reinterpret_cast<void*>(targetAddr), stolenLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), tramp, 32);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(targetAddr), stolenLen);

    st.targetAddr = targetAddr;
    st.stolenLen = stolenLen;
    st.active = true;
    *outTrampoline = tramp;
    return true;
}

static void RemoveInlineHook(InlineHookState& st) {
    if (!st.active) return;
    DWORD oldProt = 0;
    if (VirtualProtect(reinterpret_cast<void*>(st.targetAddr), st.stolenLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(reinterpret_cast<void*>(st.targetAddr), st.savedBytes, st.stolenLen);
        VirtualProtect(reinterpret_cast<void*>(st.targetAddr), st.stolenLen, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(st.targetAddr), st.stolenLen);
    }
    st.active = false;
}

static void* GetItemMgrSEH() {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return nullptr;
        return *reinterpret_cast<void* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool ReadItemDefFieldsSEH(
    const void* pItemMgrVoid,
    int32_t itemIdSigned,
    uint32_t* outType,
    uint8_t* outSubType,
    uint32_t* outFlags) {
    if (!pItemMgrVoid || itemIdSigned < 0) return false;
    __try {
        const BYTE* mgr = reinterpret_cast<const BYTE*>(pItemMgrVoid);
        const uint32_t itemId = static_cast<uint32_t>(itemIdSigned);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(mgr + 0xA4);
        if (itemId >= itemCount) return false;

        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(mgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(mgr + 0xA0);
        if (!pDataBuf || !pOffsets) return false;

        const BYTE* pDef = pDataBuf + pOffsets[itemId];
        *outType    = *reinterpret_cast<const uint32_t*>(pDef);
        *outFlags   = *reinterpret_cast<const uint32_t*>(pDef + 0x9A);
        *outSubType = pDef[0xA5];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void NormalizeItemInstanceSEH(const void* pItemMgr, int32_t* pItem, const StackableItemsPolicy& policy) {
    if (!pItemMgr || !pItem) return;
    __try {
        const int32_t id = *pItem;
        if (id < 0) return;
        uint32_t tp = 0, fl = 0;
        uint8_t sub = 0;
        if (!ReadItemDefFieldsSEH(pItemMgr, id, &tp, &sub, &fl)) return;

        uint32_t count = static_cast<uint32_t>(pItem[1]);
        uint32_t maxV  = static_cast<uint32_t>(pItem[2]);
        if (StackableItemsNormalizeDeserialized(tp, sub, fl, &count, &maxV, policy)) {
            pItem[1] = static_cast<int32_t>(count);
            pItem[2] = static_cast<int32_t>(maxV);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// ============================================================================
// Hook #1: FUN_0052f870 (GetItemQuantityMode)
// ============================================================================
static uint32_t __fastcall HookedGetItemQtyMode(
    void* pItemMgr, void* unusedEdx, int32_t* pItem, int32_t itemId, uint32_t* pOutMax) {
    const StackableItemsPolicy policy = GetActivePolicy();
    if (policy.enabled && pItemMgr) {
        int32_t effId = itemId;
        if (pItem != nullptr) {
            __try { effId = *pItem; } __except (EXCEPTION_EXECUTE_HANDLER) { effId = -1; }
        }
        uint32_t tp = 0, fl = 0, cap = 0;
        uint8_t sub = 0;
        if (effId >= 0 &&
            ReadItemDefFieldsSEH(pItemMgr, effId, &tp, &sub, &fl) &&
            StackableItemsClassify(tp, sub, fl, policy, &cap)) {
            if (pOutMax) {
                __try { *pOutMax = cap; } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            if (pItem) {
                __try {
                    if (pItem[1] == 0) {
                        pItem[1] = 1;
                    }
                    pItem[2] = static_cast<int32_t>(cap);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            return 2u;
        }
    }
    return g_origGetItemQtyMode(pItemMgr, unusedEdx, pItem, itemId, pOutMax);
}

// ============================================================================
// Hook #2: FUN_0052fef0 (CreateItem)
// Ensures newly created Scrolls/Books/Gems spawn with count = 1, and keeps
// Arrow/Throwing Weapon loot drop sizes balanced while stacking up to maxStack.
// ============================================================================
static uint32_t __fastcall HookedCreateItem(
    void* pItemMgr, void* unusedEdx, int32_t* pItemOut, uint32_t itemId, uint32_t flags) {
    const uint32_t res = g_origCreateItem(pItemMgr, unusedEdx, pItemOut, itemId, flags);
    if ((res & 0xFFu) != 0u && pItemMgr && pItemOut) {
        const StackableItemsPolicy policy = GetActivePolicy();
        if (policy.enabled) {
            __try {
                const int32_t createdId = *pItemOut;
                uint32_t tp = 0, fl = 0, cap = 0;
                uint8_t sub = 0;
                if (createdId >= 0 &&
                    ReadItemDefFieldsSEH(pItemMgr, createdId, &tp, &sub, &fl) &&
                    StackableItemsClassify(tp, sub, fl, policy, &cap)) {
                    const uint32_t curCount = static_cast<uint32_t>(pItemOut[1]);
                    const uint32_t adj = StackableItemsAdjustCreatedCount(tp, sub, fl, curCount, cap, policy);
                    pItemOut[1] = static_cast<int32_t>(adj);
                    pItemOut[2] = static_cast<int32_t>(cap);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }
    return res;
}

// ============================================================================
// Hook #3: FUN_00527c50 (DeserializeItem)
// Upgrades items loaded from pre-mod saves (where Potions/Scrolls/Books/Gems
// had count = 0) seamlessly to count = 1 and updates maxStack to current cap.
// ============================================================================
static uint32_t __fastcall HookedDeserializeItem(
    void* pThis, void* unusedEdx,
    const void* pSrc, int32_t* pItemOut, uint32_t versionFlags, int32_t* pOutBytes) {
    const uint32_t res = g_origDeserialize(pThis, unusedEdx, pSrc, pItemOut, versionFlags, pOutBytes);
    if ((res & 0xFFu) != 0u && pItemOut) {
        const StackableItemsPolicy policy = GetActivePolicy();
        if (policy.enabled) {
            void* pItemMgr = GetItemMgrSEH();
            if (pItemMgr) {
                NormalizeItemInstanceSEH(pItemMgr, pItemOut, policy);
            }
        }
    }
    return res;
}

// ============================================================================
// Hook #4: FUN_0052fb70 (MergeItemStacks)
// Defensively guarantees neither source nor destination ever has count == 0
// before merging.
// ============================================================================
static uint32_t __fastcall HookedMergeStacks(
    void* pItemMgr, void* unusedEdx, int32_t* pDest, int32_t* pSrc) {
    const StackableItemsPolicy policy = GetActivePolicy();
    if (policy.enabled && pItemMgr) {
        if (pDest) NormalizeItemInstanceSEH(pItemMgr, pDest, policy);
        if (pSrc)  NormalizeItemInstanceSEH(pItemMgr, pSrc, policy);
    }
    return g_origMergeStacks(pItemMgr, unusedEdx, pDest, pSrc);
}

// ============================================================================
// Hook #5: FUN_0045ed70 (AddItemToChar)
// Auto-merges stackable items into existing Quickbar / Quiver / Weapon / Inventory
// stacks before vanilla allocates a new empty grid slot!
// ============================================================================
static bool TryAutoMergeSEH(
    void* pMgr, int32_t mapIdx, int32_t charIdx, int32_t* pItem, const StackableItemsPolicy& policy) {
    __try {
        if (!pItem || *pItem < 0) return false;
        if (mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0 || charIdx >= 0xD8) return false;

        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        const BYTE* pGame = *reinterpret_cast<const BYTE* const*>(pRoot);
        void* pItemMgr = *reinterpret_cast<void* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pGame || !pItemMgr) return false;

        uint32_t tp = 0, fl = 0, cap = 0;
        uint8_t sub = 0;
        if (!ReadItemDefFieldsSEH(pItemMgr, *pItem, &tp, &sub, &fl)) return false;
        if (!StackableItemsClassify(tp, sub, fl, policy, &cap)) return false;

        NormalizeItemInstanceSEH(pItemMgr, pItem, policy);

        // For non-party NPCs (vendors), only auto-merge Potions (Type 3) so vendor Scrolls/Books/Gems stay 1-per-slot.
        const bool isParty = (charIdx < 0x10);
        if (!isParty && tp != ITEM_TYPE_POTION) {
            return false;
        }

        // Match vanilla FUN_0045ed70 line 18: identify incoming item for party BEFORE comparing stacks
        // so its identified flag (0x08) matches existing stacks in quickbar / inventory!
        if (isParty) {
            auto fnIdent = reinterpret_cast<PFN_IdentifyItem>(ADDR_IDENTIFY_ITEM);
            fnIdent(pMgr, nullptr, mapIdx, charIdx, pItem);
        }

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return false;
        BYTE* pChar = *reinterpret_cast<BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return false;

        auto fnCanStack = reinterpret_cast<PFN_CanStackItems>(ADDR_CAN_STACK_ITEMS);
        auto fnPlaceAt  = reinterpret_cast<PFN_PlaceItemAt>(ADDR_PLACE_ITEM_AT);

        // Priority 1 (Party only): Quickbar (-3, slots 0..9) for Potions
        if (isParty && tp == ITEM_TYPE_POTION) {
            for (uint32_t s = 0; s < 10u && *pItem != -1; ++s) {
                if (pChar[0x7D0 + s * 0x30] != 1u) continue;
                int32_t* qbItem = reinterpret_cast<int32_t*>(pChar + 0x7D8 + s * 0x30);
                if (*qbItem == -1) continue;
                NormalizeItemInstanceSEH(pItemMgr, qbItem, policy);
                uint32_t maxSt = 0;
                if ((fnCanStack(pItemMgr, nullptr, qbItem, pItem, &maxSt) & 0xFFu) != 0u &&
                    static_cast<uint32_t>(qbItem[1]) < maxSt) {
                    fnPlaceAt(pMgr, nullptr, mapIdx, charIdx, -3, s, pItem);
                }
            }
            if (*pItem == -1) return true;
        }

        // Priority 2 (Party only): Equipped Quiver (slot 0) for Arrows, or Weapon slot (slot 9) for Throwing Weapons
        if (isParty && tp == ITEM_TYPE_ARROW) {
            int32_t* quiverItem = reinterpret_cast<int32_t*>(pChar + 0x590);
            if (*quiverItem != -1) {
                uint32_t maxSt = 0;
                if ((fnCanStack(pItemMgr, nullptr, quiverItem, pItem, &maxSt) & 0xFFu) != 0u &&
                    static_cast<uint32_t>(quiverItem[1]) < maxSt) {
                    fnPlaceAt(pMgr, nullptr, mapIdx, charIdx, -1, 0u, pItem);
                }
            }
            if (*pItem == -1) return true;
        } else if (isParty && tp == ITEM_TYPE_WEAPON &&
                   (sub == WEAPON_SUBTYPE_THROW_1 || sub == WEAPON_SUBTYPE_THROW_2)) {
            int32_t* weapItem = reinterpret_cast<int32_t*>(pChar + 0x590 + 9u * 0x26u);
            if (*weapItem != -1) {
                uint32_t maxSt = 0;
                if ((fnCanStack(pItemMgr, nullptr, weapItem, pItem, &maxSt) & 0xFFu) != 0u &&
                    static_cast<uint32_t>(weapItem[1]) < maxSt) {
                    fnPlaceAt(pMgr, nullptr, mapIdx, charIdx, -1, 9u, pItem);
                }
            }
            if (*pItem == -1) return true;
        }

        // Priority 3: Existing matching partial stacks in Inventory Grid (pChar + 0x9BC, count at +0x9C0)
        const uint32_t invCount = *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
        if (invCount > 0u && invCount <= 256u) {
            // Re-read pInv pointer each iteration in case anything ever touches the vector
            for (uint32_t i = 0; i < invCount && *pItem != -1; ++i) {
                const uint32_t curCount = *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
                if (i >= curCount) break;
                BYTE* pInv = *reinterpret_cast<BYTE* const*>(pChar + 0x9BC);
                if (!pInv) break;

                BYTE* entry = pInv + static_cast<size_t>(i) * 0x30u;
                int32_t* invItem = reinterpret_cast<int32_t*>(entry);
                if (*invItem == -1) continue;
                NormalizeItemInstanceSEH(pItemMgr, invItem, policy);

                uint32_t maxSt = 0;
                if ((fnCanStack(pItemMgr, nullptr, invItem, pItem, &maxSt) & 0xFFu) != 0u &&
                    static_cast<uint32_t>(invItem[1]) < maxSt) {
                    const int32_t invX = *reinterpret_cast<const int32_t*>(entry + 0x28);
                    const uint32_t invY = *reinterpret_cast<const uint32_t*>(entry + 0x2C);
                    fnPlaceAt(pMgr, nullptr, mapIdx, charIdx, invX, invY, pItem);
                }
            }
        }
        return (*pItem == -1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint32_t __fastcall HookedAddItemToChar(
    void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, int32_t* pItem, uint32_t flags) {
    const StackableItemsPolicy policy = GetActivePolicy();
    if (policy.enabled && policy.autoStackOnPickup && pItem) {
        if (TryAutoMergeSEH(pMgr, mapIdx, charIdx, pItem, policy)) {
            return 1u;
        }
    }
    return g_origAddItemToChar(pMgr, unusedEdx, mapIdx, charIdx, pItem, flags);
}

// ============================================================================
// Hook #6: FUN_00449050 @ 0x0044B917 (Player potion pickup while shop is open)
// Vanilla splits potion stacks to 1 unit when clicking your own inventory while
// a shop window (+0xDC == 4) is open. Return 0 so moving/rearranging/dragging
// a potion stack picks up the entire stack (hold Shift to split 1 potion).
// ============================================================================
static uint32_t __fastcall HookedShopPlayerPickupQtyMode(
    void* pItemMgr, void* unusedEdx, int32_t* pItem, int32_t itemId, uint32_t* pOutMax) {
    const StackableItemsPolicy policy = GetActivePolicy();
    const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (!StackableItemsShouldSplitOnShopPlayerPickup(policy, shiftHeld)) {
        return 0u;
    }
    return HookedGetItemQtyMode(pItemMgr, unusedEdx, pItem, itemId, pOutMax);
}

static uint32_t __fastcall HookedCharTypeFinalizeItem(void* pItemMgr, void* unusedEdx, void* pItemVoid) {
    auto fnCalc = reinterpret_cast<PFN_CalcItemMaxDur>(ADDR_CALC_ITEM_MAX_DUR);
    const uint32_t origRet = fnCalc(pItemMgr, unusedEdx, pItemVoid);
    const StackableItemsPolicy policy = GetActivePolicy();
    if (!policy.enabled || !pItemMgr || !pItemVoid) {
        return origRet;
    }
    __try {
        const int32_t itemId = *reinterpret_cast<const int32_t*>(pItemVoid);
        uint32_t tp = 0, fl = 0;
        uint8_t sub = 0;
        if (itemId >= 0 && ReadItemDefFieldsSEH(pItemMgr, itemId, &tp, &sub, &fl)) {
            return StackableItemsAdjustCharTypeSpawnCount(tp, sub, fl, origRet, policy);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return origRet;
}

uint32_t StackableItemsAdjustShopFinalizeSEH(void* pItemMgr, void* pItemVoid, uint32_t origReturn) {
    const StackableItemsPolicy policy = GetActivePolicy();
    if (!policy.enabled || !pItemMgr || !pItemVoid) {
        return origReturn;
    }
    __try {
        const int32_t itemId = *reinterpret_cast<const int32_t*>(pItemVoid);
        uint32_t tp = 0, fl = 0;
        uint8_t sub = 0;
        if (itemId >= 0 && ReadItemDefFieldsSEH(pItemMgr, itemId, &tp, &sub, &fl)) {
            return StackableItemsAdjustShopSpawnCount(tp, sub, fl, origReturn, policy);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return origReturn;
}

void StackableItemsInit() {
    if (g_status.initialized) return;
    g_status.initialized = true;

    const StackableItemsPolicy policy = GetActivePolicy();
    if (!policy.enabled) {
        LogInfo("[StackableItems] Disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    const bool sigQty   = VerifySignatureSEH(ADDR_GET_ITEM_QTY_MODE, kSigGetItemQtyMode, sizeof(kSigGetItemQtyMode));
    const bool sigCrt   = VerifySignatureSEH(ADDR_CREATE_ITEM, kSigCreateItem, sizeof(kSigCreateItem));
    const bool sigDes   = VerifySignatureSEH(ADDR_DESERIALIZE_ITEM, kSigDeserializeItem, sizeof(kSigDeserializeItem));
    const bool sigMrg   = VerifySignatureSEH(ADDR_MERGE_ITEM_STACKS, kSigMergeStacks, sizeof(kSigMergeStacks));
    const bool sigAdd   = VerifySignatureSEH(ADDR_ADD_ITEM_TO_CHAR, kSigAddItemToChar, sizeof(kSigAddItemToChar));
    const bool sigCht   = VerifySignatureSEH(ADDR_CHARTYPE_FINALIZE_SIG, kSigCharTypeFinalize, sizeof(kSigCharTypeFinalize));
    const bool sigShopP = VerifySignatureSEH(ADDR_SHOP_PLAYER_PICKUP_SIG, kSigShopPlayerPickup, sizeof(kSigShopPlayerPickup));

    if (!sigQty || !sigCrt || !sigDes) {
        LogWarn("[StackableItems] Core signature mismatch (qty=%d, create=%d, deser=%d) - skipping.",
                sigQty ? 1 : 0, sigCrt ? 1 : 0, sigDes ? 1 : 0);
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[StackableItems] Failed to allocate executable trampoline page.");
        return;
    }
    g_execOffset = 0;

    g_status.quantityModeHookActive = InstallInlineHook(
        g_hkQtyMode, ADDR_GET_ITEM_QTY_MODE, 6, reinterpret_cast<void*>(&HookedGetItemQtyMode),
        reinterpret_cast<void**>(&g_origGetItemQtyMode));

    g_status.createItemHookActive = InstallInlineHook(
        g_hkCreateItem, ADDR_CREATE_ITEM, 9, reinterpret_cast<void*>(&HookedCreateItem),
        reinterpret_cast<void**>(&g_origCreateItem));

    g_status.deserializeHookActive = InstallInlineHook(
        g_hkDeserialize, ADDR_DESERIALIZE_ITEM, 6, reinterpret_cast<void*>(&HookedDeserializeItem),
        reinterpret_cast<void**>(&g_origDeserialize));

    if (sigMrg) {
        g_status.mergeStacksHookActive = InstallInlineHook(
            g_hkMergeStacks, ADDR_MERGE_ITEM_STACKS, 6, reinterpret_cast<void*>(&HookedMergeStacks),
            reinterpret_cast<void**>(&g_origMergeStacks));
    }
    if (sigAdd && policy.autoStackOnPickup) {
        g_status.autoStackHookActive = InstallInlineHook(
            g_hkAddItem, ADDR_ADD_ITEM_TO_CHAR, 6, reinterpret_cast<void*>(&HookedAddItemToChar),
            reinterpret_cast<void**>(&g_origAddItemToChar));
    }
    if (sigCht) {
        uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_CHARTYPE_FINALIZE_CALL + 1);
        memcpy(g_savedCharTypeDisp, pDisp, 4);
        DWORD oldProt = 0;
        if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
            const int32_t newDisp = static_cast<int32_t>(
                reinterpret_cast<uintptr_t>(&HookedCharTypeFinalizeItem) - (ADDR_CHARTYPE_FINALIZE_CALL + 5));
            memcpy(pDisp, &newDisp, 4);
            VirtualProtect(pDisp, 4, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_CHARTYPE_FINALIZE_CALL), 5);
            g_status.charTypeFinalizeHookActive = true;
        }
    }
    if (sigShopP && policy.stackPotions) {
        uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_SHOP_PLAYER_PICKUP_CALL + 1);
        memcpy(g_savedShopPlayerPickupDisp, pDisp, 4);
        DWORD oldProt = 0;
        if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
            const int32_t newDisp = static_cast<int32_t>(
                reinterpret_cast<uintptr_t>(&HookedShopPlayerPickupQtyMode) - (ADDR_SHOP_PLAYER_PICKUP_CALL + 5));
            memcpy(pDisp, &newDisp, 4);
            VirtualProtect(pDisp, 4, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_SHOP_PLAYER_PICKUP_CALL), 5);
            g_status.shopPlayerPickupHookActive = true;
        }
    }

    if (!g_status.quantityModeHookActive || !g_status.createItemHookActive ||
        !g_status.deserializeHookActive || !g_status.charTypeFinalizeHookActive) {
        LogError("[StackableItems] Partial core hook failure - rolling back all hooks.");
        StackableItemsShutdown();
        return;
    }

    LogInfo("[StackableItems] Active! MaxStack=%u Potions=%d Scrolls=%d Books=%d Gems=%d Ammo=%d AutoStack=%d (hooks: qty=%d create=%d deser=%d merge=%d auto=%d cht=%d shopPick=%d).",
            policy.maxStack,
            policy.stackPotions ? 1 : 0,
            policy.stackScrolls ? 1 : 0,
            policy.stackMagicBooks ? 1 : 0,
            policy.stackGems ? 1 : 0,
            policy.stackAmmoToMax ? 1 : 0,
            policy.autoStackOnPickup ? 1 : 0,
            g_status.quantityModeHookActive ? 1 : 0,
            g_status.createItemHookActive ? 1 : 0,
            g_status.deserializeHookActive ? 1 : 0,
            g_status.mergeStacksHookActive ? 1 : 0,
            g_status.autoStackHookActive ? 1 : 0,
            g_status.charTypeFinalizeHookActive ? 1 : 0,
            g_status.shopPlayerPickupHookActive ? 1 : 0);
}

void StackableItemsShutdown() {
    if (!g_status.initialized) return;
    if (g_status.shopPlayerPickupHookActive) {
        uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_SHOP_PLAYER_PICKUP_CALL + 1);
        DWORD oldProt = 0;
        if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(pDisp, g_savedShopPlayerPickupDisp, 4);
            VirtualProtect(pDisp, 4, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_SHOP_PLAYER_PICKUP_CALL), 5);
        }
        g_status.shopPlayerPickupHookActive = false;
    }
    if (g_status.charTypeFinalizeHookActive) {
        uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_CHARTYPE_FINALIZE_CALL + 1);
        DWORD oldProt = 0;
        if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(pDisp, g_savedCharTypeDisp, 4);
            VirtualProtect(pDisp, 4, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_CHARTYPE_FINALIZE_CALL), 5);
        }
        g_status.charTypeFinalizeHookActive = false;
    }
    RemoveInlineHook(g_hkAddItem);
    RemoveInlineHook(g_hkMergeStacks);
    RemoveInlineHook(g_hkDeserialize);
    RemoveInlineHook(g_hkCreateItem);
    RemoveInlineHook(g_hkQtyMode);
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        g_execOffset = 0;
    }
    g_status = StackableItemsStatus{};
}

StackableItemsStatus StackableItemsGetStatus() {
    return g_status;
}

#endif // !STACKABLE_ITEMS_UNIT_TEST
