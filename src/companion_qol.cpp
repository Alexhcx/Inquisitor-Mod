#include "companion_qol.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR             = 0x006FFA50; // DAT_006ffa50 -> *pRoot = GameEngine*
static constexpr uintptr_t ADDR_GET_CHAR_INTERACTION = 0x0044C0C0; // FUN_0044c0c0 (__thiscall, RET 0x14)
static constexpr uintptr_t ADDR_CHAR_CLICK_ACTION    = 0x0044BE30; // FUN_0044be30 (__thiscall, RET 0x14)
static constexpr uintptr_t ADDR_PORTRAIT_SIG         = 0x0044E224; // Inside FUN_0044cd10 portrait hit loop
static constexpr uintptr_t ADDR_PORTRAIT_HIT_JMP     = 0x0044E236; // E9 F4 0D 00 00 -> JMP 0x0044F02F
static constexpr uintptr_t ADDR_CLICK_EPILOGUE       = 0x0044F02F; // Return label of FUN_0044cd10

// Exact 25-byte signatures verified from Inquisitor.exe v1.10.18
static const uint8_t kSigGetCharInteraction[25] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20, 0x89, 0x4D,
    0xE0, 0xA1, 0x50, 0xFA, 0x6F, 0x00, 0x8B, 0x08,
    0x8B, 0x55, 0x0C, 0x69, 0xD2, 0x30, 0x12, 0x00, 0x00
};

static const uint8_t kSigPortraitHit[25] = {
    0x8B, 0x89, 0x10, 0x0D, 0x00, 0x00,
    0xE8, 0xC1, 0xB5, 0x13, 0x00,
    0x0F, 0xB6, 0xD0,
    0x85, 0xD2,
    0x74, 0x05,
    0xE9, 0xF4, 0x0D, 0x00, 0x00,
    0xEB, 0x9F
};

using PFN_GetCharInteraction = int (__fastcall*)(
    void* thisPtr, void* unusedEdx, int levelIdx, uint32_t heroIdx, int cursorMode, int targetCharIdx, uint32_t flags);

using PFN_CharClickAction = int (__fastcall*)(
    void* thisPtr, void* unusedEdx, int levelIdx, int heroIdx, int cursorMode, int targetCharIdx, uint32_t flags);

static bool                    g_compInit = false;
static bool                    g_hooksActive = false;
static uint8_t*                g_execPage = nullptr;
static PFN_GetCharInteraction  g_origGetCharInteraction = nullptr;
static uint8_t                 g_savedInteractionBytes[6] = {0};
static uint8_t                 g_savedPortraitJmpBytes[5] = {0};

// Thread-local/main-thread flag allowing talk ONLY while triggered from a portrait click
static volatile LONG           g_allowCompanionTalk = 0;
static bool                    g_loggedFirstPortraitTalk = false;

