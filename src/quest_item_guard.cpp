#include "quest_item_guard.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstdint>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR          = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_GET_ACTIVE_HERO   = 0x00444570u; // FUN_00444570 (__thiscall, 0 args)
static constexpr uintptr_t ADDR_GET_INV_ITEM      = 0x00457E20u; // FUN_00457e20 (__thiscall, 8 args)
static constexpr uintptr_t ADDR_FIND_CONT_ITEM    = 0x00459960u; // FUN_00459960 (__thiscall, 4 args)
static constexpr uintptr_t ADDR_CONSOLE_PRINT_W   = 0x0047CA50u; // FUN_0047ca50 (__thiscall, 3 args)
static constexpr uintptr_t ADDR_DESTROY_ITEM      = 0x0047E210u; // FUN_0047e210 (__thiscall, RET 0x14)

// Exact 32-byte signature at FUN_0047e210 entry:
//   0047e210: 55                PUSH EBP
//   0047e211: 8B EC             MOV EBP, ESP
//   0047e213: 83 EC 60          SUB ESP, 0x60       (6-byte prologue)
//   0047e216: 56                PUSH ESI
//   0047e217: 89 4D A8          MOV [EBP - 0x58], ECX
static const uint8_t kSigDestroyItem[32] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x60,
    0x56,
    0x89, 0x4D, 0xA8,
    0x0F, 0xB6, 0x45, 0x18,
    0x85, 0xC0,
    0x75, 0x7F,
    0x8B, 0x0D, 0x50, 0xFA, 0x6F, 0x00,
    0x8B, 0x11,
    0x89, 0x55, 0xBC,
    0x8B, 0x45, 0xBC
};

static constexpr uint32_t ITEM_TYPE_KEY          = 6u;
static constexpr uint32_t ITEM_TYPE_MISC         = 14u;
static constexpr uint32_t ITEM_FLAG_UNIQUE       = 0x02u;
static constexpr uint32_t ITEM_FLAG_QUEST        = 0x04u;

using PFN_GetActiveHero = BYTE*    (__fastcall*)(void* pGame, void* unusedEdx);
using PFN_GetInvItem    = uint32_t (__fastcall*)(void* thisPtr, void* unusedEdx, int mapIdx, int charIdx, int32_t arg3, uint32_t arg4, uint32_t* pOutItem, uint32_t peekOnly, int* pOutX, uint32_t* pOutY);
using PFN_FindContItem  = int32_t  (__fastcall*)(void* thisPtr, void* unusedEdx, int mapIdx, uint32_t containerId, int32_t arg3, uint32_t arg4);
using PFN_ConsolePrintW = uint32_t (__fastcall*)(void* pMgr, void* unusedEdx, uint32_t heroIdx, uint32_t colorType, const wchar_t* text);
using PFN_DestroyItem   = uint32_t (__fastcall*)(void* thisPtr, void* unusedEdx, int heroSlot, uint32_t sourceType, int32_t arg3, uint32_t arg4, uint32_t dryRun);

