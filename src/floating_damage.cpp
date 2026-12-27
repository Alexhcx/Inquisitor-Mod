#include "floating_damage.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstring>
#include <cwchar>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR          = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_APPLY_DAMAGE      = 0x00461BB0u; // FUN_00461bb0 (__thiscall, RET 0x18)
static constexpr uintptr_t ADDR_SPAWN_FLOAT_TEXT  = 0x004EE070u; // FUN_004ee070 (__thiscall, RET 0x10)
static constexpr uintptr_t ADDR_DLG_CLEAR_PART    = 0x005A1EC0u; // FUN_005a1ec0 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_DLG_ADD_TEXT      = 0x005A2400u; // FUN_005a2400 (__thiscall, RET 0x24)
static constexpr uintptr_t ADDR_DLG_SET_COLOR     = 0x005A0630u; // FUN_005a0630 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_FONT_DRAW_TEXT    = 0x00412950u; // FUN_00412950 (__thiscall, RET 0x14)

// Hook sites & resume addresses
static constexpr uintptr_t RVA_COMBAT_HIT_SIG     = 0x0003F7F2u; // CALL 0x00461bb0 @ 0x0043F7F8
static constexpr uintptr_t RVA_AMBUSH_KILL_SIG    = 0x0003F4EBu; // CALL 0x00461bb0 @ 0x0043F4F1
static constexpr uintptr_t RVA_DMG_FLOAT_SIG      = 0x00062AAFu; // CALL 0x004ee070 @ 0x00462AB6
static constexpr uintptr_t RVA_MERGE_START_SIG    = 0x000EE2D7u; // CMP [EBP+0x14], 0 @ 0x004EE2DB
static constexpr uintptr_t RVA_MERGE_ITEM_SIG     = 0x000EE3F0u; // CMP [EBP-0x5640], 0 @ 0x004EE3F0
static constexpr uintptr_t RVA_FLOAT_STYLE_SIG    = 0x000EE7CBu; // CMP [EBP+0x10], 0 @ 0x004EE7CB
static constexpr uintptr_t RVA_DRAW_TEXT_SIG      = 0x001A1A88u; // CALL 0x00412950 @ 0x005A1A95

static constexpr uintptr_t ADDR_MERGE_CONTINUE    = 0x004EE2E5u;
static constexpr uintptr_t ADDR_MERGE_SKIP_TO_NEW = 0x004EE553u;
static constexpr uintptr_t ADDR_MERGE_NEXT_SLOT   = 0x004EE2EEu;
static constexpr uintptr_t ADDR_MERGE_CHECK_OK    = 0x004EE3FEu;
static constexpr uintptr_t ADDR_FLOAT_EXIT        = 0x004EE81Du;

static const BYTE kSigCombatHit[11] = {
    0x8B, 0x8D, 0xC4, 0xFD, 0xFF, 0xFF, // MOV ECX, [EBP - 0x23C]
    0xE8, 0xB3, 0x23, 0x02, 0x00        // CALL 0x00461bb0 (+6)
};

static const BYTE kSigAmbushKill[11] = {
    0x8B, 0x8D, 0xC4, 0xFD, 0xFF, 0xFF, // MOV ECX, [EBP - 0x23C]
    0xE8, 0xBA, 0x26, 0x02, 0x00        // CALL 0x00461bb0 (+6)
};

static const BYTE kSigDmgFloat[12] = {
    0xA1, 0x50, 0xFA, 0x6F, 0x00,       // MOV EAX, [0x006FFA50]
    0x8B, 0x08,                         // MOV ECX, [EAX]
    0xE8, 0xB5, 0xB5, 0x08, 0x00        // CALL 0x004ee070 (+7)
};

static const BYTE kSigMergeStart[14] = {
    0xC6, 0x45, 0xDB, 0x01,             // MOV byte ptr [EBP - 0x25], 1
    0x83, 0x7D, 0x14, 0x00,             // CMP dword ptr [EBP + 0x14], 0 (+4)
    0x0F, 0x85, 0x6E, 0x02, 0x00, 0x00  // JNZ 0x004EE553
};

