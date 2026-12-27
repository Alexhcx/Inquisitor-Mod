#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "quest_fixes.h"
#include "config.h"
#include "logger.h"
#include <cstring>
#include <cwchar>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR):
//
// 1. FUN_00516c80 (FindQuestIndexById, __thiscall, RET 0x04):
//    Exact string lookup for hasquest / didquest / setquest / donequest.
//    - 32 Paladin dialogues & 31 Thief dialogues across Acts I, II, and III (including ALL 7
//      Alvaron witnesses for Paladin's final rank quest VypatrejVrahaKrale_pal!) check the bare
//      Priest quest IDs (KdoUkradlMonstranci, OdhalVojakaHarpha, VypatrejVrahaKrale) without
//      the _pal / _thi suffix, causing every check to return FALSE.
//    - inkvizitor_Hill checks misspelled "DonesKatuRaubLektvar" instead of "DonesLektvarRaub".
//    - Guarded via FUN_00516700 so Notes.txt Priest-only self-arrest/execution triggers stay intact.
//
// 2. FUN_00516700 (UpdateConditionalNotes, __thiscall, RET 0x08):
//    Evaluates Notes.txt <cond> expressions. Guarding entry/exit with g_inNoteCondEval ensures
//    Paladin/Thief do not inherit Priest's exclusive Zatkni*2 / Popravit* auto-warrant notes.
//
// 3. FUN_0055d000 (ExpandScriptMacros, __thiscall, RET 0x14):
//    Universal bottleneck called before EVERY dialog cond, dialog action, map script, and
//    Notes.txt / Quests.txt cond & action. Sanitizes all verified softlocks, typos, OOB
//    coordinates, missing giveitem items, and syntax errors cleanly in-place with zero .dat edits.

static constexpr uintptr_t EXPECTED_EXE_BASE         = 0x00400000u;
static constexpr uintptr_t ADDR_ROOT_PTR             = 0x006FFA50u;
static constexpr uintptr_t ADDR_GET_ACTIVE_HERO      = 0x00444570u; // FUN_00444570 (__thiscall, 0 args)
static constexpr uintptr_t ADDR_FIND_QUEST_BY_ID     = 0x00516C80u; // FUN_00516c80 (__thiscall, RET 0x04)
static constexpr uintptr_t ADDR_UPDATE_COND_NOTES    = 0x00516700u; // FUN_00516700 (__thiscall, RET 0x08)
static constexpr uintptr_t ADDR_EXPAND_SCRIPT_MACROS = 0x0055D000u; // FUN_0055d000 (__thiscall, RET 0x14)

using PFN_GetActiveHero      = uint8_t* (__fastcall*)(void* pGame, void* edx);
using PFN_FindQuestById      = uint32_t (__fastcall*)(void* pQuestMgr, void* edx, const char* questId);
using PFN_UpdateCondNotes    = uint32_t (__fastcall*)(void* pNoteMgr, void* edx, uint32_t a1, uint32_t a2);
using PFN_ExpandScriptMacros = uint8_t  (__fastcall*)(void* pScriptCtx, void* edx,
                                                      const wchar_t* srcWstr, wchar_t* dstBuf, uint32_t dstCap,
                                                      void* pParams, uint32_t paramCount);

static QuestFixesStatus       g_status               = {};
static uint8_t*               g_trampPage            = nullptr;
static PFN_FindQuestById      g_origFindQuestById    = nullptr;
static PFN_UpdateCondNotes    g_origUpdateCondNotes  = nullptr;
static PFN_ExpandScriptMacros g_origExpandMacros     = nullptr;
static volatile LONG          g_inNoteCondEvalDepth  = 0;

// ============================================================================
// Pure-logic helpers (unit-tested directly)
// ============================================================================

static inline wchar_t AsciiLowerW(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
}

static wchar_t* FindSubstrCaseInsensitiveW(wchar_t* haystack, const wchar_t* needle) {
    if (!haystack || !needle || !needle[0]) return nullptr;
    const size_t nlen = wcslen(needle);
    const wchar_t first = AsciiLowerW(needle[0]);
    for (wchar_t* p = haystack; *p != L'\0'; ++p) {
        if (AsciiLowerW(*p) != first) continue;
        size_t i = 1;
        while (i < nlen && p[i] != L'\0' && AsciiLowerW(p[i]) == AsciiLowerW(needle[i])) {
            ++i;
        }
        if (i == nlen) return p;
    }
    return nullptr;
}