static bool IsPlayerCompanionSEH(int levelIdx, uint32_t heroIdx, int targetCharIdx) {
    __try {
        if (levelIdx < 0 || levelIdx >= 256 || targetCharIdx < 0 || targetCharIdx >= 0xD8) {
            return false;
        }
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        int* pGame = *reinterpret_cast<int* const*>(pRoot);
        if (!pGame) return false;

        int* pLevel = *reinterpret_cast<int* const*>(reinterpret_cast<const BYTE*>(pGame) + 0x60 + levelIdx * 4);
        if (!pLevel) return false;

        int* pChar = *reinterpret_cast<int* const*>(reinterpret_cast<const BYTE*>(pLevel) + 4 + targetCharIdx * 4);
        if (!pChar) return false;

        // Character+0xD10 = party portrait widget pointer (non-null for active companions!)
        // Character+0xD1E = owner hero index byte (matches heroIdx!)
        const int portraitPtr = *reinterpret_cast<const int*>(reinterpret_cast<const BYTE*>(pChar) + 0xD10);
        const uint8_t ownerHero = *reinterpret_cast<const uint8_t*>(reinterpret_cast<const BYTE*>(pChar) + 0xD1E);
        return (portraitPtr != 0) && (static_cast<uint32_t>(ownerHero) == heroIdx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int __fastcall HookedGetCharInteraction(
    void* thisPtr, void* unusedEdx, int levelIdx, uint32_t heroIdx, int cursorMode, int targetCharIdx, uint32_t flags) {
    int res = g_origGetCharInteraction(thisPtr, unusedEdx, levelIdx, heroIdx, cursorMode, targetCharIdx, flags);
    // Block ONLY talk interaction (res == 1) on player companions when clicked in the world
    if (res == 1 && g_allowCompanionTalk == 0 && g_config.enableCompanionPortraitTalk) {
        if (IsPlayerCompanionSEH(levelIdx, heroIdx, targetCharIdx)) {
            return 0;
        }
    }
    return res;
}

static void __stdcall HandleCompanionPortraitClick(
    void* thisPtr, int levelIdx, int heroIdx, int companionCharIdx, uint32_t flags, uint32_t mouseEvent) {
    if (!g_config.enableCompanionPortraitTalk || !thisPtr) return;

    // Trigger ONLY on fresh left-mouse button down (bit 31 = down, low bits 0x12 = left click)
    const bool isLeftButtonDown = ((mouseEvent & 0x80000000u) != 0) && ((mouseEvent & 0x7FFFFFFFu) == 0x12u);
    if (!isLeftButtonDown) return;

    // Only when cursor is in normal mode (cursorMode == 0), preserving potions/spells/skills
    uint8_t cursorMode = 0xFF;
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return;
        const BYTE* pGame = reinterpret_cast<const BYTE*>(*pRoot);
        cursorMode = pGame[5];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (cursorMode != 0) return;

    if (!IsPlayerCompanionSEH(levelIdx, static_cast<uint32_t>(heroIdx), companionCharIdx)) {
        return;
    }

    auto fnCharClickAction = reinterpret_cast<PFN_CharClickAction>(ADDR_CHAR_CLICK_ACTION);
    InterlockedIncrement(&g_allowCompanionTalk);
    int actRes = fnCharClickAction(thisPtr, nullptr, levelIdx, heroIdx, 0, companionCharIdx, flags);
    InterlockedDecrement(&g_allowCompanionTalk);

    if (actRes == 1 && !g_loggedFirstPortraitTalk) {
        g_loggedFirstPortraitTalk = true;
        LogInfo("[CompanionQoL] Triggered companion dialog via portrait click (level=%d, companionIdx=%d).",
                levelIdx, companionCharIdx);
    }
}

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void CompanionQoLInit() {
    if (g_compInit) return;
    g_compInit = true;

    if (!g_config.enableCompanionPortraitTalk) {
        LogInfo("[CompanionQoL] CompanionPortraitTalk disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    if (!VerifySignatureSEH(ADDR_GET_CHAR_INTERACTION, kSigGetCharInteraction, sizeof(kSigGetCharInteraction)) ||
        !VerifySignatureSEH(ADDR_PORTRAIT_SIG, kSigPortraitHit, sizeof(kSigPortraitHit))) {
        LogWarn("[CompanionQoL] Signature mismatch for FUN_0044c0c0 or portrait hit loop — skipping hooks.");
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[CompanionQoL] Failed to allocate executable trampoline page.");
        return;
    }

    // 1. Trampoline for FUN_0044c0c0 (6-byte prologue: 55 8B EC 83 EC 20 + JMP 0x0044C0C6)
    uint8_t* trampInteract = g_execPage;
    memcpy(g_savedInteractionBytes, reinterpret_cast<const void*>(ADDR_GET_CHAR_INTERACTION), 6);
    memcpy(trampInteract, g_savedInteractionBytes, 6);
    trampInteract[6] = 0xE9;
    int32_t relBack = static_cast<int32_t>(
        (ADDR_GET_CHAR_INTERACTION + 6) - (reinterpret_cast<uintptr_t>(trampInteract + 6) + 5));
    memcpy(trampInteract + 7, &relBack, 4);
    g_origGetCharInteraction = reinterpret_cast<PFN_GetCharInteraction>(trampInteract);

    // 2. Stub for portrait hit branch (0x0044E236 -> stubPortrait -> JMP 0x0044F02F)
    //    Pushes (thisPtr, levelIdx, heroIdx, companionCharIdx, flags, mouseEvent) in right-to-left order
    uint8_t* stubPortrait = g_execPage + 64;
    size_t k = 0;
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0x75; stubPortrait[k++] = 0x18; // push [ebp+18h] (mouseEvent)
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0x75; stubPortrait[k++] = 0xD8; // push [ebp-28h] (flags)
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0x75; stubPortrait[k++] = 0xE0; // push [ebp-20h] (companionCharIdx)
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0x75; stubPortrait[k++] = 0x0C; // push [ebp+0Ch] (heroIdx)
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0x75; stubPortrait[k++] = 0x08; // push [ebp+08h] (levelIdx)
    stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0xB5;                           // push [ebp-248h] (thisPtr)
    stubPortrait[k++] = 0xB8; stubPortrait[k++] = 0xFD; stubPortrait[k++] = 0xFF; stubPortrait[k++] = 0xFF;
    stubPortrait[k++] = 0xE8;                                                     // call HandleCompanionPortraitClick
    int32_t relCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HandleCompanionPortraitClick) - (reinterpret_cast<uintptr_t>(stubPortrait + k - 1) + 5));
    memcpy(stubPortrait + k, &relCall, 4);
    k += 4;
    stubPortrait[k++] = 0xE9;                                                     // jmp 0x0044F02F (return)
    int32_t relRet = static_cast<int32_t>(
        ADDR_CLICK_EPILOGUE - (reinterpret_cast<uintptr_t>(stubPortrait + k - 1) + 5));
    memcpy(stubPortrait + k, &relRet, 4);
    k += 4;

    // 3. Patch FUN_0044c0c0 entry (0x0044C0C0: JMP HookedGetCharInteraction + NOP)
    DWORD oldProt1 = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, PAGE_EXECUTE_READWRITE, &oldProt1)) {
        LogError("[CompanionQoL] VirtualProtect failed on FUN_0044c0c0.");
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pInteract = reinterpret_cast<uint8_t*>(ADDR_GET_CHAR_INTERACTION);
    pInteract[0] = 0xE9;
    int32_t relHook = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedGetCharInteraction) - (ADDR_GET_CHAR_INTERACTION + 5));
    memcpy(pInteract + 1, &relHook, 4);
    pInteract[5] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, oldProt1, &oldProt1);

    // 4. Patch portrait hit JMP (0x0044E236: E9 <rel32 to stubPortrait>)
    memcpy(g_savedPortraitJmpBytes, reinterpret_cast<const void*>(ADDR_PORTRAIT_HIT_JMP), 5);
    DWORD oldProt2 = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5, PAGE_EXECUTE_READWRITE, &oldProt2)) {
        DWORD dummy = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, PAGE_EXECUTE_READWRITE, &dummy)) {
            memcpy(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), g_savedInteractionBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, dummy, &dummy);
        }
        LogError("[CompanionQoL] VirtualProtect failed on portrait hit JMP.");
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pPortJmp = reinterpret_cast<uint8_t*>(ADDR_PORTRAIT_HIT_JMP);
    int32_t relStub = static_cast<int32_t>(reinterpret_cast<uintptr_t>(stubPortrait) - (ADDR_PORTRAIT_HIT_JMP + 5));
    memcpy(pPortJmp + 1, &relStub, 4);
    VirtualProtect(reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5, oldProt2, &oldProt2);

    FlushInstructionCache(GetCurrentProcess(), g_execPage, 128);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5);

    g_hooksActive = true;
    LogInfo("[CompanionQoL] Active! Companions ignore world-click talk; left-click their portrait to talk.");
}

void CompanionQoLShutdown() {
    if (!g_compInit) return;
    if (g_hooksActive) {
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), g_savedInteractionBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_GET_CHAR_INTERACTION), 6);
        }
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), g_savedPortraitJmpBytes, 5);
            VirtualProtect(reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_PORTRAIT_HIT_JMP), 5);
        }
        g_hooksActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    g_compInit = false;
}

bool CompanionQoLIsActive() {
    return g_hooksActive;
}
