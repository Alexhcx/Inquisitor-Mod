#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cwchar>
#include "d3d8_types.h"
#include "config.h"
#include "logger.h"
#include "memory_guard.h"
#include "engine_patches.h"
#include "skill_fixes.h"
#include "spell_fixes.h"
#include "enemy_fixes.h"
#include "quest_fixes.h"
#include "ui_scaling.h"
#include "companion_qol.h"
#include "stamina_qol.h"
#include "magic_lore.h"
#include "quest_item_guard.h"
#include "relic_class_loot.h"
#include "shop_overhaul.h"
#include "floating_damage.h"
#include "durability_qol.h"
#include "stackable_items.h"
#include "potion_hotkeys.h"
#include "graphics_enhancements.h"
#include "save_guard.h"
#include "camera_zoom.h"
#include "d3d8_hooks.h"

static HMODULE g_realD3D8 = nullptr;
static bool    g_modInitialized = false;

using PFN_DebugSetMute = void (WINAPI*)();
using PFN_ValidatePixelShader = HRESULT (WINAPI*)(const DWORD*, const void*, BOOL, char**);
using PFN_ValidateVertexShader = HRESULT (WINAPI*)(const DWORD*, const DWORD*, const void*, BOOL, char**);
using PFN_EnableMaxWinShim = HRESULT (WINAPI*)(BOOL);

static PFN_Direct3DCreate8      g_realDirect3DCreate8 = nullptr;
static PFN_DebugSetMute         g_realDebugSetMute = nullptr;
static PFN_ValidatePixelShader  g_realValidatePixelShader = nullptr;
static PFN_ValidateVertexShader g_realValidateVertexShader = nullptr;
static PFN_EnableMaxWinShim     g_realEnableMaxWinShim = nullptr;

static bool LoadRealSystemD3D8() {
    if (g_realD3D8) return true;
    wchar_t sysDir[MAX_PATH] = {0};
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) return false;

    wchar_t realPath[MAX_PATH] = {0};
    _snwprintf_s(realPath, MAX_PATH, _TRUNCATE, L"%s\\d3d8.dll", sysDir);

    g_realD3D8 = LoadLibraryW(realPath);
    if (!g_realD3D8) {
        LogError("Failed to load real system d3d8.dll from %ls (err=%lu)", realPath, GetLastError());
        return false;
    }

    g_realDirect3DCreate8      = reinterpret_cast<PFN_Direct3DCreate8>(GetProcAddress(g_realD3D8, "Direct3DCreate8"));
    g_realDebugSetMute         = reinterpret_cast<PFN_DebugSetMute>(GetProcAddress(g_realD3D8, "DebugSetMute"));
    g_realValidatePixelShader  = reinterpret_cast<PFN_ValidatePixelShader>(GetProcAddress(g_realD3D8, "ValidatePixelShader"));
    g_realValidateVertexShader = reinterpret_cast<PFN_ValidateVertexShader>(GetProcAddress(g_realD3D8, "ValidateVertexShader"));
    g_realEnableMaxWinShim     = reinterpret_cast<PFN_EnableMaxWinShim>(GetProcAddress(g_realD3D8, "Direct3D8EnableMaximizedWindowedModeShim"));
    return g_realDirect3DCreate8 != nullptr;
}