static bool ReplaceAllCaseInsensitiveW(wchar_t* buf, size_t cap,
                                       const wchar_t* oldSub, const wchar_t* newSub,
                                       bool onlyIfNotFollowedByCloseParen = false) {
    if (!buf || !oldSub || !newSub || cap == 0) return false;
    const size_t oldLen = wcslen(oldSub);
    const size_t newLen = wcslen(newSub);
    if (oldLen == 0) return false;

    bool changed = false;
    wchar_t* searchStart = buf;
    while (wchar_t* hit = FindSubstrCaseInsensitiveW(searchStart, oldSub)) {
        if (onlyIfNotFollowedByCloseParen && hit[oldLen] == L')') {
            searchStart = hit + oldLen;
            continue;
        }
        const size_t curLen = wcslen(buf);
        if (curLen - oldLen + newLen + 1 > cap) {
            break; // Never overflow destination buffer
        }
        const size_t tailLen = curLen - static_cast<size_t>(hit - buf) - oldLen + 1; // includes NUL
        wmemmove(hit + newLen, hit + oldLen, tailLen);
        wmemcpy(hit, newSub, newLen);
        changed = true;
        searchStart = hit + newLen;
    }
    return changed;
}

const char* QuestFixesRemapQuestId(const char* questId,
                                   QuestHeroClass heroClass,
                                   bool inNoteCondEval) {
    if (!questId || !questId[0]) return questId;

    // 1. Typo in inkvizitor_Hill_{pal,pri,thi}.dlg (all 3 classes)
    if (_stricmp(questId, "DonesKatuRaubLektvar") == 0) {
        return "DonesLektvarRaub";
    }

    // 2. Class-specific promotion quests checked without _pal / _thi suffix in 63 NPC dialogues.
    //    Skipped inside Notes.txt evaluation so Priest keeps exclusive self-arrest / execution notes.
    if (!inNoteCondEval) {
        if (heroClass == QuestHeroClass::Paladin) {
            if (_stricmp(questId, "KdoUkradlMonstranci") == 0) return "KdoUkradlMonstranci_pal";
            if (_stricmp(questId, "OdhalVojakaHarpha") == 0)   return "OdhalVojakaHarpha_pal";
            if (_stricmp(questId, "VypatrejVrahaKrale") == 0)  return "VypatrejVrahaKrale_pal";
        } else if (heroClass == QuestHeroClass::Thief) {
            if (_stricmp(questId, "KdoUkradlMonstranci") == 0) return "KdoUkradlMonstranci_thi";
            if (_stricmp(questId, "OdhalVojakaHarpha") == 0)   return "OdhalVojakaHarpha_thi";
            if (_stricmp(questId, "VypatrejVrahaKrale") == 0)  return "VypatrejVrahaKrale_thi";
        }
    }

    return questId;
}

bool QuestFixesSanitizeScriptW(wchar_t* buf, size_t cap) {
    if (!buf || !buf[0] || cap < 2) return false;

    bool changed = false;

    // 1. Paladin Act III torture OOB teleport softlock (muceni_pal.dlg:701: Y=5792 -> 579)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"dum_m3-kasarna_1patro 1083 5792",
        L"dum_m3-kasarna_1patro 1083 579");

    // 2. Alvaron NW chest trap OOB bandit archer spawn (alvaron_sz_pri.map: Y=11950 -> 1195)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"bandita07_luk 3080 11950",
        L"bandita07_luk 3080 1195");

    // 3. Rowan van Leerin <KILLED> single '=' syntax error (RowanVanLeerin_*.dlg:638)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"if (_OdhalilUnosy = 1)",
        L"if (_OdhalilUnosy == 1)");

    // 4. Royal Tomb 1 secret +4/+4 shrine self-blocking guard (rt1_pri.map)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"isopen Socha0 & _rt1_socha0 == 1",
        L"isopen Socha0 & _rt1_socha0 == 0");

    // 5. Yulliette Heidrick missing FalesnyDopisBenthley from NPC inventory (all 3 classes)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"giveitem FalesnyDopisBenthley",
        L"givenewitem FalesnyDopisBenthley");

    // 6. Hulph treasure map giveitem -> givenewitem (matches Priest; prevents softlock if pickpocketed)
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"giveitem klic052",
        L"givenewitem klic052");

    // 7-10. Priest Notes.txt warrant condition bugs
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"noted Jeanette01 !noted ZatkniBrookwelta",
        L"noted Jeanette01 & !noted ZatkniBrookwelta");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"& noted Indukce03 ",
        L"");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"ZatkniVcelacora",
        L"ZatkniVelacora");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"noted Brooks01 & !noted ZatkniLarsena2",
        L"noted Brooks01 & !noted ZatkniLarsena");

    // 11-15. Verified global-variable, note, and quest ID typos
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"_NataliePryZavrazdena",
        L"_NataliaPryZavrazdena");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"_HerbertiusMrtevv",
        L"_HerbertiusMrtev");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"_MluvilSDArviasem",
        L"_MluvilSArviasem");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"Rumours03",
        L"Rumour03");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"DonesKatuRaubLektvar",
        L"DonesLektvarRaub");

    // 16-18. Unbalanced parentheses in Contemburry, Downay, and Burton/SalenaFlock
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"(playerhasitem SkalpSkreta | playerhasitem HlavaSkretDustoj | playerhasitem HlavaSkretSaman | playerhasitem HlavaRashgar",
        L"(playerhasitem SkalpSkreta | playerhasitem HlavaSkretDustoj | playerhasitem HlavaSkretSaman | playerhasitem HlavaRashgar)",
        true);
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"!noted ZatkniDownaye & !noted ZatkniDownaye2)",
        L"!noted ZatkniDownaye & !noted ZatkniDownaye2");
    changed |= ReplaceAllCaseInsensitiveW(buf, cap,
        L"HracHodil > NPCTvrdi & HracHodil1 == 4 & HracHodil2 == 4)",
        L"HracHodil > NPCTvrdi & HracHodil1 == 4 & HracHodil2 == 4");

    return changed;
}