static const BYTE kSigMergeItem[14] = {
    0x83, 0xBD, 0xC0, 0xA9, 0xFF, 0xFF, 0x00, // CMP dword ptr [EBP - 0x5640], 0
    0x75, 0x05,                               // JNZ 0x004EE3FE
    0xE9, 0xF0, 0xFE, 0xFF, 0xFF              // JMP 0x004EE2EE
};

static const BYTE kSigFloatStyle[16] = {
    0x83, 0x7D, 0x10, 0x00,             // CMP dword ptr [EBP + 0x10], 0
    0x7E, 0x27,                         // JLE 0x004EE7F8
    0x68, 0x11, 0xA3, 0x11, 0xFF,       // PUSH 0xFF11A311
    0x6A, 0x00,                         // PUSH 0
    0x8B, 0x45, 0xE0                    // MOV EAX, [EBP - 0x20]
};

static const BYTE kSigDrawText[18] = {
    0x6A, 0x00,                         // PUSH 0
    0x6A, 0xFF,                         // PUSH -1
    0x51,                               // PUSH ECX
    0x52,                               // PUSH EDX
    0x8D, 0x44, 0x24, 0x44,             // LEA EAX, [ESP + 0x44]
    0x50,                               // PUSH EAX
    0x8B, 0xCD,                         // MOV ECX, EBP
    0xE8, 0xB6, 0x0E, 0xE7, 0xFF        // CALL 0x00412950 (+13)
};

using PFN_ApplyDamage    = void     (__fastcall*)(void* pThis, void* unusedEdx, int mapIdx, int targetIdx, int attackerIdx, int deltaHp, uint32_t dmgType, uint32_t flags);
using PFN_SpawnFloatText = void     (__fastcall*)(void* pGame, void* unusedEdx, int mapIdx, uint32_t targetIdx, int value, const wchar_t* optText);
using PFN_DlgClearPart   = uint8_t  (__fastcall*)(void* pDlg, void* unusedEdx, int idx, int flag);
using PFN_DlgAddText     = uint32_t (__fastcall*)(void* pDlg, void* unusedEdx, const wchar_t* text, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, const wchar_t* fontName, float sx, float sy, int* pRect);
using PFN_DlgSetColor    = uint32_t (__fastcall*)(void* pDlg, void* unusedEdx, int idx, uint32_t colorARGB);
using PFN_FontDrawText   = uint32_t (__fastcall*)(void* pFont, void* unusedEdx, int* pRect, uint32_t colorARGB, const wchar_t* text, int32_t maxLen, int32_t offset);

struct StyledPopupEntry {
    const void* dlgPtr = nullptr; // UIDialogWindow* + 8 (DialogWindow*)
    bool        isCrit = false;
};

static constexpr size_t MAX_STYLED_POPUPS = 48;
static StyledPopupEntry g_styledPopups[MAX_STYLED_POPUPS] = {};
static size_t           g_styledPopupCursor = 0;

// Thread-local (main game thread) context propagated across FUN_0043d680 -> FUN_00461bb0 -> FUN_004ee070
static bool    g_ctxIsCrit = false;
static uint8_t g_ctxDmgType = 0; // 0=Phys, 1=Fire, 2=Frost, 3=Lightning, 4=Poison

static uintptr_t g_exeBase = 0;
static bool      g_active = false;

static BYTE g_savedCombatHit[5]  = {};
static BYTE g_savedAmbushKill[5] = {};
static BYTE g_savedDmgFloat[5]   = {};
static BYTE g_savedMergeStart[10] = {};
static BYTE g_savedMergeItem[7]  = {};
static BYTE g_savedFloatStyle[6] = {};
static BYTE g_savedDrawText[5]   = {};