static void EnsureInitialized(HMODULE hSelf) {
    if (g_modInitialized) return;
    g_modInitialized = true;
    LoadModConfig(hSelf);
    LogInit();
    LogInfo("============================================================");
    LogInfo("Inquisitor Unofficial Remaster v1.1.1 (Native D3D8 Graphics Remaster + Memory Leak Fix + Display/Borderless/VSync + Full Skill, Spell, Enemy & Quest Fixes + Stackable Consumables + Potion Hotkeys + Durability & Shop Overhaul + Floating Damage + Zoom + UI Scaling + Gameplay QoL) loaded!");
    LogInfo("Config: Enabled=%d Borderless=%d(NativeRes=%d) VSync=%d LFH=%d SaveGuard=%d ZCombine2Fix=%d UncachedCharGfxFix=%d CacheBudgetFix=%d(%uMB) IdentFix=%d DivineStrikeFix=%d HeroSkillFixes=%d InqMagicAlign=%d SpellFixes=%d EnemyFixes=%d QuestFixes=%d Stackable=%d(Max=%u Pot=%d Scr=%d Bk=%d Gem=%d Ammo=%d Auto=%d) Durability=%d(Wear=%.2f DiffComp=%d Repair=%.2f Bugs=%d/%d/%d) Zoom=%d(%.2fx) UIScale=%d(Fixed=%.2f TargetH=%u) CompanionPortraitTalk=%d FastStaminaOOC=%d(%.2fx MoveRegen=%d) ForbiddenShops=%d ForbiddenAlign=%d(-%u/-%u/-%u) ProtectQuestItems=%d ClassRelics=%d ShopOverhaul=(NoRefresh=%d LvlUp=%d Min=%u Scale=%d Sort=%d)",
            g_config.enabled, g_config.borderlessFullscreen, g_config.borderlessUseNativeResolution, g_config.enableVSync,
            g_config.enableLFH, g_config.enableSaveGuard,
            g_config.fixZCombine2RefCountLeak, g_config.fixUncachedCharGfxTypeLeak,
            g_config.fixCacheBudgetFromRAM, g_config.cacheBudgetRAM_MB,
            g_config.fixIdentificationRank1Bug, g_config.fixDivineStrikeBugs,
            g_config.fixAllHeroSkillBugs, g_config.fixInquisitorialMagicAlignment,
            g_config.fixAllSpellBugs, g_config.fixAllEnemyBugs, g_config.fixAllQuestBugs,
            g_config.enableStackableConsumables, g_config.maxConsumableStack,
            g_config.stackPotions, g_config.stackScrolls, g_config.stackMagicBooks,
            g_config.stackGems, g_config.stackAmmoToMax, g_config.autoStackOnPickup,
            g_config.enableDurabilityRebalance, g_config.durabilityWearScale,
            g_config.compensateDifficultyWear, g_config.repairCostScale,
            g_config.fixArmorWearOnMiss, g_config.fixDoubleWeaponWearOnMiss, g_config.fixRepairTradingBug,
            g_config.enableCameraZoom, g_config.defaultZoom,
            g_config.enableUIScaling, g_config.uiScaleFixed, g_config.uiAutoTargetHeight,
            g_config.enableCompanionPortraitTalk,
            g_config.fastOutOfCombatStaminaRegen, g_config.outOfCombatStaminaRegenMultiplier,
            g_config.outOfCombatRegenWhileMoving,
            g_config.removeForbiddenMagicFromShops, g_config.forbiddenMagicAlignmentPenalty,
            g_config.forbiddenBookAlignmentPenalty, g_config.forbiddenScrollAlignmentPenalty,
            g_config.forbiddenCastAlignmentPenalty,
            g_config.protectQuestItemsFromDestroy, g_config.classTailoredUniqueItems,
            g_config.noShopRefreshOnTalk, g_config.shopRestockOnLevelUp,
            g_config.shopRestockMinutes, g_config.betterShopScaling, g_config.sortShopInventory);

    if (g_config.enabled) {
        EnginePatchesInit();
        SkillFixesInit();
        SpellFixesInit();
        EnemyFixesInit();
        QuestFixesInit();
        UIScalingInit();
        CompanionQoLInit();
        StaminaQoLInit();
        MagicLoreInit();
        QuestItemGuardInit();
        RelicClassLootInit();
        ShopOverhaulInit();
        FloatingDamageInit();
        DurabilityQoLInit();
        StackableItemsInit();
        PotionHotkeysInit();
        GraphicsEnhancementsInit();
        MemoryGuardInit();
        SaveGuardInit();
        D3D8HooksInit();
    }
}

extern "C" {

void* WINAPI Proxy_Direct3DCreate8(UINT SDKVersion) {
    if (!LoadRealSystemD3D8()) return nullptr;
    LogInfo("[D3D8] Direct3DCreate8(SDKVersion=%u) called.", SDKVersion);
    void* pD3D8 = g_realDirect3DCreate8(SDKVersion);
    if (pD3D8 && g_config.enabled) {
        D3D8HooksAttachToInterface(pD3D8);
    }
    return pD3D8;
}

void WINAPI Proxy_DebugSetMute() {
    if (LoadRealSystemD3D8() && g_realDebugSetMute) {
        g_realDebugSetMute();
    }
}

HRESULT WINAPI Proxy_ValidatePixelShader(const DWORD* a, const void* b, BOOL c, char** d) {
    if (LoadRealSystemD3D8() && g_realValidatePixelShader) {
        return g_realValidatePixelShader(a, b, c, d);
    }
    return E_FAIL;
}

HRESULT WINAPI Proxy_ValidateVertexShader(const DWORD* a, const DWORD* b, const void* c, BOOL d, char** e) {
    if (LoadRealSystemD3D8() && g_realValidateVertexShader) {
        return g_realValidateVertexShader(a, b, c, d, e);
    }
    return E_FAIL;
}

HRESULT WINAPI Proxy_Direct3D8EnableMaximizedWindowedModeShim(BOOL enable) {
    if (LoadRealSystemD3D8() && g_realEnableMaxWinShim) {
        return g_realEnableMaxWinShim(enable);
    }
    return E_FAIL;
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hinstDLL);
            EnsureInitialized(hinstDLL);
            break;
        case DLL_PROCESS_DETACH:
            if (g_modInitialized && lpvReserved == nullptr) {
                D3D8HooksShutdown();
                GraphicsEnhancementsShutdown();
                SaveGuardShutdown();
                MemoryGuardShutdown();
                PotionHotkeysShutdown();
                StackableItemsShutdown();
                DurabilityQoLShutdown();
                FloatingDamageShutdown();
                ShopOverhaulShutdown();
                RelicClassLootShutdown();
                QuestItemGuardShutdown();
                MagicLoreShutdown();
                StaminaQoLShutdown();
                CompanionQoLShutdown();
                UIScalingShutdown();
                QuestFixesShutdown();
                EnemyFixesShutdown();
                SpellFixesShutdown();
                SkillFixesShutdown();
                EnginePatchesShutdown();
                LogInfo("Inquisitor Mod unloaded cleanly.");
                LogShutdown();
            } else if (g_modInitialized) {
                // Process terminating: flush persisted zoom and final leak report safely
                CameraZoomFlushPersist();
                D3D8HooksDumpFullReport("Process Exit", true);
                LogShutdown();
            }
            if (g_realD3D8 && lpvReserved == nullptr) {
                FreeLibrary(g_realD3D8);
                g_realD3D8 = nullptr;
            }
            break;
    }
    return TRUE;
}