// ============================================================================
// Live x86 Engine Hooks
// ============================================================================

static QuestHeroClass DetectActiveHeroClassSEH() {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return QuestHeroClass::Unknown;
        void* pGame = *reinterpret_cast<void* const*>(pRoot);
        auto fnGetHero = reinterpret_cast<PFN_GetActiveHero>(ADDR_GET_ACTIVE_HERO);
        uint8_t* pHero = fnGetHero(pGame, nullptr);
        if (!pHero) return QuestHeroClass::Unknown;

        const char* pCharType = *reinterpret_cast<const char* const*>(pHero + 4);
        if (pCharType) {
            if (_strnicmp(pCharType, "player_paladin", 14) == 0) return QuestHeroClass::Paladin;
            if (_strnicmp(pCharType, "player_knez", 11) == 0)    return QuestHeroClass::Priest;
            if (_strnicmp(pCharType, "player_zlodej", 13) == 0)  return QuestHeroClass::Thief;
        }
        return QuestHeroClass::Unknown;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return QuestHeroClass::Unknown;
    }
}

static bool InstallDetourWithTrampoline(uintptr_t targetVA,
                                        const uint8_t* expectedPrologue,
                                        size_t prologueLen,
                                        void* detourFn,
                                        uint8_t* trampSlot,
                                        void** outOrigTrampoline) {
    if (prologueLen < 5 || !trampSlot || !detourFn) return false;
    if (memcmp(reinterpret_cast<const void*>(targetVA), expectedPrologue, prologueLen) != 0) {
        return false;
    }

    memcpy(trampSlot, expectedPrologue, prologueLen);
    trampSlot[prologueLen] = 0xE9;
    int32_t jmpBackRel = static_cast<int32_t>((targetVA + prologueLen) -
                                              (reinterpret_cast<uintptr_t>(trampSlot) + prologueLen + 5));
    memcpy(trampSlot + prologueLen + 1, &jmpBackRel, 4);
    FlushInstructionCache(GetCurrentProcess(), trampSlot, prologueLen + 5);

    if (outOrigTrampoline) {
        *outOrigTrampoline = trampSlot;
    }

    uint8_t patch[16] = {};
    patch[0] = 0xE9;
    int32_t jmpToRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(detourFn) - (targetVA + 5));
    memcpy(patch + 1, &jmpToRel, 4);
    for (size_t i = 5; i < prologueLen; ++i) {
        patch[i] = 0x90;
    }

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(targetVA), prologueLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    memcpy(reinterpret_cast<void*>(targetVA), patch, prologueLen);
    VirtualProtect(reinterpret_cast<void*>(targetVA), prologueLen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(targetVA), prologueLen);
    return true;
}

static uint32_t __fastcall HookedUpdateCondNotes(void* pNoteMgr, void* /*edx*/,
                                                 uint32_t a1, uint32_t a2) {
    if (!g_origUpdateCondNotes) return 0;
    InterlockedIncrement(&g_inNoteCondEvalDepth);
    uint32_t ret = g_origUpdateCondNotes(pNoteMgr, nullptr, a1, a2);
    InterlockedDecrement(&g_inNoteCondEvalDepth);
    return ret;
}