static bool g_hookedCombatHit  = false;
static bool g_hookedAmbushKill = false;
static bool g_hookedDmgFloat   = false;
static bool g_hookedMergeStart = false;
static bool g_hookedMergeItem  = false;
static bool g_hookedFloatStyle = false;
static bool g_hookedDrawText   = false;

// ============================================================================
// Active Floating Combat Popup Registry
// ============================================================================

static void RegisterStyledPopup(const void* pDlg, bool isCrit) {
    if (!pDlg) return;
    for (size_t i = 0; i < MAX_STYLED_POPUPS; ++i) {
        if (g_styledPopups[i].dlgPtr == pDlg) {
            g_styledPopups[i].isCrit = isCrit;
            return;
        }
    }
    g_styledPopups[g_styledPopupCursor].dlgPtr = pDlg;
    g_styledPopups[g_styledPopupCursor].isCrit = isCrit;
    g_styledPopupCursor = (g_styledPopupCursor + 1) % MAX_STYLED_POPUPS;
}

static bool LookupActiveCombatPopup(const void* pDlg, bool* outIsCrit) {
    if (!pDlg) return false;
    bool found = false;
    bool isCrit = false;
    for (size_t i = 0; i < MAX_STYLED_POPUPS; ++i) {
        if (g_styledPopups[i].dlgPtr == pDlg) {
            found = true;
            isCrit = g_styledPopups[i].isCrit;
            break;
        }
    }
    if (!found) return false;

    // Cross-check against live floating text array (pGame + 0x125B0) so a freed & reallocated
    // DialogWindow at the same address can NEVER inherit combat text outlines!
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        const BYTE* pGame = reinterpret_cast<const BYTE*>(*pRoot);
        if (!pGame) return false;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(pGame + 0x125B4);
        const BYTE* arr = *reinterpret_cast<const BYTE* const*>(pGame + 0x125B0);
        if (!arr || count == 0 || count > 256u) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const BYTE* entry = arr + i * 0x28u;
            if (entry[0] == 5) {
                const BYTE* pWin = *reinterpret_cast<const BYTE* const*>(entry + 0x10);
                if (pWin && (pWin + 8) == pDlg) {
                    if (outIsCrit) *outIsCrit = isCrit;
                    return true;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return false;
}

// ============================================================================
// Color & Style Selection
// ============================================================================

static uint32_t PickFloatingColor(int32_t value, uint32_t targetIdx, bool isCrit, uint8_t dmgType) {
    if (value > 0) {
        // Healing: bright vibrant emerald green (vanilla was dark 0xFF11A311)
        return 0xFF33FF55u;
    }

    const bool hitParty = (targetIdx < 0x10u);

    if (isCrit) {
        // Critical Hit: blazing gold on enemies, vivid crimson-magenta when hero/party is crit!
        return hitParty ? 0xFFFF2468u : 0xFFFFDA24u;
    }

    if (g_config.floatingDamageElementalColors && dmgType >= 1 && dmgType <= 4) {
        switch (dmgType) {
            case 1: return 0xFFFF8822u; // Fire: bright flame orange
            case 2: return 0xFF55E4FFu; // Frost: bright ice cyan
            case 3: return 0xFF99CCFFu; // Lightning: bright electric blue-white
            case 4: return 0xFF99EE22u; // Poison: bright toxic lime
        }
    }

    // Normal physical damage: high-contrast bright red (distinctly stronger than vanilla 0xFFE43333)
    return hitParty ? 0xFFFF2626u : 0xFFFF4A4Au;
}

static void EnsureCenteredBoxSize(BYTE* pWin, int minW, int minH) {
    int* outer = reinterpret_cast<int*>(pWin + 0x18); // [0]=L, [1]=T, [2]=R, [3]=B
    int* inner = reinterpret_cast<int*>(pWin + 0x28); // [0]=L, [1]=T, [2]=R, [3]=B

    const int curW = outer[2] - outer[0];
    const int curH = outer[3] - outer[1];
    if (curW >= minW && curH >= minH) return;

    const int cx = (outer[0] + outer[2]) / 2;
    const int cy = (outer[1] + outer[3]) / 2;
    const int newW = (curW < minW) ? minW : curW;
    const int newH = (curH < minH) ? minH : curH;

    outer[0] = cx - newW / 2;
    outer[2] = outer[0] + newW;
    outer[1] = cy - newH / 2;
    outer[3] = outer[1] + newH;

    inner[0] = outer[0];
    inner[1] = outer[1];
    inner[2] = outer[2];
    inner[3] = outer[3];
}

// ============================================================================
// Hook Handlers
// ============================================================================

static void __fastcall Hook_CombatHitApplyDamage(void* pThis, void* unusedEdx,
                                                 int mapIdx, int targetIdx, int attackerIdx,
                                                 int deltaHp, uint32_t dmgType, uint32_t flags) {
    const bool prevCrit = g_ctxIsCrit;
    // In FUN_0043d680 @ 0x0043F7CF: Normal hit sets flags=4, Critical hit sets flags=0
    g_ctxIsCrit = ((flags & 4u) == 0u);
    auto fnOrig = reinterpret_cast<PFN_ApplyDamage>(ADDR_APPLY_DAMAGE);
    fnOrig(pThis, unusedEdx, mapIdx, targetIdx, attackerIdx, deltaHp, dmgType, flags);
    g_ctxIsCrit = prevCrit;
}

static void __fastcall Hook_AmbushKillApplyDamage(void* pThis, void* unusedEdx,
                                                  int mapIdx, int targetIdx, int attackerIdx,
                                                  int deltaHp, uint32_t dmgType, uint32_t flags) {
    const bool prevCrit = g_ctxIsCrit;
    g_ctxIsCrit = true; // Ambush Rank 4 only triggers on Critical Hit
    auto fnOrig = reinterpret_cast<PFN_ApplyDamage>(ADDR_APPLY_DAMAGE);
    fnOrig(pThis, unusedEdx, mapIdx, targetIdx, attackerIdx, deltaHp, dmgType, flags);
    g_ctxIsCrit = prevCrit;
}

static void __stdcall DispatchDmgFloatWithType(void* pGame, int mapIdx, uint32_t targetIdx,
                                               int value, const wchar_t* optText, uint8_t dmgType) {
    const uint8_t prevType = g_ctxDmgType;
    g_ctxDmgType = dmgType;
    auto fnOrig = reinterpret_cast<PFN_SpawnFloatText>(ADDR_SPAWN_FLOAT_TEXT);
    fnOrig(pGame, nullptr, mapIdx, targetIdx, value, optText);
    g_ctxDmgType = prevType;
}

// Replaces `CALL 0x004EE070` at 0x00462AB6 inside FUN_00461bb0 (where [EBP+0x18] is param_6 = dmgType)
static __declspec(naked) void Detour_DmgFloatCall() {
    __asm {
        // Stack on entry from CALL 0x00462AB6:
        //   [esp + 0x00] = return addr (0x00462ABB)
        //   [esp + 0x04] = mapIdx
        //   [esp + 0x08] = targetIdx
        //   [esp + 0x0C] = value (-param_5)
        //   [esp + 0x10] = optText (0)
        //   ecx = pGame, ebp = FUN_00461bb0 frame ([ebp+0x18] = dmgType)
        movzx eax, byte ptr [ebp + 0x18]
        push eax
        push dword ptr [esp + 0x14] // optText
        push dword ptr [esp + 0x14] // value
        push dword ptr [esp + 0x14] // targetIdx
        push dword ptr [esp + 0x14] // mapIdx
        push ecx                    // pGame
        call DispatchDmgFloatWithType
        ret 0x10
    }
}

static uint32_t __stdcall ShouldSkipMergeLoop(const wchar_t* optText, int32_t value) {
    if (optText != nullptr) return 1u;
    if (value < 0 && g_ctxIsCrit) return 1u; // Never merge a Crit into an existing popup!
    return 0u;
}

static __declspec(naked) void Detour_MergeStart() {
    __asm {
        push dword ptr [ebp + 0x10] // value (param_4)
        push dword ptr [ebp + 0x14] // optText (param_5)
        call ShouldSkipMergeLoop
        test eax, eax
        jnz  skip_merge
        mov  eax, ADDR_MERGE_CONTINUE
        jmp  eax
    skip_merge:
        mov  eax, ADDR_MERGE_SKIP_TO_NEW
        jmp  eax
    }
}

static uint32_t __stdcall ShouldSkipMergingIntoSlot(const void* textPart0) {
    if (!textPart0) return 1u;
    __try {
        const wchar_t* txt = *reinterpret_cast<const wchar_t* const*>(textPart0);
        if (!txt) return 1u;
        // Skip merging normal hits into an active Crit popup ("CRIT! -68" or "-68!")
        if (txt[0] == L'C' || txt[0] == L'!' || txt[0] == L'*') return 1u;
        for (size_t i = 0; i < 16 && txt[i] != L'\0'; ++i) {
            if (txt[i] == L'!') return 1u;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1u;
    }
    return 0u;
}

static __declspec(naked) void Detour_MergeItemCheck() {
    __asm {
        push dword ptr [ebp - 0x5640] // local_5644 (text part 0 pointer)
        call ShouldSkipMergingIntoSlot
        test eax, eax
        jnz  next_slot
        mov  eax, ADDR_MERGE_CHECK_OK
        jmp  eax
    next_slot:
        mov  eax, ADDR_MERGE_NEXT_SLOT
        jmp  eax
    }
}

static void __stdcall StyleFloatingCombatNumber(BYTE* pGame, uint32_t entryIdx, uint32_t targetIdx,
                                                int32_t value, uint32_t isNew) {
    __try {
        if (!pGame) return;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(pGame + 0x125B4);
        BYTE* arr = *reinterpret_cast<BYTE**>(pGame + 0x125B0);
        if (!arr || entryIdx >= count) return;

        BYTE* entry = arr + entryIdx * 0x28u;
        BYTE* pWin  = *reinterpret_cast<BYTE**>(entry + 0x10);
        if (!pWin) return;
        BYTE* pDlg  = pWin + 8;

        const bool isCrit = (value < 0 && g_ctxIsCrit);
        const uint32_t color = PickFloatingColor(value, targetIdx, isCrit, g_ctxDmgType);

        // Read existing displayed text (preserves merged normal hit totals like "-42")
        wchar_t existingBuf[64] = {};
        if (*reinterpret_cast<int*>(pDlg + 0x08) > 0) {
            void** parts = *reinterpret_cast<void***>(pDlg + 0x04);
            if (parts && parts[0]) {
                const wchar_t* curTxt = *reinterpret_cast<const wchar_t* const*>(parts[0]);
                if (curTxt) {
                    wcsncpy_s(existingBuf, 64, curTxt, _TRUNCATE);
                }
            }
        }

        wchar_t finalText[64] = {};
        if (isCrit) {
            if (g_config.floatingDamageShowCritLabel) {
                _snwprintf_s(finalText, 64, _TRUNCATE, L"CRIT! %d", value);
            } else {
                _snwprintf_s(finalText, 64, _TRUNCATE, L"%d!", value);
            }
        } else if (existingBuf[0] != L'\0') {
            wcsncpy_s(finalText, 64, existingBuf, _TRUNCATE);
        } else {
            _snwprintf_s(finalText, 64, _TRUNCATE, L"%+d", value);
        }

        float scale = isCrit ? g_config.floatingDamageCritScale : g_config.floatingDamageNormalScale;
        if (scale < 0.75f) scale = 0.75f;
        if (scale > 3.00f) scale = 3.00f;

        // Extend duration beyond vanilla 1500ms only on newly created popups (avoid stacking on merge)
        const int targetDurMs = static_cast<int>(isCrit ? g_config.floatingDamageCritDurationMs
                                                        : g_config.floatingDamageNormalDurationMs);
        if (isNew && targetDurMs > 1500) {
            int64_t* pExpire = reinterpret_cast<int64_t*>(entry + 0x08);
            *pExpire += static_cast<int64_t>(targetDurMs - 1500);
        }

        // Ensure generous centered box dimensions (especially vertical height!) so scaled text never clips
        const int minW = isCrit ? 300 : 180;
        const int minH = isCrit ? 68  : 46;
        EnsureCenteredBoxSize(pWin, minW, minH);

        // Apply styled text via native DialogWindow methods
        auto fnClear = reinterpret_cast<PFN_DlgClearPart>(ADDR_DLG_CLEAR_PART);
        auto fnAdd   = reinterpret_cast<PFN_DlgAddText>(ADDR_DLG_ADD_TEXT);
        auto fnColor = reinterpret_cast<PFN_DlgSetColor>(ADDR_DLG_SET_COLOR);

        fnClear(pDlg, nullptr, 0, 0);
        fnAdd(pDlg, nullptr, finalText, 2u, 2u, 2u, 2u, nullptr, scale, scale, nullptr);
        fnColor(pDlg, nullptr, 0, color);

        RegisterStyledPopup(pDlg, isCrit);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogError("[FloatingDamage] Exception inside StyleFloatingCombatNumber!");
    }
}

static __declspec(naked) void Detour_FloatStyle() {
    __asm {
        movzx eax, byte ptr [ebp - 0x25] // isNew (local_29)
        push eax
        push dword ptr [ebp + 0x10]      // value (param_4)
        push dword ptr [ebp + 0x0C]      // targetIdx (param_3)
        push dword ptr [ebp - 0x20]      // entryIdx (local_24)
        push dword ptr [ebp - 0x568C]    // pGame (param_1)
        call StyleFloatingCombatNumber
        mov  eax, ADDR_FLOAT_EXIT
        jmp  eax
    }
}

static uint32_t __stdcall DrawTextWithCombatOutline(void* pFont, const void* pDlg,
                                                    int* pRect, uint32_t colorARGB,
                                                    const wchar_t* text, int32_t maxLen, int32_t offset) {
    auto fnDraw = reinterpret_cast<PFN_FontDrawText>(ADDR_FONT_DRAW_TEXT);
    bool isCrit = false;
    if (g_config.floatingDamageDrawOutline && pRect && text && LookupActiveCombatPopup(pDlg, &isCrit)) {
        const uint32_t outlineColor = isCrit ? 0xFF000000u : 0xEE000000u;
        const int normalOffsets[][2] = {
            { -1,  0 }, {  1,  0 }, {  0, -1 }, {  0,  1 }, {  1,  1 }
        };
        const int critOffsets[][2] = {
            { -2,  0 }, {  2,  0 }, {  0, -2 }, {  0,  2 },
            { -1, -1 }, {  1, -1 }, { -1,  1 }, {  1,  1 },
            {  2,  2 }
        };

        const int (*offs)[2] = isCrit ? critOffsets : normalOffsets;
        const size_t count = isCrit ? (sizeof(critOffsets) / sizeof(critOffsets[0]))
                                    : (sizeof(normalOffsets) / sizeof(normalOffsets[0]));

        for (size_t i = 0; i < count; ++i) {
            int shifted[4] = {
                pRect[0] + offs[i][0],
                pRect[1] + offs[i][1],
                pRect[2] + offs[i][0],
                pRect[3] + offs[i][1]
            };
            fnDraw(pFont, nullptr, shifted, outlineColor, text, maxLen, offset);
        }
    }
    return fnDraw(pFont, nullptr, pRect, colorARGB, text, maxLen, offset);
}

// Replaces `CALL 0x00412950` at 0x005A1A95 inside FUN_005a1790 (where ESI = DialogWindow*, ECX = Font*)
static __declspec(naked) void Detour_DrawTextCall() {
    __asm {
        // Stack on entry:
        //   [esp + 0x00] = return addr (0x005A1A9A)
        //   [esp + 0x04] = pRect
        //   [esp + 0x08] = colorARGB
        //   [esp + 0x0C] = text
        //   [esp + 0x10] = maxLen (-1)
        //   [esp + 0x14] = offset (0)
        //   ecx = pFont, esi = pDlg
        push dword ptr [esp + 0x14] // offset
        push dword ptr [esp + 0x14] // maxLen
        push dword ptr [esp + 0x14] // text
        push dword ptr [esp + 0x14] // colorARGB
        push dword ptr [esp + 0x14] // pRect
        push esi                    // pDlg
        push ecx                    // pFont
        call DrawTextWithCombatOutline
        ret 0x14
    }
}

// ============================================================================
// Patching Helpers & Init / Shutdown
// ============================================================================

static bool IsReadableMem(const void* addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    uintptr_t start = reinterpret_cast<uintptr_t>(addr);
    uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (start + len) <= end;
}

static bool PatchBytes(BYTE* addr, const BYTE* data, size_t len) {
    DWORD oldProt = 0;
    if (!VirtualProtect(addr, len, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    memcpy(addr, data, len);
    VirtualProtect(addr, len, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), addr, len);
    return true;
}

static bool VerifySig(uintptr_t rva, const BYTE* expected, size_t len, BYTE** outPtr) {
    BYTE* ptr = reinterpret_cast<BYTE*>(g_exeBase + rva);
    if (!IsReadableMem(ptr, len)) return false;
    if (memcmp(ptr, expected, len) != 0) return false;
    if (outPtr) *outPtr = ptr;
    return true;
}

static bool InstallCallHook(BYTE* callSite, const void* target, BYTE* savedOrig5) {
    memcpy(savedOrig5, callSite, 5);
    BYTE buf[5];
    buf[0] = 0xE8;
    int32_t rel32 = static_cast<int32_t>(reinterpret_cast<intptr_t>(target) - (reinterpret_cast<intptr_t>(callSite) + 5));
    memcpy(buf + 1, &rel32, 4);
    return PatchBytes(callSite, buf, 5);
}

static bool InstallJmpDetour(BYTE* site, size_t len, const void* target, BYTE* savedOrig) {
    if (len < 5 || len > 16) return false;
    memcpy(savedOrig, site, len);
    BYTE buf[16];
    buf[0] = 0xE9;
    int32_t rel32 = static_cast<int32_t>(reinterpret_cast<intptr_t>(target) - (reinterpret_cast<intptr_t>(site) + 5));
    memcpy(buf + 1, &rel32, 4);
    for (size_t i = 5; i < len; ++i) buf[i] = 0x90;
    return PatchBytes(site, buf, len);
}

void FloatingDamageInit() {
    if (!g_config.enhanceFloatingDamage || !EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    g_exeBase = reinterpret_cast<uintptr_t>(hExe);

    BYTE* pCombatHit  = nullptr;
    BYTE* pAmbushKill = nullptr;
    BYTE* pDmgFloat   = nullptr;
    BYTE* pMergeStart = nullptr;
    BYTE* pMergeItem  = nullptr;
    BYTE* pFloatStyle = nullptr;
    BYTE* pDrawText   = nullptr;

    if (!VerifySig(RVA_COMBAT_HIT_SIG,  kSigCombatHit,  sizeof(kSigCombatHit),  &pCombatHit) ||
        !VerifySig(RVA_AMBUSH_KILL_SIG, kSigAmbushKill, sizeof(kSigAmbushKill), &pAmbushKill) ||
        !VerifySig(RVA_DMG_FLOAT_SIG,   kSigDmgFloat,   sizeof(kSigDmgFloat),   &pDmgFloat) ||
        !VerifySig(RVA_MERGE_START_SIG, kSigMergeStart, sizeof(kSigMergeStart), &pMergeStart) ||
        !VerifySig(RVA_MERGE_ITEM_SIG,  kSigMergeItem,  sizeof(kSigMergeItem),  &pMergeItem) ||
        !VerifySig(RVA_FLOAT_STYLE_SIG, kSigFloatStyle, sizeof(kSigFloatStyle), &pFloatStyle) ||
        !VerifySig(RVA_DRAW_TEXT_SIG,   kSigDrawText,   sizeof(kSigDrawText),   &pDrawText)) {
        LogWarn("[FloatingDamage] Signature verification failed - skipping floating combat text overhaul.");
        return;
    }

    g_hookedCombatHit  = InstallCallHook(pCombatHit + 6,  &Hook_CombatHitApplyDamage,  g_savedCombatHit);
    g_hookedAmbushKill = InstallCallHook(pAmbushKill + 6, &Hook_AmbushKillApplyDamage, g_savedAmbushKill);
    g_hookedDmgFloat   = InstallCallHook(pDmgFloat + 7,   &Detour_DmgFloatCall,        g_savedDmgFloat);
    g_hookedMergeStart = InstallJmpDetour(pMergeStart + 4, 10, &Detour_MergeStart,     g_savedMergeStart);
    g_hookedMergeItem  = InstallJmpDetour(pMergeItem,       7, &Detour_MergeItemCheck, g_savedMergeItem);
    g_hookedFloatStyle = InstallJmpDetour(pFloatStyle,      6, &Detour_FloatStyle,     g_savedFloatStyle);
    g_hookedDrawText   = InstallCallHook(pDrawText + 13,  &Detour_DrawTextCall,        g_savedDrawText);

    g_active = g_hookedCombatHit && g_hookedDmgFloat && g_hookedFloatStyle && g_hookedDrawText;
    LogInfo("[FloatingDamage] High-visibility floating combat text active! (Normal=%.2fx/%ums Crit=%.2fx/%ums Label=%d Outline=%d ElemColors=%d)",
            g_config.floatingDamageNormalScale, g_config.floatingDamageNormalDurationMs,
            g_config.floatingDamageCritScale, g_config.floatingDamageCritDurationMs,
            g_config.floatingDamageShowCritLabel, g_config.floatingDamageDrawOutline,
            g_config.floatingDamageElementalColors);
}

void FloatingDamageShutdown() {
    if (g_exeBase == 0) return;
    if (g_hookedCombatHit)  { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_COMBAT_HIT_SIG + 6),  g_savedCombatHit,  5);  g_hookedCombatHit  = false; }
    if (g_hookedAmbushKill) { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_AMBUSH_KILL_SIG + 6), g_savedAmbushKill, 5);  g_hookedAmbushKill = false; }
    if (g_hookedDmgFloat)   { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_DMG_FLOAT_SIG + 7),   g_savedDmgFloat,   5);  g_hookedDmgFloat   = false; }
    if (g_hookedMergeStart) { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_MERGE_START_SIG + 4), g_savedMergeStart, 10); g_hookedMergeStart = false; }
    if (g_hookedMergeItem)  { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_MERGE_ITEM_SIG),      g_savedMergeItem,  7);  g_hookedMergeItem  = false; }
    if (g_hookedFloatStyle) { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_FLOAT_STYLE_SIG),     g_savedFloatStyle, 6);  g_hookedFloatStyle = false; }
    if (g_hookedDrawText)   { PatchBytes(reinterpret_cast<BYTE*>(g_exeBase + RVA_DRAW_TEXT_SIG + 13),  g_savedDrawText,   5);  g_hookedDrawText   = false; }
    g_active = false;
}

bool FloatingDamageIsActive() {
    return g_active;
}
