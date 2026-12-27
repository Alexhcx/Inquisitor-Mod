#include "magic_lore.h"
#include "shop_overhaul.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstdint>
#include <cstring>
#include <cwchar>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR          = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_SPELL_TABLE       = 0x006E72ECu; // DAT_006e72ec (70 entries, stride 0x7B)
static constexpr size_t    SPELL_ENTRY_STRIDE     = 0x7Bu;
static constexpr uint32_t  SPELL_COUNT            = 70u;

static constexpr uintptr_t ADDR_PICK_RANDOM_ITEM  = 0x0052FE00u; // FUN_0052fe00 (__thiscall, RET 0x4)
static constexpr uintptr_t ADDR_CREATE_ITEM_INST  = 0x0052FEF0u; // FUN_0052fef0 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_FILL_SHOP_INV     = 0x0046A440u; // FUN_0046a440 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_VEC_REMOVE_AT     = 0x0047F240u; // FUN_0047f240 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_GET_STAT          = 0x004853A0u; // FUN_004853a0 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_ADD_SKILL_POINTS  = 0x00486450u; // FUN_00486450 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_CONSOLE_PRINT_W   = 0x0047CA50u; // FUN_0047ca50 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_CONSOLE_PRINT_ID  = 0x0047CC20u; // FUN_0047cc20 (__cdecl)

// Hook #1 & #2 inside FUN_00469e40 (random shop item generator)
static constexpr uintptr_t ADDR_SHOP_PICK_SIG     = 0x0046A268u;
static constexpr uintptr_t ADDR_SHOP_PICK_CALL    = 0x0046A270u; // CALL 0x0052fe00
static constexpr uintptr_t ADDR_SHOP_CREATE_SIG   = 0x0046A310u;
static constexpr uintptr_t ADDR_SHOP_CREATE_CALL  = 0x0046A319u; // CALL 0x0052fef0

// Hook #4 & #5 inside FUN_0047c160 (learning a Magic Book 0x0F or Spell Scroll 0x10)
static constexpr uintptr_t ADDR_LEARN_BOOK_SIG    = 0x0047C5F0u;
static constexpr uintptr_t ADDR_LEARN_BOOK_CALL   = 0x0047C5FFu; // CALL 0x00486450
static constexpr uintptr_t ADDR_LEARN_SCROLL_SIG  = 0x0047C6A4u;
static constexpr uintptr_t ADDR_LEARN_SCROLL_CALL = 0x0047C6C7u; // CALL 0x0047cc20

// Hook #6 inside FUN_004636a0 (casting a validated spell)
static constexpr uintptr_t ADDR_CAST_SPELL_SIG    = 0x004637D5u;
static constexpr uintptr_t ADDR_CAST_SPELL_CALL   = 0x004637EEu; // CALL 0x004853a0

static const uint8_t kSigShopPick[24] = {
    0x0D, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x49, 0x10,
    0xE8, 0x8B, 0x5B, 0x0C, 0x00,
    0x89, 0x45, 0xBC,
    0x83, 0x7D, 0xBC, 0xFF,
    0x75, 0x07,
    0x32, 0xC0
};

static const uint8_t kSigShopCreate[24] = {
    0x52,
    0xA1, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x48, 0x10,
    0xE8, 0xD2, 0x5B, 0x0C, 0x00,
    0x0F, 0xB6, 0xC8,
    0x85, 0xC9,
    0x75, 0x07,
    0x32, 0xC0,
    0xE9
};

static const uint8_t kSigFillShop[24] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08,
    0x89, 0x4D, 0xF8,
    0xA1, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x08,
    0x8B, 0x55, 0x08,
    0x8B, 0x44, 0x91, 0x60,
    0x8B
};

static const uint8_t kSigLearnBook[32] = {
    0x0F, 0xB6, 0x84, 0x11, 0xA5, 0x00, 0x00, 0x00,
    0x83, 0xC0, 0x46,
    0x50,
    0x8B, 0x4D, 0x08,
    0xE8, 0x4C, 0x9E, 0x00, 0x00,
    0xC6, 0x85, 0xAF, 0xFB, 0xFF, 0xFF, 0x01,
    0xC6, 0x85, 0x0F, 0xFC, 0xFF
};

