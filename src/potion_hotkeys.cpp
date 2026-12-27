#include "potion_hotkeys.h"
#include <cstring>

#ifndef POTION_HOTKEYS_UNIT_TEST
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#endif

static constexpr int8_t POTION_EFFECT_HEALTH  = static_cast<int8_t>(0xF5); // -11
static constexpr int8_t POTION_EFFECT_MANA    = static_cast<int8_t>(0xF6); // -10
static constexpr int8_t POTION_EFFECT_STAMINA = static_cast<int8_t>(0xF7); // -9

static constexpr uint8_t kBlockedNumpadDiks[9] = {
    0x47u, 0x48u, 0x49u, // DIK_NUMPAD7, DIK_NUMPAD8, DIK_NUMPAD9
    0x4Bu, 0x4Cu, 0x4Du, // DIK_NUMPAD4, DIK_NUMPAD5, DIK_NUMPAD6
    0x4Fu, 0x50u, 0x51u  // DIK_NUMPAD1, DIK_NUMPAD2, DIK_NUMPAD3
};

int8_t PotionHotkeysEffectCode(PotionHotkeyKind kind) {
    switch (kind) {
        case PotionHotkeyKind::Health:  return POTION_EFFECT_HEALTH;
        case PotionHotkeyKind::Stamina: return POTION_EFFECT_STAMINA;
        case PotionHotkeyKind::Mana:    return POTION_EFFECT_MANA;
        default:                        return 0;
    }
}

uint32_t PotionHotkeysCurrentStatId(PotionHotkeyKind kind) {
    switch (kind) {
        case PotionHotkeyKind::Health:  return 5u;
        case PotionHotkeyKind::Stamina: return 6u;
        case PotionHotkeyKind::Mana:    return 7u;
        default:                        return 5u;
    }
}

uint32_t PotionHotkeysMaxStatId(PotionHotkeyKind kind) {
    switch (kind) {
        case PotionHotkeyKind::Health:  return 0x0Eu; // 14
        case PotionHotkeyKind::Stamina: return 0x0Fu; // 15
        case PotionHotkeyKind::Mana:    return 0x10u; // 16
        default:                        return 0x0Eu;
    }
}

bool PotionHotkeysIsResourceFull(int32_t currentVal, int32_t maxVal) {
    return (maxVal > 0) && (currentVal >= maxVal);
}

bool PotionHotkeysIsBlockedNumpadDik(uint8_t dikCode) {
    for (uint8_t code : kBlockedNumpadDiks) {
        if (code == dikCode) return true;
    }
    return false;
}

bool PotionHotkeysDetectPureResource(
    const uint8_t itemBytes[0x26],
    PotionHotkeyKind* outKind) {
    if (!itemBytes) return false;
    int32_t itemId = -1;
    memcpy(&itemId, itemBytes, sizeof(itemId));
    if (itemId < 0) return false;

    const int8_t eff0 = static_cast<int8_t>(itemBytes[0x0D]);
    const int8_t eff1 = static_cast<int8_t>(itemBytes[0x12]);
    if (eff0 == -1 || eff1 != -1) return false; // Must have exactly 1 effect (pure potion)

    PotionHotkeyKind detected = PotionHotkeyKind::Health;
    if (eff0 == POTION_EFFECT_HEALTH) {
        detected = PotionHotkeyKind::Health;
    } else if (eff0 == POTION_EFFECT_STAMINA) {
        detected = PotionHotkeyKind::Stamina;
    } else if (eff0 == POTION_EFFECT_MANA) {
        detected = PotionHotkeyKind::Mana;
    } else {
        return false;
    }

    if (outKind) *outKind = detected;
    return true;
}

bool PotionHotkeysAnalyzeInstance(
    const uint8_t itemBytes[0x26],
    PotionHotkeyKind kind,
    bool* outIsPure,
    uint32_t* outQuality) {
    if (!itemBytes) return false;
    int32_t itemId = -1;
    memcpy(&itemId, itemBytes, sizeof(itemId));
    if (itemId < 0) return false;

    const int8_t wanted = PotionHotkeysEffectCode(kind);
    bool hasWanted = false;
    uint32_t effectCount = 0;
    uint32_t wantedQuality = 0;

    for (uint32_t i = 0; i < 5u; ++i) {
        const int8_t eff = static_cast<int8_t>(itemBytes[0x0D + i * 5u]);
        if (eff == -1) break;
        ++effectCount;
        if (eff == wanted) {
            hasWanted = true;
            uint32_t q = 0;
            memcpy(&q, itemBytes + 0x0E + i * 5u, sizeof(q));
            if (q > wantedQuality) wantedQuality = q;
        }
    }

    if (!hasWanted || effectCount == 0u) return false;
    if (outIsPure)  *outIsPure  = (effectCount == 1u);
    if (outQuality) *outQuality = (wantedQuality > 0u) ? wantedQuality : 1u;
    return true;
}