static uint32_t __fastcall HookedFindQuestById(void* pQuestMgr, void* /*edx*/,
                                               const char* questId) {
    if (!g_origFindQuestById) return 0xFFFFFFFFu;
    const bool inNoteEval = (g_inNoteCondEvalDepth > 0);
    const QuestHeroClass heroClass = inNoteEval ? QuestHeroClass::Unknown : DetectActiveHeroClassSEH();
    const char* mapped = QuestFixesRemapQuestId(questId, heroClass, inNoteEval);
    return g_origFindQuestById(pQuestMgr, nullptr, mapped);
}

static uint8_t __fastcall HookedExpandScriptMacros(void* pScriptCtx, void* /*edx*/,
                                                   const wchar_t* srcWstr, wchar_t* dstBuf, uint32_t dstCap,
                                                   void* pParams, uint32_t paramCount) {
    if (!g_origExpandMacros) return 0;
    uint8_t ok = g_origExpandMacros(pScriptCtx, nullptr, srcWstr, dstBuf, dstCap, pParams, paramCount);
    if (ok != 0 && dstBuf != nullptr && dstCap > 1) {
        QuestFixesSanitizeScriptW(dstBuf, static_cast<size_t>(dstCap));
    }
    return ok;
}

void QuestFixesInit() {
    memset(&g_status, 0, sizeof(g_status));
    if (!g_config.fixAllQuestBugs) return;

    HMODULE hMain = GetModuleHandleW(nullptr);
    if (reinterpret_cast<uintptr_t>(hMain) != EXPECTED_EXE_BASE) {
        LogInfo("[QuestFixes] Target executable does not match Inquisitor.exe base (skipping patches).");
        return;
    }

    g_trampPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_trampPage) {
        LogError("[QuestFixes] Failed to allocate trampoline page.");
        return;
    }

    // 1. Hook FUN_00516700 (UpdateConditionalNotes) to track Notes.txt evaluation context
    {
        static const uint8_t kSigUpdateNotes[10] = {
            0x55, 0x8B, 0xEC,             // PUSH EBP; MOV EBP, ESP
            0x6A, 0xFF,                   // PUSH -1
            0x68, 0x98, 0xBA, 0x67, 0x00  // PUSH 0x0067BA98
        };
        g_status.noteCondGuardHookApplied = InstallDetourWithTrampoline(
            ADDR_UPDATE_COND_NOTES,
            kSigUpdateNotes,
            sizeof(kSigUpdateNotes),
            reinterpret_cast<void*>(&HookedUpdateCondNotes),
            g_trampPage + 0,
            reinterpret_cast<void**>(&g_origUpdateCondNotes));
    }

    // 2. Hook FUN_00516c80 (FindQuestIndexById) to fix 63 Paladin/Thief quest ID mismatches + typos
    {
        static const uint8_t kSigFindQuest[9] = {
            0x55, 0x8B, 0xEC,             // PUSH EBP; MOV EBP, ESP
            0x83, 0xEC, 0x14,             // SUB ESP, 0x14
            0x89, 0x4D, 0xEC              // MOV [EBP-0x14], ECX
        };
        g_status.findQuestHookApplied = InstallDetourWithTrampoline(
            ADDR_FIND_QUEST_BY_ID,
            kSigFindQuest,
            sizeof(kSigFindQuest),
            reinterpret_cast<void*>(&HookedFindQuestById),
            g_trampPage + 64,
            reinterpret_cast<void**>(&g_origFindQuestById));
    }

    // 3. Hook FUN_0055d000 (ExpandScriptMacros) to sanitize all broken dialog/map/note scripts in-place
    {
        static const uint8_t kSigExpandMacros[8] = {
            0x55, 0x8B, 0xEC,             // PUSH EBP; MOV EBP, ESP
            0xB8, 0x58, 0x4E, 0x00, 0x00  // MOV EAX, 0x4E58
        };
        g_status.scriptSanitizerHookApplied = InstallDetourWithTrampoline(
            ADDR_EXPAND_SCRIPT_MACROS,
            kSigExpandMacros,
            sizeof(kSigExpandMacros),
            reinterpret_cast<void*>(&HookedExpandScriptMacros),
            g_trampPage + 128,
            reinterpret_cast<void**>(&g_origExpandMacros));
    }

    LogInfo("[QuestFixes] Hooks installed: NoteGuard=%d FindQuestRemap=%d ScriptSanitizer=%d",
            g_status.noteCondGuardHookApplied ? 1 : 0,
            g_status.findQuestHookApplied ? 1 : 0,
            g_status.scriptSanitizerHookApplied ? 1 : 0);
}

void QuestFixesShutdown() {
    // Keep trampoline memory alive until process exit
}

QuestFixesStatus QuestFixesGetStatus() {
    return g_status;
}