static const uint8_t kSigLearnScroll[44] = {
    0xC6, 0x85, 0xAF, 0xFB, 0xFF, 0xFF, 0x01,
    0xC6, 0x85, 0x0F, 0xFC, 0xFF, 0xFF, 0x01,
    0x68, 0x10, 0x7C, 0x68, 0x00,
    0x6A, 0x00,
    0x8B, 0x45, 0x08,
    0x8B, 0x48, 0x10,
    0x51,
    0x8B, 0x95, 0x3C, 0xFB, 0xFF, 0xFF,
    0x52,
    0xE8, 0x54, 0x05, 0x00, 0x00,
    0x83, 0xC4, 0x10,
    0x8B
};

static const uint8_t kSigCastSpell[40] = {
    0x6A, 0x01,
    0x6A, 0x00,
    0x0F, 0xB6, 0x55, 0xE3,
    0x6B, 0xD2, 0x7B,
    0x0F, 0xB6, 0x82, 0xEC, 0x72, 0x6E, 0x00,
    0x83, 0xC0, 0x46,
    0x50,
    0x8B, 0x4D, 0x08,
    0xE8, 0xAD, 0x1B, 0x02, 0x00,
    0x89, 0x85, 0x7C, 0xFF, 0xFF, 0xFF,
    0x0F, 0xB6, 0x4D, 0xE3
};

static constexpr uint32_t ITEM_TYPE_MAGIC_BOOK   = 0x0Fu;
static constexpr uint32_t ITEM_TYPE_MAGIC_SCROLL = 0x10u;
static constexpr int16_t  ALIGNMENT_MIN          = -50;
static constexpr int16_t  ALIGNMENT_MAX          = 50;

// Allowed spell IDs (schools 0..3):
//   School 0 (Divine):        40..49
//   School 1 (True Faith):    30..39
//   School 2 (Miracles):      60..69
//   School 3 (Inquisitorial): 20..29
static const uint32_t kAllowedSpellIds[40] = {
    20, 21, 22, 23, 24, 25, 26, 27, 28, 29,
    30, 31, 32, 33, 34, 35, 36, 37, 38, 39,
    40, 41, 42, 43, 44, 45, 46, 47, 48, 49,
    60, 61, 62, 63, 64, 65, 66, 67, 68, 69
};

using PFN_PickRandomItem  = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int itemType);
using PFN_CreateItemInst  = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, uint32_t* pOutItem, uint32_t itemId, uint32_t flags);
using PFN_FillShopInv     = uint32_t (__fastcall*)(void* thisPtr, void* unusedEdx, int mapIdx, int charIdx);
using PFN_VecRemoveAt     = uint32_t (__fastcall*)(void* pVec, void* unusedEdx, uint32_t index, int count);
using PFN_GetStat         = uint32_t (__fastcall*)(void* pChar, void* unusedEdx, uint32_t statId, uint32_t* pOutBase, uint32_t flags);
using PFN_AddSkillPoints  = void     (__fastcall*)(void* pChar, void* unusedEdx, uint32_t skillId, int delta);
using PFN_ConsolePrintW   = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, uint32_t heroIdx, uint32_t colorType, const wchar_t* text);

static bool             g_magicLoreInit = false;
static bool             g_shopFilterActive = false;
static bool             g_alignPenaltyActive = false;
static uint8_t*         g_execPage = nullptr;
static PFN_FillShopInv  g_origFillShopInv = nullptr;

static uint8_t          g_savedShopPickDisp[4] = {0};
static uint8_t          g_savedShopCreateDisp[4] = {0};
static uint8_t          g_savedFillShopBytes[6] = {0};
static uint8_t          g_savedLearnBookDisp[4] = {0};
static uint8_t          g_savedLearnScrollDisp[4] = {0};
static uint8_t          g_savedCastSpellDisp[4] = {0};

static uint32_t         g_fallbackRng = 0x13579BDFu;
static uint32_t         g_totalPurgedShopItems = 0;

static bool IsForbiddenSchool(uint32_t schoolIdx) {
    // 4 = Heretical, 5 = Pagan, 6 = Infernal
    return (schoolIdx >= 4u && schoolIdx <= 6u);
}