static int CandidateTier(const PotionCandidate& c) {
    if (c.isPure && c.inQuickbar)  return 4;
    if (c.isPure && !c.inQuickbar) return 3;
    if (!c.isPure && c.inQuickbar) return 2;
    return 1;
}

int PotionHotkeysSelectBest(
    const PotionCandidate* candidates,
    uint32_t count,
    bool preferStrongest) {
    if (!candidates || count == 0u) return -1;

    int bestIdx = 0;
    int bestTier = CandidateTier(candidates[0]);

    for (uint32_t i = 1u; i < count; ++i) {
        const PotionCandidate& cur = candidates[i];
        const PotionCandidate& best = candidates[bestIdx];
        const int curTier = CandidateTier(cur);

        if (curTier > bestTier) {
            bestIdx = static_cast<int>(i);
            bestTier = curTier;
            continue;
        }
        if (curTier < bestTier) continue;

        if (cur.inQuickbar) {
            // Respect player's left-to-right Quickbar ordering
            if (cur.slotY < best.slotY) {
                bestIdx = static_cast<int>(i);
            }
        } else {
            if (preferStrongest) {
                if (cur.quality > best.quality) {
                    bestIdx = static_cast<int>(i);
                }
            } else {
                if (cur.quality < best.quality) {
                    bestIdx = static_cast<int>(i);
                }
            }
        }
    }
    return bestIdx;
}

#ifndef POTION_HOTKEYS_UNIT_TEST

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR            = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_GET_ACTIVE_HERO     = 0x00444570u; // FUN_00444570 (__thiscall, 0 args)
static constexpr uintptr_t ADDR_DRINK_POTION        = 0x00466CC0u; // FUN_00466cc0 (__thiscall, RET 0x0C)
static constexpr uintptr_t ADDR_USE_ITEM            = 0x0047C160u; // FUN_0047c160 (__thiscall, RET 0x1C)
static constexpr uintptr_t ADDR_CONSOLE_PRINT_W     = 0x0047CA50u; // FUN_0047ca50 (__thiscall, 3 args)
static constexpr uintptr_t ADDR_GET_CHAR_STAT       = 0x004853A0u; // FUN_004853a0 (__thiscall, 3 args)
static constexpr uintptr_t ADDR_PROCESS_DI_KEYS     = 0x0050B570u; // FUN_0050b570 (__thiscall, 0 args)

static constexpr uint32_t  ITEM_TYPE_POTION         = 3u;
static constexpr DWORD     HOTKEY_COOLDOWN_MS       = 200u;

// Exact prologue signatures verified in Ghidra
static const uint8_t kSigProcessDIKeys[16] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C,
    0x89, 0x4D, 0xE4, 0x8D, 0x45, 0xEC, 0x50, 0x8B, 0x4D, 0xE4
};
static const uint8_t kSigDrinkPotion[16] = {
    0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xD0, 0x0C, 0x00, 0x00,
    0xA1, 0x24, 0xDC, 0x6E, 0x00, 0x33, 0xC5
};

using PFN_GetActiveHero  = BYTE*    (__fastcall*)(void* pGame, void* unusedEdx);
using PFN_DrinkPotion    = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, const void* pItem);
using PFN_UseItem        = void     (__fastcall*)(void* pMgr, void* unusedEdx, void* pChar, int32_t slotX, uint32_t slotY, void* pItemOverride, uint32_t targetId, int32_t targetX, int32_t targetY);
using PFN_ConsolePrintW  = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, uint32_t heroIdx, uint32_t colorType, const wchar_t* text);
using PFN_GetCharStat    = int32_t  (__fastcall*)(void* pChar, void* unusedEdx, uint32_t statId, uint32_t a2, uint32_t a3);
using PFN_ProcessDIKeys  = uint32_t (__fastcall*)(void* pInputMgr, void* unusedEdx);