static bool             g_questGuardInit = false;
static bool             g_questGuardActive = false;
static uint8_t*         g_execPage = nullptr;
static PFN_DestroyItem  g_origDestroyItem = nullptr;
static uint8_t          g_savedDestroyBytes[6] = {0};

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsProtectedQuestItemSEH(int32_t itemIdSigned) {
    if (itemIdSigned < 0) return false;
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        const BYTE* pItemMgr = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x10);
        if (!pItemMgr) return false;

        const uint32_t itemId = static_cast<uint32_t>(itemIdSigned);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(pItemMgr + 0xA4);
        if (itemId >= itemCount) return false;

        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(pItemMgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(pItemMgr + 0xA0);
        if (!pDataBuf || !pOffsets) return false;

        const BYTE* pDef = pDataBuf + pOffsets[itemId];

        // NEVER block items that define <ScriptDestroy> (ItemDef + 0xA0 != nullptr)!
        // This preserves vampire hearts (SrdceHerbertius), wax figurine (SoskaRaubsticht),
        // Necklace of Death (NahrdelnikSmrti), Devil's Root (CertuvKoren), and Magical Box (KamenMudrcu).
        const void* pScriptDestroy = *reinterpret_cast<const void* const*>(pDef + 0xA0);
        if (pScriptDestroy != nullptr) {
            return false;
        }

        const uint32_t itemType = *reinterpret_cast<const uint32_t*>(pDef);
        const uint32_t flags    = *reinterpret_cast<const uint32_t*>(pDef + 0x9A);

        if ((flags & ITEM_FLAG_QUEST) != 0) {
            return true;
        }
        if (itemType == ITEM_TYPE_KEY) {
            return true;
        }
        if (itemType == ITEM_TYPE_MISC && (flags & ITEM_FLAG_UNIQUE) != 0) {
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int32_t PeekTargetItemIdSEH(
    void* thisPtr, int heroSlot, uint32_t sourceType, int32_t arg3, uint32_t arg4) {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return -1;
        BYTE* pGame = *reinterpret_cast<BYTE* const*>(pRoot);
        if (!pGame) return -1;

        auto fnGetHero = reinterpret_cast<PFN_GetActiveHero>(ADDR_GET_ACTIVE_HERO);
        BYTE* pHero = fnGetHero(pGame, nullptr);
        if (!pHero) return -1;

        const int mapIdx  = *reinterpret_cast<const int32_t*>(pHero + 0x08);
        const int charIdx = *reinterpret_cast<const int32_t*>(pHero + 0x0C);
        if (mapIdx < 0 || mapIdx >= 0x11) return -1;

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return -1;

        const uint8_t src = static_cast<uint8_t>(sourceType);
        if (src == 1u || src == 3u) {
            uint32_t itemBuf[10] = {0};
            itemBuf[0] = 0xFFFFFFFFu;
            auto fnGetInvItem = reinterpret_cast<PFN_GetInvItem>(ADDR_GET_INV_ITEM);
            uint32_t ok = fnGetInvItem(thisPtr, nullptr, mapIdx, charIdx, arg3, arg4, itemBuf, 1u, nullptr, nullptr);
            if ((ok & 0xFFu) == 0) return -1;
            return static_cast<int32_t>(itemBuf[0]);
        }

        if (src == 2u) {
            if (heroSlot < 0 || heroSlot >= 0x10) return -1;
            if (pGame[0xDC + heroSlot * 0x1230] != 2u) return -1;
            const uint32_t contId = (*reinterpret_cast<const uint32_t*>(pGame + 0xE0 + heroSlot * 0x1230)) & 0x0FFFFFFFu;
            auto fnFindCont = reinterpret_cast<PFN_FindContItem>(ADDR_FIND_CONT_ITEM);
            const int32_t idx = fnFindCont(thisPtr, nullptr, mapIdx, contId, arg3, arg4);
            if (idx < 0) return -1;
            const BYTE* pWorldItems = *reinterpret_cast<const BYTE* const*>(pLevel + 0x2DEAC);
            if (!pWorldItems) return -1;
            return *reinterpret_cast<const int32_t*>(pWorldItems + static_cast<size_t>(idx) * 0x50u + 0x1C);
        }

        // Ground item lookup (matches FUN_0047e210 lines 0x0047e418..0x0047e508)
        const int64_t targetKey = (static_cast<int64_t>(arg3) << 32) + static_cast<int64_t>(static_cast<int32_t>(arg4));
        const BYTE* pWorldItems = *reinterpret_cast<const BYTE* const*>(pLevel + 0x2DEAC);
        const uint32_t count = *reinterpret_cast<const uint32_t*>(pLevel + 0x2DEB0);
        if (!pWorldItems || count > 65536u) return -1;
        for (uint32_t i = 0; i < count; ++i) {
            const BYTE* entry = pWorldItems + static_cast<size_t>(i) * 0x50u;
            if (*reinterpret_cast<const int64_t*>(entry + 0x10) == targetKey) {
                return *reinterpret_cast<const int32_t*>(entry + 0x1C);
            }
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

static void PrintProtectedWarningSEH(int heroSlot) {
    __try {
        if (heroSlot < 0 || heroSlot >= 0x10) return;
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return;
        void* pMsgMgr = *reinterpret_cast<void* const*>(reinterpret_cast<BYTE*>(pRoot) + 0x0C);
        if (!pMsgMgr) return;
        auto fnPrintW = reinterpret_cast<PFN_ConsolePrintW>(ADDR_CONSOLE_PRINT_W);
        fnPrintW(pMsgMgr, nullptr, static_cast<uint32_t>(heroSlot), 1u,
                 L"This quest item is critical and cannot be destroyed.");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static uint32_t __fastcall HookedDestroyItem(
    void* thisPtr, void* unusedEdx,
    int heroSlot, uint32_t sourceType, int32_t arg3, uint32_t arg4, uint32_t dryRun) {
    if (g_config.protectQuestItemsFromDestroy) {
        const int32_t itemId = PeekTargetItemIdSEH(thisPtr, heroSlot, sourceType, arg3, arg4);
        if (itemId >= 0 && IsProtectedQuestItemSEH(itemId)) {
            if ((dryRun & 0xFFu) == 0) {
                PrintProtectedWarningSEH(heroSlot);
                LogInfo("[QuestItemGuard] Blocked manual destruction of protected quest item (itemId=%d, src=%u).",
                        itemId, sourceType & 0xFFu);
            }
            return 0;
        }
    }
    return g_origDestroyItem(thisPtr, unusedEdx, heroSlot, sourceType, arg3, arg4, dryRun);
}

void QuestItemGuardInit() {
    if (g_questGuardInit) return;
    g_questGuardInit = true;

    if (!g_config.protectQuestItemsFromDestroy) {
        LogInfo("[QuestItemGuard] ProtectQuestItemsFromDestroy disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    if (!VerifySignatureSEH(ADDR_DESTROY_ITEM, kSigDestroyItem, sizeof(kSigDestroyItem))) {
        LogWarn("[QuestItemGuard] Signature mismatch at 0x%08X (FUN_0047e210) - skipping hook.",
                static_cast<unsigned>(ADDR_DESTROY_ITEM));
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[QuestItemGuard] Failed to allocate executable trampoline page.");
        return;
    }

    // 11-byte trampoline for FUN_0047e210 (6-byte prologue + JMP 0x0047E216)
    memcpy(g_savedDestroyBytes, reinterpret_cast<const void*>(ADDR_DESTROY_ITEM), 6);
    memcpy(g_execPage, g_savedDestroyBytes, 6);
    g_execPage[6] = 0xE9;
    int32_t relBack = static_cast<int32_t>(
        (ADDR_DESTROY_ITEM + 6) - (reinterpret_cast<uintptr_t>(g_execPage + 6) + 5));
    memcpy(g_execPage + 7, &relBack, 4);
    g_origDestroyItem = reinterpret_cast<PFN_DestroyItem>(g_execPage);

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[QuestItemGuard] VirtualProtect failed on FUN_0047e210 (err=%lu).", GetLastError());
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pEntry = reinterpret_cast<uint8_t*>(ADDR_DESTROY_ITEM);
    pEntry[0] = 0xE9;
    int32_t relHook = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedDestroyItem) - (ADDR_DESTROY_ITEM + 5));
    memcpy(pEntry + 1, &relHook, 4);
    pEntry[5] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6, oldProt, &oldProt);

    FlushInstructionCache(GetCurrentProcess(), g_execPage, 32);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6);

    g_questGuardActive = true;
    LogInfo("[QuestItemGuard] Active! Protected quest items & keys cannot be manually destroyed (ScriptDestroy items preserved).");
}

void QuestItemGuardShutdown() {
    if (!g_questGuardInit) return;
    if (g_questGuardActive) {
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_DESTROY_ITEM), g_savedDestroyBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_DESTROY_ITEM), 6);
        }
        g_questGuardActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    g_questGuardInit = false;
}

bool QuestItemGuardIsActive() {
    return g_questGuardActive;
}