static bool IsForbiddenSkillId(uint32_t skillId) {
    // 0x4A = Heretical, 0x4B = Pagan, 0x4C = Infernal
    return (skillId >= 0x4Au && skillId <= 0x4Cu);
}

static const wchar_t* ForbiddenSchoolNameW(uint32_t schoolIdx) {
    switch (schoolIdx) {
        case 4u: return L"Heretical";
        case 5u: return L"Pagan";
        case 6u: return L"Infernal";
        default: return L"Forbidden";
    }
}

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

static uint32_t NextFallbackRand() {
    g_fallbackRng = g_fallbackRng * 1664525u + 1013904223u;
    return (g_fallbackRng >> 16) & 0x7FFFu;
}

static bool GetSpellSchoolSEH(uint32_t spellId, uint32_t* outSchool) {
    if (spellId >= SPELL_COUNT || !outSchool) return false;
    __try {
        *outSchool = *reinterpret_cast<const uint8_t*>(ADDR_SPELL_TABLE + spellId * SPELL_ENTRY_STRIDE);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsBookTemplateForbiddenSEH(const void* pItemMgrVoid, uint32_t itemId) {
    __try {
        if (!pItemMgrVoid) return false;
        const BYTE* pItemMgr = reinterpret_cast<const BYTE*>(pItemMgrVoid);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(pItemMgr + 0xA4);
        if (itemId >= itemCount) return false;

        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(pItemMgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(pItemMgr + 0xA0);
        if (!pDataBuf || !pOffsets) return false;

        const BYTE* pDef = pDataBuf + pOffsets[itemId];
        const uint32_t itemType = *reinterpret_cast<const uint32_t*>(pDef);
        if (itemType != ITEM_TYPE_MAGIC_BOOK) return false;

        const uint32_t schoolIdx = pDef[0xA5];
        return IsForbiddenSchool(schoolIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsItemInstanceForbiddenMagicSEH(const void* pItemMgrVoid, const uint8_t* pItem) {
    __try {
        if (!pItemMgrVoid || !pItem) return false;
        const int32_t itemIdSigned = *reinterpret_cast<const int32_t*>(pItem);
        if (itemIdSigned < 0) return false;
        const uint32_t itemId = static_cast<uint32_t>(itemIdSigned);

        const BYTE* pItemMgr = reinterpret_cast<const BYTE*>(pItemMgrVoid);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(pItemMgr + 0xA4);
        if (itemId >= itemCount) return false;

        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(pItemMgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(pItemMgr + 0xA0);
        if (!pDataBuf || !pOffsets) return false;

        const BYTE* pDef = pDataBuf + pOffsets[itemId];
        const uint32_t itemType = *reinterpret_cast<const uint32_t*>(pDef);

        if (itemType == ITEM_TYPE_MAGIC_BOOK) {
            return IsForbiddenSchool(pDef[0xA5]);
        }
        if (itemType == ITEM_TYPE_MAGIC_SCROLL) {
            if (pItem[0x0D] == 0xFDu) {
                const uint32_t spellId = *reinterpret_cast<const uint32_t*>(pItem + 0x0E);
                uint32_t school = 0;
                if (GetSpellSchoolSEH(spellId, &school) && IsForbiddenSchool(school)) {
                    return true;
                }
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Hook #1: Filter Magic Books (type 0x0F) & delegate level-scaled base gear picks (0/1/2)
static uint32_t __fastcall HookedShopPickRandomItem(void* pItemMgr, void* unusedEdx, int itemType) {
    if (g_config.betterShopScaling && (itemType == 0 || itemType == 1 || itemType == 2)) {
        const uint32_t scaledId = ShopOverhaulTryPickScaledBaseItem(pItemMgr, itemType);
        if (scaledId != 0xFFFFFFFFu) {
            return scaledId;
        }
    }

    auto fnPick = reinterpret_cast<PFN_PickRandomItem>(ADDR_PICK_RANDOM_ITEM);
    uint32_t itemId = fnPick(pItemMgr, unusedEdx, itemType);

    if (!g_config.removeForbiddenMagicFromShops ||
        itemType != static_cast<int>(ITEM_TYPE_MAGIC_BOOK) ||
        itemId == 0xFFFFFFFFu) {
        return itemId;
    }

    if (!IsBookTemplateForbiddenSEH(pItemMgr, itemId)) {
        return itemId;
    }

    // Re-roll up to 32 times for an allowed Magic Book (schools 0..3)
    for (int attempt = 0; attempt < 32; ++attempt) {
        uint32_t cand = fnPick(pItemMgr, unusedEdx, itemType);
        if (cand != 0xFFFFFFFFu && !IsBookTemplateForbiddenSEH(pItemMgr, cand)) {
            return cand;
        }
    }

    // Deterministic fallback: pick uniformly among allowed non-unique Magic Books
    __try {
        const BYTE* mgr = reinterpret_cast<const BYTE*>(pItemMgr);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(mgr + 0xA4);
        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(mgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(mgr + 0xA0);
        uint32_t allowed[16];
        uint32_t nAllowed = 0;
        for (uint32_t id = 0; id < itemCount && nAllowed < 16; ++id) {
            const BYTE* pDef = pDataBuf + pOffsets[id];
            const uint32_t tp = *reinterpret_cast<const uint32_t*>(pDef);
            const uint32_t fl = *reinterpret_cast<const uint32_t*>(pDef + 0x9A);
            if (tp == ITEM_TYPE_MAGIC_BOOK && (fl & 2u) == 0 && !IsForbiddenSchool(pDef[0xA5])) {
                allowed[nAllowed++] = id;
            }
        }
        if (nAllowed > 0) {
            return allowed[NextFallbackRand() % nAllowed];
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0xFFFFFFFFu;
}

// Hook #2: Filter Magic Scrolls (type 0x10) during random shop item creation (FUN_00469e40 -> FUN_0052fef0)
static uint32_t __fastcall HookedShopCreateItemInst(
    void* pItemMgr, void* unusedEdx, uint32_t* pOutItem, uint32_t itemId, uint32_t flags) {
    auto fnCreate = reinterpret_cast<PFN_CreateItemInst>(ADDR_CREATE_ITEM_INST);
    uint32_t res = fnCreate(pItemMgr, unusedEdx, pOutItem, itemId, flags);

    if ((res & 0xFFu) == 0 || !g_config.removeForbiddenMagicFromShops || !pOutItem) {
        return res;
    }

    uint8_t* pItemBytes = reinterpret_cast<uint8_t*>(pOutItem);
    if (!IsItemInstanceForbiddenMagicSEH(pItemMgr, pItemBytes)) {
        return res;
    }

    // Re-roll up to 32 times so scroll weights stay native across allowed schools 0..3
    for (int attempt = 0; attempt < 32; ++attempt) {
        uint32_t r2 = fnCreate(pItemMgr, unusedEdx, pOutItem, itemId, flags);
        if ((r2 & 0xFFu) != 0 && !IsItemInstanceForbiddenMagicSEH(pItemMgr, pItemBytes)) {
            return r2;
        }
    }

    // Fallback for scrolls: assign a random spell from the 4 allowed Church/Inquisition schools
    __try {
        if (pItemBytes[0x0D] == 0xFDu) {
            const uint32_t spellId = kAllowedSpellIds[NextFallbackRand() % 40u];
            *reinterpret_cast<uint32_t*>(pItemBytes + 0x0E) = spellId;
            return res;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return res & 0xFFFFFF00u;
}

// Hook #3: Purge any pre-existing forbidden books/scrolls from a vendor's shop inventory (including old saves!)
static void PurgeForbiddenItemsFromVendorSEH(int mapIdx, int charIdx) {
    __try {
        if (mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0x10 || charIdx >= 0xD8) return;

        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return;
        const BYTE* pGame = *reinterpret_cast<const BYTE* const*>(pRoot);
        const void* pItemMgr = *reinterpret_cast<const void* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pGame || !pItemMgr) return;

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return;
        BYTE* pChar = *reinterpret_cast<BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return;

        // Only purge actual merchants (CharType+0xEDB != 0)
        const BYTE* pCharType = *reinterpret_cast<const BYTE* const*>(pChar + 4);
        if (!pCharType || pCharType[0xEDB] == 0) return;

        const uint32_t count = *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
        if (count == 0 || count > 512) return;

        auto fnVecRemoveAt = reinterpret_cast<PFN_VecRemoveAt>(ADDR_VEC_REMOVE_AT);
        uint32_t purged = 0;

        for (int i = static_cast<int>(count) - 1; i >= 0; --i) {
            const uint32_t curCount = *reinterpret_cast<const uint32_t*>(pChar + 0x9C0);
            const BYTE* pItems = *reinterpret_cast<const BYTE* const*>(pChar + 0x9BC);
            if (!pItems || static_cast<uint32_t>(i) >= curCount) continue;

            const uint8_t* pEntry = pItems + static_cast<size_t>(i) * 0x30u;
            if (IsItemInstanceForbiddenMagicSEH(pItemMgr, pEntry)) {
                fnVecRemoveAt(pChar + 0x9B0, nullptr, static_cast<uint32_t>(i), 1);
                ++purged;
            }
        }

        if (purged > 0) {
            g_totalPurgedShopItems += purged;
            LogInfo("[MagicLore] Purged %u forbidden book(s)/scroll(s) from merchant (map=%d, charIdx=%d, totalPurged=%u).",
                    purged, mapIdx, charIdx, g_totalPurgedShopItems);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static uint32_t __fastcall HookedFillShopInventory(void* thisPtr, void* unusedEdx, int mapIdx, int charIdx) {
    if (g_config.removeForbiddenMagicFromShops) {
        PurgeForbiddenItemsFromVendorSEH(mapIdx, charIdx);
    }
    return g_origFillShopInv(thisPtr, unusedEdx, mapIdx, charIdx);
}

void MagicLorePurgeVendorShop(int mapIdx, int charIdx) {
    if (g_config.removeForbiddenMagicFromShops) {
        PurgeForbiddenItemsFromVendorSEH(mapIdx, charIdx);
    }
}

// Shared helper for Alignment corruption on forbidden magic learning/casting
static void ApplyForbiddenAlignmentPenaltySEH(void* pCharVoid, uint32_t schoolIdx, int penalty, const wchar_t* actionVerb) {
    if (!g_config.forbiddenMagicAlignmentPenalty || penalty <= 0 || !pCharVoid) return;
    if (!IsForbiddenSchool(schoolIdx)) return;

    __try {
        BYTE* pChar = reinterpret_cast<BYTE*>(pCharVoid);
        const uint32_t partySlot = *reinterpret_cast<const uint32_t*>(pChar + 0x10);
        // Only apply to player-controlled hero (partySlot < 0x10)
        if (partySlot >= 0x10u) return;

        int16_t* pAlign = reinterpret_cast<int16_t*>(pChar + 0x118);
        const int oldAlign = static_cast<int>(*pAlign);
        int newAlign = oldAlign - penalty;
        if (newAlign < ALIGNMENT_MIN) newAlign = ALIGNMENT_MIN;
        if (newAlign > ALIGNMENT_MAX) newAlign = ALIGNMENT_MAX;

        if (newAlign == oldAlign) return;

        *pAlign = static_cast<int16_t>(newAlign);

        // Notify engine UI dirty bitmask so Character Sheet reflects alignment update
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (pRoot && *pRoot) {
            BYTE* pGame = *reinterpret_cast<BYTE* const*>(pRoot);
            uint32_t* pUiFlags = reinterpret_cast<uint32_t*>(pGame + 0x138 + partySlot * 0x1230);
            *pUiFlags |= 0x10u;

            // Print concise English notification into the in-game console log (warning orange color=1)
            void* pMsgMgr = *reinterpret_cast<void* const*>(reinterpret_cast<BYTE*>(pRoot) + 0x0C);
            if (pMsgMgr) {
                wchar_t msg[160] = {0};
                _snwprintf_s(msg, 160, _TRUNCATE,
                             L"%s %s Magic darkens your soul (Alignment %d -> %d).",
                             actionVerb, ForbiddenSchoolNameW(schoolIdx), oldAlign, newAlign);
                auto fnPrintW = reinterpret_cast<PFN_ConsolePrintW>(ADDR_CONSOLE_PRINT_W);
                fnPrintW(pMsgMgr, nullptr, partySlot, 1u, msg);
            }
        }

        LogInfo("[MagicLore] Alignment penalty (%ls %ls Magic): %d -> %d (delta=-%d).",
                actionVerb, ForbiddenSchoolNameW(schoolIdx), oldAlign, newAlign, oldAlign - newAlign);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Hook #4: Learning a Magic Book (type 0x0F) via FUN_0047c160 -> CALL FUN_00486450
static void __fastcall HookedLearnMagicBook(void* pChar, void* unusedEdx, uint32_t skillId, int delta) {
    auto fnAddSkill = reinterpret_cast<PFN_AddSkillPoints>(ADDR_ADD_SKILL_POINTS);
    fnAddSkill(pChar, unusedEdx, skillId, delta);

    if (delta > 0 && IsForbiddenSkillId(skillId)) {
        const uint32_t schoolIdx = skillId - 0x46u;
        ApplyForbiddenAlignmentPenaltySEH(
            pChar, schoolIdx, static_cast<int>(g_config.forbiddenBookAlignmentPenalty), L"Learning");
    }
}

// Hook #5 callback: Learning a Spell Scroll (type 0x10) via FUN_0047c160 -> stub -> OnScrollLearned
static void __stdcall OnScrollLearned(void* pChar, uint32_t spellId) {
    uint32_t schoolIdx = 0;
    if (GetSpellSchoolSEH(spellId, &schoolIdx) && IsForbiddenSchool(schoolIdx)) {
        ApplyForbiddenAlignmentPenaltySEH(
            pChar, schoolIdx, static_cast<int>(g_config.forbiddenScrollAlignmentPenalty), L"Studying");
    }
}

// Hook #6: Casting a validated spell via FUN_004636a0 -> CALL FUN_004853a0(skillId, 0, 1)
static uint32_t __fastcall HookedCastSpellGetSkill(
    void* pChar, void* unusedEdx, uint32_t skillId, uint32_t* pOutBase, uint32_t flags) {
    auto fnGetStat = reinterpret_cast<PFN_GetStat>(ADDR_GET_STAT);
    const uint32_t res = fnGetStat(pChar, unusedEdx, skillId, pOutBase, flags);

    if (IsForbiddenSkillId(skillId)) {
        const uint32_t schoolIdx = skillId - 0x46u;
        ApplyForbiddenAlignmentPenaltySEH(
            pChar, schoolIdx, static_cast<int>(g_config.forbiddenCastAlignmentPenalty), L"Casting");
    }
    return res;
}

void MagicLoreInit() {
    if (g_magicLoreInit) return;
    g_magicLoreInit = true;

    if (!g_config.removeForbiddenMagicFromShops && !g_config.forbiddenMagicAlignmentPenalty && !g_config.betterShopScaling) {
        LogInfo("[MagicLore] Disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[MagicLore] Failed to allocate executable page.");
        return;
    }

    // --- Part A: Shop Filter & Scaled Base Pick (Hooks #1, #2, #3) ---
    if (g_config.removeForbiddenMagicFromShops || g_config.betterShopScaling) {
        const bool sig1 = VerifySignatureSEH(ADDR_SHOP_PICK_SIG, kSigShopPick, sizeof(kSigShopPick));
        const bool sig2 = VerifySignatureSEH(ADDR_SHOP_CREATE_SIG, kSigShopCreate, sizeof(kSigShopCreate));
        const bool sig3 = VerifySignatureSEH(ADDR_FILL_SHOP_INV, kSigFillShop, sizeof(kSigFillShop));
        if (sig1 && sig2 && sig3) {
            // Build 11-byte trampoline for FUN_0046a440 (6-byte prologue + JMP 0x0046A446)
            uint8_t* trampFill = g_execPage;
            memcpy(g_savedFillShopBytes, reinterpret_cast<const void*>(ADDR_FILL_SHOP_INV), 6);
            memcpy(trampFill, g_savedFillShopBytes, 6);
            trampFill[6] = 0xE9;
            int32_t relBack = static_cast<int32_t>(
                (ADDR_FILL_SHOP_INV + 6) - (reinterpret_cast<uintptr_t>(trampFill + 6) + 5));
            memcpy(trampFill + 7, &relBack, 4);
            g_origFillShopInv = reinterpret_cast<PFN_FillShopInv>(trampFill);

            bool ok1 = PatchRel32Call(ADDR_SHOP_PICK_CALL, reinterpret_cast<uintptr_t>(&HookedShopPickRandomItem), g_savedShopPickDisp);
            bool ok2 = PatchRel32Call(ADDR_SHOP_CREATE_CALL, reinterpret_cast<uintptr_t>(&HookedShopCreateItemInst), g_savedShopCreateDisp);
            bool ok3 = false;
            if (ok1 && ok2) {
                DWORD oldProt = 0;
                if (VirtualProtect(reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    uint8_t* pEntry = reinterpret_cast<uint8_t*>(ADDR_FILL_SHOP_INV);
                    pEntry[0] = 0xE9;
                    int32_t relHook = static_cast<int32_t>(
                        reinterpret_cast<uintptr_t>(&HookedFillShopInventory) - (ADDR_FILL_SHOP_INV + 5));
                    memcpy(pEntry + 1, &relHook, 4);
                    pEntry[5] = 0x90;
                    VirtualProtect(reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6, oldProt, &oldProt);
                    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6);
                    ok3 = true;
                }
            }

            if (ok1 && ok2 && ok3) {
                g_shopFilterActive = true;
                LogInfo("[MagicLore] Shop filter active! Heretical, Pagan, and Infernal books & scrolls removed from all vendors (loot-only).");
            } else {
                if (ok1) RestoreRel32Call(ADDR_SHOP_PICK_CALL, g_savedShopPickDisp);
                if (ok2) RestoreRel32Call(ADDR_SHOP_CREATE_CALL, g_savedShopCreateDisp);
                LogError("[MagicLore] Failed to apply one or more shop filter hooks (ok=%d,%d,%d).", ok1, ok2, ok3);
            }
        } else {
            LogWarn("[MagicLore] Shop filter signature mismatch (sig=%d,%d,%d) - skipping shop filter.", sig1, sig2, sig3);
        }
    }

    // --- Part B: Alignment Corruption on Forbidden Magic (Hooks #4, #5, #6) ---
    if (g_config.forbiddenMagicAlignmentPenalty) {
        const bool sig4 = VerifySignatureSEH(ADDR_LEARN_BOOK_SIG, kSigLearnBook, sizeof(kSigLearnBook));
        const bool sig5 = VerifySignatureSEH(ADDR_LEARN_SCROLL_SIG, kSigLearnScroll, sizeof(kSigLearnScroll));
        const bool sig6 = VerifySignatureSEH(ADDR_CAST_SPELL_SIG, kSigCastSpell, sizeof(kSigCastSpell));
        if (sig4 && sig5 && sig6) {
            // Build Scroll-Learned stub at g_execPage + 64 (replaces __cdecl CALL 0x0047cc20 at 0x0047C6C7).
            // At stub entry: [esp+0]=retAddr, [esp+4..+16]=4 cdecl args to FUN_0047cc20, EBP=FUN_0047c160 frame.
            uint8_t* stubScroll = g_execPage + 64;
            size_t k = 0;
            // Forward the 4 cdecl args to FUN_0047cc20:
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0x74; stubScroll[k++] = 0x24; stubScroll[k++] = 0x10; // push [esp+10h]
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0x74; stubScroll[k++] = 0x24; stubScroll[k++] = 0x10; // push [esp+10h]
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0x74; stubScroll[k++] = 0x24; stubScroll[k++] = 0x10; // push [esp+10h]
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0x74; stubScroll[k++] = 0x24; stubScroll[k++] = 0x10; // push [esp+10h]
            stubScroll[k++] = 0xE8;                                                                         // call FUN_0047cc20
            int32_t relPrint = static_cast<int32_t>(
                ADDR_CONSOLE_PRINT_ID - (reinterpret_cast<uintptr_t>(stubScroll + k - 1) + 5));
            memcpy(stubScroll + k, &relPrint, 4);
            k += 4;
            stubScroll[k++] = 0x83; stubScroll[k++] = 0xC4; stubScroll[k++] = 0x10;                         // add esp, 10h
            // Now call OnScrollLearned(pChar=[ebp+8], spellId=[ebp-0x412]) (__stdcall):
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0xB5;                                                 // push [ebp-412h] (spellId)
            stubScroll[k++] = 0xEE; stubScroll[k++] = 0xFB; stubScroll[k++] = 0xFF; stubScroll[k++] = 0xFF;
            stubScroll[k++] = 0xFF; stubScroll[k++] = 0x75; stubScroll[k++] = 0x08;                         // push [ebp+8] (pChar)
            stubScroll[k++] = 0xE8;                                                                         // call OnScrollLearned
            int32_t relScroll = static_cast<int32_t>(
                reinterpret_cast<uintptr_t>(&OnScrollLearned) - (reinterpret_cast<uintptr_t>(stubScroll + k - 1) + 5));
            memcpy(stubScroll + k, &relScroll, 4);
            k += 4;
            stubScroll[k++] = 0xC3;                                                                         // ret

            bool ok4 = PatchRel32Call(ADDR_LEARN_BOOK_CALL, reinterpret_cast<uintptr_t>(&HookedLearnMagicBook), g_savedLearnBookDisp);
            bool ok5 = PatchRel32Call(ADDR_LEARN_SCROLL_CALL, reinterpret_cast<uintptr_t>(stubScroll), g_savedLearnScrollDisp);
            bool ok6 = PatchRel32Call(ADDR_CAST_SPELL_CALL, reinterpret_cast<uintptr_t>(&HookedCastSpellGetSkill), g_savedCastSpellDisp);

            if (ok4 && ok5 && ok6) {
                g_alignPenaltyActive = true;
                LogInfo("[MagicLore] Alignment penalty active! Forbidden magic lowers Alignment (Book=-%u, Scroll=-%u, Cast=-%u).",
                        g_config.forbiddenBookAlignmentPenalty,
                        g_config.forbiddenScrollAlignmentPenalty,
                        g_config.forbiddenCastAlignmentPenalty);
            } else {
                if (ok4) RestoreRel32Call(ADDR_LEARN_BOOK_CALL, g_savedLearnBookDisp);
                if (ok5) RestoreRel32Call(ADDR_LEARN_SCROLL_CALL, g_savedLearnScrollDisp);
                if (ok6) RestoreRel32Call(ADDR_CAST_SPELL_CALL, g_savedCastSpellDisp);
                LogError("[MagicLore] Failed to apply alignment penalty hooks (ok=%d,%d,%d).", ok4, ok5, ok6);
            }
        } else {
            LogWarn("[MagicLore] Alignment penalty signature mismatch (sig=%d,%d,%d) - skipping.", sig4, sig5, sig6);
        }
    }

    FlushInstructionCache(GetCurrentProcess(), g_execPage, 256);
    if (!g_shopFilterActive && !g_alignPenaltyActive) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
}

void MagicLoreShutdown() {
    if (!g_magicLoreInit) return;
    if (g_shopFilterActive) {
        RestoreRel32Call(ADDR_SHOP_PICK_CALL, g_savedShopPickDisp);
        RestoreRel32Call(ADDR_SHOP_CREATE_CALL, g_savedShopCreateDisp);
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), g_savedFillShopBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_FILL_SHOP_INV), 6);
        }
        g_shopFilterActive = false;
    }
    if (g_alignPenaltyActive) {
        RestoreRel32Call(ADDR_LEARN_BOOK_CALL, g_savedLearnBookDisp);
        RestoreRel32Call(ADDR_LEARN_SCROLL_CALL, g_savedLearnScrollDisp);
        RestoreRel32Call(ADDR_CAST_SPELL_CALL, g_savedCastSpellDisp);
        g_alignPenaltyActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    g_magicLoreInit = false;
}

bool MagicLoreIsShopFilterActive() {
    return g_shopFilterActive;
}

bool MagicLoreIsAlignmentPenaltyActive() {
    return g_alignPenaltyActive;
}