struct SimpleInlineHook {
    uintptr_t addr = 0;
    size_t    len = 0;
    uint8_t   saved[16] = {0};
    bool      active = false;
};

static bool               g_potionHotkeysInit = false;
static bool               g_keyWasDown[3]     = {false, false, false};
static DWORD              g_lastDrinkTick[3]  = {0, 0, 0};
static uint8_t*           g_execPage          = nullptr;
static size_t             g_execOffset        = 0;

static SimpleInlineHook   g_hkProcessDIKeys;
static SimpleInlineHook   g_hkDrinkPotion;
static PFN_ProcessDIKeys  g_origProcessDIKeys = nullptr;
static PFN_DrinkPotion    g_origDrinkPotion   = nullptr;

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool InstallInlineHook(
    SimpleInlineHook& hk, uintptr_t targetAddr, size_t stolenLen, void* hookFn, void** outTrampoline) {
    if (!g_execPage || stolenLen < 5 || stolenLen > sizeof(hk.saved) || g_execOffset + 32 > 4096) {
        return false;
    }
    uint8_t* tramp = g_execPage + g_execOffset;
    g_execOffset += 32;

    memcpy(hk.saved, reinterpret_cast<const void*>(targetAddr), stolenLen);
    memcpy(tramp, hk.saved, stolenLen);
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

    hk.addr = targetAddr;
    hk.len = stolenLen;
    hk.active = true;
    *outTrampoline = tramp;
    return true;
}

static void RemoveInlineHook(SimpleInlineHook& hk) {
    if (!hk.active) return;
    DWORD oldProt = 0;
    if (VirtualProtect(reinterpret_cast<void*>(hk.addr), hk.len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy(reinterpret_cast<void*>(hk.addr), hk.saved, hk.len);
        VirtualProtect(reinterpret_cast<void*>(hk.addr), hk.len, oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(hk.addr), hk.len);
    }
    hk.active = false;
}

static bool IsPotionItemTypeSEH(const BYTE* pItemMgr, int32_t itemIdSigned) {
    if (!pItemMgr || itemIdSigned < 0) return false;
    const uint32_t itemId = static_cast<uint32_t>(itemIdSigned);
    const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(pItemMgr + 0xA4);
    if (itemId >= itemCount) return false;
    const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(pItemMgr + 0x8C);
    const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(pItemMgr + 0xA0);
    if (!pDataBuf || !pOffsets) return false;
    const uint32_t tp = *reinterpret_cast<const uint32_t*>(pDataBuf + pOffsets[itemId]);
    return tp == ITEM_TYPE_POTION;
}

static const wchar_t* MissingPotionMessage(PotionHotkeyKind kind) {
    switch (kind) {
        case PotionHotkeyKind::Health:  return L"No Health potion available.";
        case PotionHotkeyKind::Stamina: return L"No Stamina potion available.";
        case PotionHotkeyKind::Mana:    return L"No Mana potion available.";
        default:                        return L"No potion available.";
    }
}

static const wchar_t* ResourceFullMessage(PotionHotkeyKind kind) {
    switch (kind) {
        case PotionHotkeyKind::Health:  return L"Health is already full.";
        case PotionHotkeyKind::Stamina: return L"Stamina is already full.";
        case PotionHotkeyKind::Mana:    return L"Mana is already full.";
        default:                        return L"Already at full capacity.";
    }
}

static bool IsCharResourceFullSEH(void* pChar, PotionHotkeyKind kind) {
    if (!pChar) return false;
    auto fnGetStat = reinterpret_cast<PFN_GetCharStat>(ADDR_GET_CHAR_STAT);
    const int32_t curVal = fnGetStat(pChar, nullptr, PotionHotkeysCurrentStatId(kind), 0u, 0u);
    const int32_t maxVal = fnGetStat(pChar, nullptr, PotionHotkeysMaxStatId(kind), 0u, 0u);
    return PotionHotkeysIsResourceFull(curVal, maxVal);
}

// ============================================================================
// Hook #1: FUN_0050b570 (ProcessDirectInputKeyboard)
// Clears DIK_NUMPAD1..DIK_NUMPAD9 key state buffers so the engine never moves
// the character with Numpad 1-9 (while keeping Save/Load WM_CHAR typing,
// Numpad +/-/0 camera zoom, and our Numpad 1/2/3 potion hotkeys working).
// ============================================================================
static uint32_t __fastcall HookedProcessDIKeys(void* pInputMgr, void* unusedEdx) {
    if (g_config.disableNumpadMovement && pInputMgr) {
        __try {
            BYTE* base = reinterpret_cast<BYTE*>(pInputMgr);
            for (uint8_t dik : kBlockedNumpadDiks) {
                base[0x698u + dik] = 0u; // current held state
                base[0x798u + dik] = 0u; // just-pressed latch
                base[0x898u + dik] = 0u; // just-released latch
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return g_origProcessDIKeys(pInputMgr, unusedEdx);
}

// ============================================================================
// Hook #2: FUN_00466cc0 (DrinkPotion)
// Prevents wasting pure Health/Stamina/Mana potions when the target party
// member's Health/Stamina/Mana is already at 100% (applies to hotkeys,
// quickbar, inventory right-click, and portrait feeding!).
// ============================================================================
static bool ShouldBlockFullPotionDrinkSEH(
    void* pMgr, int32_t mapIdx, int32_t charIdx, const void* pItemVoid) {
    __try {
        if (!pItemVoid || mapIdx < 0 || mapIdx >= 0x11 || charIdx < 0 || charIdx >= 0xD8) {
            return false;
        }
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        const BYTE* pGame    = *reinterpret_cast<const BYTE* const*>(pRoot);
        const BYTE* pItemMgr = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pGame || !pItemMgr) return false;

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return false;
        BYTE* pChar = *reinterpret_cast<BYTE* const*>(pLevel + 4 + charIdx * 4);
        if (!pChar) return false;

        // Only guard the player and party companions (heroSlot < 16 or ownerSlot < 16)
        const uint32_t charHeroSlot = *reinterpret_cast<const uint32_t*>(pChar + 0x10);
        const uint8_t  ownerSlot    = pChar[0xD1E];
        if (charHeroSlot >= 0x10u && ownerSlot >= 0x10u) {
            return false;
        }

        const uint8_t* itemBytes = reinterpret_cast<const uint8_t*>(pItemVoid);
        const int32_t itemId = *reinterpret_cast<const int32_t*>(itemBytes);
        if (!IsPotionItemTypeSEH(pItemMgr, itemId)) return false;

        PotionHotkeyKind pureKind = PotionHotkeyKind::Health;
        if (!PotionHotkeysDetectPureResource(itemBytes, &pureKind)) {
            return false; // Allow hybrid & buff/resistance/purify potions anytime
        }

        if (!IsCharResourceFullSEH(pChar, pureKind)) {
            return false;
        }

        const uint32_t msgHero = (charHeroSlot < 0x10u) ? charHeroSlot : static_cast<uint32_t>(ownerSlot);
        if (pMgr && msgHero < 0x10u) {
            auto fnPrintW = reinterpret_cast<PFN_ConsolePrintW>(ADDR_CONSOLE_PRINT_W);
            fnPrintW(pMgr, nullptr, msgHero, 1u, ResourceFullMessage(pureKind));
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uint32_t __fastcall HookedDrinkPotion(
    void* pMgr, void* unusedEdx, int32_t mapIdx, int32_t charIdx, const void* pItem) {
    if (g_config.blockPotionWhenFull) {
        if (ShouldBlockFullPotionDrinkSEH(pMgr, mapIdx, charIdx, pItem)) {
            return 0u;
        }
    }
    return g_origDrinkPotion(pMgr, unusedEdx, mapIdx, charIdx, pItem);
}

static void TryDrinkPotionSEH(PotionHotkeyKind kind, bool preferStrongest) {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return;
        BYTE* pGame          = *reinterpret_cast<BYTE* const*>(pRoot);
        void* pMgr           = *reinterpret_cast<void* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x0C);
        const BYTE* pItemMgr = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pGame || !pMgr || !pItemMgr) return;

        // Only active during map gameplay (gameState == 2)
        const int gameState = *reinterpret_cast<const int32_t*>(pGame + 0x58);
        if (gameState != 2) return;

        // Do not fire while a modal UI dialog (Save/Load/Menu/Input box) is open
        const BYTE* pUI = *reinterpret_cast<const BYTE* const*>(pGame + 0xA8);
        if (pUI && pUI[0x8BC] != 0u) return;

        const int heroSlot = *reinterpret_cast<const int32_t*>(pGame);
        if (heroSlot < 0 || heroSlot >= 0x10) return;

        // Match vanilla FUN_004d0900: only drink via hotkey when uiMode == 0 (no shop/dialogue/container open)
        if (pGame[0xDC + static_cast<size_t>(heroSlot) * 0x1230u] != 0u) return;

        auto fnGetHero = reinterpret_cast<PFN_GetActiveHero>(ADDR_GET_ACTIVE_HERO);
        BYTE* pHero = fnGetHero(pGame, nullptr);
        if (!pHero) return;

        // Verify active hero is alive (stat 5 = current HP)
        auto fnGetStat = reinterpret_cast<PFN_GetCharStat>(ADDR_GET_CHAR_STAT);
        if (fnGetStat(pHero, nullptr, 5u, 0u, 0u) <= 0) return;

        // Block hotkey immediately if requested resource is already full (also prevents wasting hybrid potions)
        if (g_config.blockPotionWhenFull && IsCharResourceFullSEH(pHero, kind)) {
            auto fnPrintW = reinterpret_cast<PFN_ConsolePrintW>(ADDR_CONSOLE_PRINT_W);
            fnPrintW(pMgr, nullptr, static_cast<uint32_t>(heroSlot), 1u, ResourceFullMessage(kind));
            return;
        }

        PotionCandidate cands[160];
        uint32_t candCount = 0u;

        // Scan Quickbar slots (0..9, slotX == -3)
        for (uint32_t s = 0u; s < 10u && candCount < 160u; ++s) {
            if (pHero[0x7D0 + s * 0x30u] != 1u) continue;
            const BYTE* itemBytes = pHero + 0x7D8 + s * 0x30u;
            const int32_t itemId = *reinterpret_cast<const int32_t*>(itemBytes);
            if (!IsPotionItemTypeSEH(pItemMgr, itemId)) continue;

            bool isPure = false;
            uint32_t quality = 0u;
            if (PotionHotkeysAnalyzeInstance(itemBytes, kind, &isPure, &quality)) {
                PotionCandidate& c = cands[candCount++];
                c.slotX = -3;
                c.slotY = s;
                c.inQuickbar = true;
                c.isPure = isPure;
                c.quality = quality;
            }
        }

        // Scan Inventory grid (pHero + 0x9BC, count at +0x9C0)
        const uint32_t invCount = *reinterpret_cast<const uint32_t*>(pHero + 0x9C0);
        const BYTE* pInv = *reinterpret_cast<const BYTE* const*>(pHero + 0x9BC);
        if (pInv && invCount > 0u && invCount <= 256u) {
            for (uint32_t i = 0u; i < invCount && candCount < 160u; ++i) {
                const BYTE* entry = pInv + static_cast<size_t>(i) * 0x30u;
                const int32_t itemId = *reinterpret_cast<const int32_t*>(entry);
                if (!IsPotionItemTypeSEH(pItemMgr, itemId)) continue;

                bool isPure = false;
                uint32_t quality = 0u;
                if (PotionHotkeysAnalyzeInstance(entry, kind, &isPure, &quality)) {
                    PotionCandidate& c = cands[candCount++];
                    c.slotX = *reinterpret_cast<const int32_t*>(entry + 0x28);
                    c.slotY = *reinterpret_cast<const uint32_t*>(entry + 0x2C);
                    c.inQuickbar = false;
                    c.isPure = isPure;
                    c.quality = quality;
                }
            }
        }

        const int bestIdx = PotionHotkeysSelectBest(cands, candCount, preferStrongest);
        if (bestIdx < 0) {
            auto fnPrintW = reinterpret_cast<PFN_ConsolePrintW>(ADDR_CONSOLE_PRINT_W);
            fnPrintW(pMgr, nullptr, static_cast<uint32_t>(heroSlot), 1u, MissingPotionMessage(kind));
            return;
        }

        const PotionCandidate& chosen = cands[bestIdx];
        auto fnUseItem = reinterpret_cast<PFN_UseItem>(ADDR_USE_ITEM);
        fnUseItem(pMgr, nullptr, pHero, chosen.slotX, chosen.slotY, nullptr, 0xFFFFFFFFu, -1, -1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void PotionHotkeysInit() {
    if (g_potionHotkeysInit) return;
    g_potionHotkeysInit = true;
    g_keyWasDown[0] = g_keyWasDown[1] = g_keyWasDown[2] = false;
    g_lastDrinkTick[0] = g_lastDrinkTick[1] = g_lastDrinkTick[2] = 0;

    if (!g_config.enablePotionHotkeys && !g_config.disableNumpadMovement && !g_config.blockPotionWhenFull) {
        LogInfo("[PotionHotkeys] Disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    if (g_config.disableNumpadMovement || g_config.blockPotionWhenFull) {
        g_execPage = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        g_execOffset = 0;
    }

    if (g_execPage && g_config.disableNumpadMovement) {
        if (VerifySignatureSEH(ADDR_PROCESS_DI_KEYS, kSigProcessDIKeys, sizeof(kSigProcessDIKeys))) {
            InstallInlineHook(
                g_hkProcessDIKeys, ADDR_PROCESS_DI_KEYS, 6,
                reinterpret_cast<void*>(&HookedProcessDIKeys),
                reinterpret_cast<void**>(&g_origProcessDIKeys));
        } else {
            LogWarn("[PotionHotkeys] ProcessDIKeys signature mismatch at 0x%08X.",
                    static_cast<unsigned>(ADDR_PROCESS_DI_KEYS));
        }
    }

    if (g_execPage && g_config.blockPotionWhenFull) {
        if (VerifySignatureSEH(ADDR_DRINK_POTION, kSigDrinkPotion, sizeof(kSigDrinkPotion))) {
            InstallInlineHook(
                g_hkDrinkPotion, ADDR_DRINK_POTION, 9,
                reinterpret_cast<void*>(&HookedDrinkPotion),
                reinterpret_cast<void**>(&g_origDrinkPotion));
        } else {
            LogWarn("[PotionHotkeys] DrinkPotion signature mismatch at 0x%08X.",
                    static_cast<unsigned>(ADDR_DRINK_POTION));
        }
    }

    LogInfo("[PotionHotkeys] Active! Hotkeys=%d(Health=0x%02X Stamina=0x%02X Mana=0x%02X Strongest=%d) DisableNumpadMove=%d(hook=%d) BlockWhenFull=%d(hook=%d).",
            g_config.enablePotionHotkeys ? 1 : 0,
            g_config.healthPotionKey,
            g_config.staminaPotionKey,
            g_config.manaPotionKey,
            g_config.potionHotkeyPreferStrongest ? 1 : 0,
            g_config.disableNumpadMovement ? 1 : 0,
            g_hkProcessDIKeys.active ? 1 : 0,
            g_config.blockPotionWhenFull ? 1 : 0,
            g_hkDrinkPotion.active ? 1 : 0);
}

void PotionHotkeysShutdown() {
    if (!g_potionHotkeysInit) return;
    RemoveInlineHook(g_hkDrinkPotion);
    RemoveInlineHook(g_hkProcessDIKeys);
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        g_execOffset = 0;
    }
    g_potionHotkeysInit = false;
}

void PotionHotkeysOnPresent(HWND gameHwnd) {
    if (!g_potionHotkeysInit || !g_config.enablePotionHotkeys) return;
    if (!EnginePatchesIsVerifiedInquisitor()) return;

    if (gameHwnd && GetForegroundWindow() != gameHwnd) {
        g_keyWasDown[0] = g_keyWasDown[1] = g_keyWasDown[2] = false;
        return;
    }

    const UINT vks[3] = {
        g_config.healthPotionKey,
        g_config.staminaPotionKey,
        g_config.manaPotionKey
    };
    const PotionHotkeyKind kinds[3] = {
        PotionHotkeyKind::Health,
        PotionHotkeyKind::Stamina,
        PotionHotkeyKind::Mana
    };

    const DWORD now = GetTickCount();
    for (int i = 0; i < 3; ++i) {
        if (vks[i] == 0u) {
            g_keyWasDown[i] = false;
            continue;
        }
        const bool down = (GetAsyncKeyState(static_cast<int>(vks[i])) & 0x8000) != 0;
        if (down && !g_keyWasDown[i] && (now - g_lastDrinkTick[i]) >= HOTKEY_COOLDOWN_MS) {
            g_lastDrinkTick[i] = now;
            TryDrinkPotionSEH(kinds[i], g_config.potionHotkeyPreferStrongest);
        }
        g_keyWasDown[i] = down;
    }
}

#endif // !POTION_HOTKEYS_UNIT_TEST
