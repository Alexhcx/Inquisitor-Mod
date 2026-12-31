#include "config.h"
#include <cwchar>

ModConfig g_config;
static wchar_t g_modDir[MAX_PATH] = {0};
static wchar_t g_iniPath[MAX_PATH] = {0};
static wchar_t g_statePath[MAX_PATH] = {0};

void GetModDirectoryW(wchar_t* outBuf, size_t outChars) {
    if (outBuf && outChars > 0) {
        wcsncpy_s(outBuf, outChars, g_modDir, _TRUNCATE);
    }
}

static bool ReadIniBool(const wchar_t* section, const wchar_t* key, bool defVal, const wchar_t* path) {
    return GetPrivateProfileIntW(section, key, defVal ? 1 : 0, path) != 0;
}

static UINT ReadIniUint(const wchar_t* section, const wchar_t* key, UINT defVal, const wchar_t* path) {
    return GetPrivateProfileIntW(section, key, static_cast<INT>(defVal), path);
}

// Pure locale-independent float parser (never affected by Windows regional decimal settings)
static float ReadIniFloat(const wchar_t* section, const wchar_t* key, float defVal, const wchar_t* path) {
    wchar_t buf[64] = {0};
    DWORD n = GetPrivateProfileStringW(section, key, L"", buf, 64, path);
    if (n == 0 || buf[0] == L'\0') return defVal;

    const wchar_t* p = buf;
    while (*p == L' ' || *p == L'\t') ++p;

    bool neg = false;
    if (*p == L'-') {
        neg = true;
        ++p;
    } else if (*p == L'+') {
        ++p;
    }

    double val = 0.0;
    bool hasDigits = false;
    while (*p >= L'0' && *p <= L'9') {
        val = val * 10.0 + static_cast<double>(*p - L'0');
        hasDigits = true;
        ++p;
    }

    if (*p == L'.' || *p == L',') {
        ++p;
        double frac = 0.1;
        while (*p >= L'0' && *p <= L'9') {
            val += static_cast<double>(*p - L'0') * frac;
            frac *= 0.1;
            hasDigits = true;
            ++p;
        }
    }

    if (!hasDigits) return defVal;
    return static_cast<float>(neg ? -val : val);
}

void SaveLastZoomToIni(float zoom) {
    if (!g_config.rememberLastZoom) return;
    if (g_iniPath[0] == L'\0' && g_statePath[0] == L'\0') return;
    if (zoom < 0.50f) zoom = 0.50f;
    if (zoom > 4.00f) zoom = 4.00f;

    // Format using integer arithmetic so decimal separator is always '.' regardless of locale
    int millis = static_cast<int>(zoom * 1000.0f + 0.5f);
    int whole  = millis / 1000;
    int frac   = millis % 1000;
    wchar_t buf[32] = {0};
    _snwprintf_s(buf, 32, _TRUNCATE, L"%d.%03d", whole, frac);

    if (g_statePath[0] != L'\0') {
        WritePrivateProfileStringW(L"CameraZoom", L"LastZoom", buf, g_statePath);
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, g_statePath); // flush Windows INI cache
    }
    if (g_iniPath[0] != L'\0') {
        WritePrivateProfileStringW(L"CameraZoom", L"LastZoom", buf, g_iniPath);
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, g_iniPath);
    }
}

void LoadModConfig(HMODULE hSelfModule) {
    wchar_t dllPath[MAX_PATH] = {0};
    GetModuleFileNameW(hSelfModule, dllPath, MAX_PATH);

    wcsncpy_s(g_modDir, MAX_PATH, dllPath, _TRUNCATE);
    wchar_t* lastSlash = wcsrchr(g_modDir, L'\\');
    if (lastSlash) {
        *lastSlash = L'\0';
    }

    _snwprintf_s(g_iniPath, MAX_PATH, _TRUNCATE, L"%s\\InquisitorMod.ini", g_modDir);
    _snwprintf_s(g_statePath, MAX_PATH, _TRUNCATE, L"%s\\InquisitorMod.state", g_modDir);
    const wchar_t* iniPath = g_iniPath;

    g_config.enabled                 = ReadIniBool(L"General", L"Enabled", true, iniPath);
    g_config.enableLFH               = ReadIniBool(L"General", L"EnableLowFragmentationHeap", true, iniPath);
    g_config.fixGlobalMemoryStatus   = ReadIniBool(L"General", L"FixGlobalMemoryStatus", true, iniPath);
    g_config.fixAvailableTextureMem  = ReadIniBool(L"General", L"FixAvailableTextureMem", true, iniPath);
    g_config.clampedTextureMemMB     = ReadIniUint(L"General", L"ClampedTextureMemMB", 512, iniPath);

    g_config.borderlessFullscreen          = ReadIniBool(L"Display", L"BorderlessFullscreen", true, iniPath);
    g_config.borderlessUseNativeResolution = ReadIniBool(L"Display", L"BorderlessUseNativeResolution", true, iniPath);
    g_config.enableVSync                   = ReadIniBool(L"Display", L"EnableVSync", true, iniPath);

    g_config.enableGraphicsEnhancements    = ReadIniBool(L"Graphics", L"Enabled", true, iniPath);
    g_config.graphicsToggleKey             = ReadIniUint(L"Graphics", L"ToggleKeyVK", VK_F8, iniPath);
    g_config.graphicsPreset                = ReadIniUint(L"Graphics", L"Preset", 0, iniPath);
    g_config.worldBilinearFiltering        = ReadIniBool(L"Graphics", L"WorldBilinearFiltering", true, iniPath);
    g_config.antiMagentaEdgeDilation       = ReadIniBool(L"Graphics", L"AntiMagentaEdgeDilation", true, iniPath);
    g_config.disableMotionBlurGhosting     = ReadIniBool(L"Graphics", L"DisableMotionBlurGhosting", true, iniPath);
    g_config.optimizeVertexBufferBatching  = ReadIniBool(L"Graphics", L"OptimizeVertexBufferBatching", true, iniPath);
    g_config.vertexBufferBatchSize         = ReadIniUint(L"Graphics", L"VertexBufferBatchSize", 1024, iniPath);
    g_config.enablePostProcessing          = ReadIniBool(L"Graphics", L"EnablePostProcessing", true, iniPath);
    g_config.enableEdgeAA                  = ReadIniBool(L"Graphics", L"EnableEdgeAA", true, iniPath);
    g_config.edgeAAStrength                = ReadIniFloat(L"Graphics", L"EdgeAAStrength", 0.40f, iniPath);
    g_config.enableSharpening              = ReadIniBool(L"Graphics", L"EnableSharpening", true, iniPath);
    g_config.sharpenStrength               = ReadIniFloat(L"Graphics", L"SharpenStrength", 0.45f, iniPath);
    g_config.enableBloom                   = ReadIniBool(L"Graphics", L"EnableBloom", true, iniPath);
    g_config.enableDualScaleBloom          = ReadIniBool(L"Graphics", L"EnableDualScaleBloom", true, iniPath);
    g_config.bloomThreshold                = ReadIniFloat(L"Graphics", L"BloomThreshold", 0.62f, iniPath);
    g_config.bloomIntensity                = ReadIniFloat(L"Graphics", L"BloomIntensity", 0.35f, iniPath);
    g_config.contrastStrength              = ReadIniFloat(L"Graphics", L"ContrastStrength", 0.28f, iniPath);
    g_config.vibranceBoost                 = ReadIniFloat(L"Graphics", L"VibranceBoost", 0.16f, iniPath);
    g_config.enableVignette                = ReadIniBool(L"Graphics", L"EnableVignette", true, iniPath);
    g_config.vignetteStrength              = ReadIniFloat(L"Graphics", L"VignetteStrength", 0.18f, iniPath);
    g_config.gothicWarmTint                = ReadIniFloat(L"Graphics", L"GothicWarmTint", 0.04f, iniPath);
    g_config.enableDynamicLantern          = ReadIniBool(L"Graphics", L"EnableDynamicLantern", true, iniPath);
    g_config.lanternStrength               = ReadIniFloat(L"Graphics", L"LanternStrength", 0.34f, iniPath);
    g_config.lanternFlicker                = ReadIniBool(L"Graphics", L"LanternFlicker", true, iniPath);

    g_config.fixZCombine2RefCountLeak   = ReadIniBool(L"EngineFixes", L"FixZCombine2RefCountLeak", true, iniPath);
    g_config.fixUncachedCharGfxTypeLeak = ReadIniBool(L"EngineFixes", L"FixUncachedCharGfxTypeLeak", true, iniPath);
    g_config.fixCacheBudgetFromRAM      = ReadIniBool(L"EngineFixes", L"FixCacheBudgetFromRAM", true, iniPath);
    g_config.cacheBudgetRAM_MB          = ReadIniUint(L"EngineFixes", L"CacheBudgetRAM_MB", 384, iniPath);
    g_config.fixIdentificationRank1Bug       = ReadIniBool(L"EngineFixes", L"FixIdentificationRank1Bug", true, iniPath);
    g_config.fixDivineStrikeBugs             = ReadIniBool(L"EngineFixes", L"FixDivineStrikeBugs", true, iniPath);
    g_config.fixAllHeroSkillBugs             = ReadIniBool(L"EngineFixes", L"FixAllHeroSkillBugs", true, iniPath);
    g_config.fixInquisitorialMagicAlignment  = ReadIniBool(L"EngineFixes", L"FixInquisitorialMagicAlignment", true, iniPath);
    g_config.fixAllSpellBugs                 = ReadIniBool(L"EngineFixes", L"FixAllSpellBugs", true, iniPath);
    g_config.fixAllEnemyBugs                 = ReadIniBool(L"EngineFixes", L"FixAllEnemyBugs", true, iniPath);
    g_config.fixAllQuestBugs                 = ReadIniBool(L"EngineFixes", L"FixAllQuestBugs", true, iniPath);

    g_config.enableCameraZoom           = ReadIniBool(L"CameraZoom", L"Enabled", true, iniPath);
    g_config.defaultZoom                = ReadIniFloat(L"CameraZoom", L"DefaultZoom", 1.50f, iniPath);
    g_config.rememberLastZoom           = ReadIniBool(L"CameraZoom", L"RememberLastZoom", true, iniPath);
    {
        // Prefer dedicated InquisitorMod.state (survives INI replacements during mod updates),
        // falling back to LastZoom inside InquisitorMod.ini for backward compatibility.
        float stateZoom = ReadIniFloat(L"CameraZoom", L"LastZoom", 0.0f, g_statePath);
        float iniZoom   = ReadIniFloat(L"CameraZoom", L"LastZoom", 0.0f, iniPath);
        g_config.lastZoom = (stateZoom > 0.01f) ? stateZoom : iniZoom;
    }
    g_config.minZoom                    = ReadIniFloat(L"CameraZoom", L"MinZoom", 0.75f, iniPath);
    g_config.maxZoom                    = ReadIniFloat(L"CameraZoom", L"MaxZoom", 2.50f, iniPath);
    g_config.zoomStep                   = ReadIniFloat(L"CameraZoom", L"ZoomStep", 0.125f, iniPath);
    g_config.enableCtrlMouseWheel       = ReadIniBool(L"CameraZoom", L"EnableCtrlMouseWheel", true, iniPath);
    g_config.showZoomToast              = ReadIniBool(L"CameraZoom", L"ShowZoomToast", true, iniPath);

    g_config.enableUIScaling            = ReadIniBool(L"UIScaling", L"Enabled", true, iniPath);
    g_config.uiScaleFixed               = ReadIniFloat(L"UIScaling", L"UIScale", 0.0f, iniPath);
    g_config.uiAutoTargetHeight         = ReadIniUint(L"UIScaling", L"AutoTargetHeight", 900, iniPath);

    g_config.enableCompanionPortraitTalk       = ReadIniBool(L"GameplayQoL", L"CompanionPortraitTalk", true, iniPath);
    g_config.fastOutOfCombatStaminaRegen       = ReadIniBool(L"GameplayQoL", L"FastOutOfCombatStaminaRegen", true, iniPath);
    g_config.outOfCombatStaminaRegenMultiplier = ReadIniFloat(L"GameplayQoL", L"OutOfCombatStaminaRegenMultiplier", 3.0f, iniPath);
    g_config.outOfCombatRegenWhileMoving       = ReadIniBool(L"GameplayQoL", L"OutOfCombatRegenWhileMoving", true, iniPath);

    g_config.removeForbiddenMagicFromShops     = ReadIniBool(L"GameplayQoL", L"RemoveForbiddenMagicFromShops", true, iniPath);
    g_config.forbiddenMagicAlignmentPenalty    = ReadIniBool(L"GameplayQoL", L"ForbiddenMagicAlignmentPenalty", true, iniPath);
    g_config.forbiddenBookAlignmentPenalty     = ReadIniUint(L"GameplayQoL", L"ForbiddenBookAlignmentPenalty", 15, iniPath);
    g_config.forbiddenScrollAlignmentPenalty   = ReadIniUint(L"GameplayQoL", L"ForbiddenScrollAlignmentPenalty", 5, iniPath);
    g_config.forbiddenCastAlignmentPenalty     = ReadIniUint(L"GameplayQoL", L"ForbiddenCastAlignmentPenalty", 2, iniPath);
    g_config.protectQuestItemsFromDestroy      = ReadIniBool(L"GameplayQoL", L"ProtectQuestItemsFromDestroy", true, iniPath);
    g_config.classTailoredUniqueItems          = ReadIniBool(L"GameplayQoL", L"ClassTailoredUniqueItems", true, iniPath);

    g_config.noShopRefreshOnTalk               = ReadIniBool(L"GameplayQoL", L"NoShopRefreshOnTalk", true, iniPath);
    g_config.shopRestockOnLevelUp              = ReadIniBool(L"GameplayQoL", L"ShopRestockOnLevelUp", true, iniPath);
    g_config.shopRestockMinutes                = ReadIniUint(L"GameplayQoL", L"ShopRestockMinutes", 30, iniPath);
    g_config.betterShopScaling                 = ReadIniBool(L"GameplayQoL", L"BetterShopScaling", true, iniPath);
    g_config.sortShopInventory                 = ReadIniBool(L"GameplayQoL", L"SortShopInventory", true, iniPath);

    g_config.enhanceFloatingDamage             = ReadIniBool(L"FloatingDamage", L"Enabled", true, iniPath);
    g_config.floatingDamageNormalScale         = ReadIniFloat(L"FloatingDamage", L"NormalScale", 1.25f, iniPath);
    g_config.floatingDamageCritScale           = ReadIniFloat(L"FloatingDamage", L"CritScale", 1.45f, iniPath);
    g_config.floatingDamageShowCritLabel       = ReadIniBool(L"FloatingDamage", L"ShowCritLabel", true, iniPath);
    g_config.floatingDamageDrawOutline         = ReadIniBool(L"FloatingDamage", L"DrawTextOutline", true, iniPath);
    g_config.floatingDamageElementalColors     = ReadIniBool(L"FloatingDamage", L"ElementalDamageColors", true, iniPath);
    g_config.floatingDamageNormalDurationMs    = ReadIniUint(L"FloatingDamage", L"NormalDurationMs", 1800, iniPath);
    g_config.floatingDamageCritDurationMs      = ReadIniUint(L"FloatingDamage", L"CritDurationMs", 2200, iniPath);

    g_config.enableDurabilityRebalance         = ReadIniBool(L"Durability", L"Enabled", true, iniPath);
    g_config.fixArmorWearOnMiss                = ReadIniBool(L"Durability", L"FixArmorWearOnMiss", true, iniPath);
    g_config.fixDoubleWeaponWearOnMiss         = ReadIniBool(L"Durability", L"FixDoubleWeaponWearOnMiss", true, iniPath);
    g_config.fixRepairTradingBug               = ReadIniBool(L"Durability", L"FixRepairTradingBug", true, iniPath);
    g_config.durabilityWearScale               = ReadIniFloat(L"Durability", L"DurabilityWearScale", 0.50f, iniPath);
    g_config.compensateDifficultyWear          = ReadIniBool(L"Durability", L"CompensateDifficultyWear", true, iniPath);
    g_config.repairCostScale                   = ReadIniFloat(L"Durability", L"RepairCostScale", 0.40f, iniPath);

    g_config.enableStackableConsumables        = ReadIniBool(L"StackableItems", L"Enabled", true, iniPath);
    g_config.maxConsumableStack                = ReadIniUint(L"StackableItems", L"MaxStackSize", 99, iniPath);
    g_config.stackPotions                      = ReadIniBool(L"StackableItems", L"StackPotions", true, iniPath);
    g_config.stackScrolls                      = ReadIniBool(L"StackableItems", L"StackScrolls", true, iniPath);
    g_config.stackMagicBooks                   = ReadIniBool(L"StackableItems", L"StackMagicBooks", true, iniPath);
    g_config.stackGems                         = ReadIniBool(L"StackableItems", L"StackGems", true, iniPath);
    g_config.stackAmmoToMax                    = ReadIniBool(L"StackableItems", L"StackAmmoToMax", true, iniPath);
    g_config.autoStackOnPickup                 = ReadIniBool(L"StackableItems", L"AutoStackOnPickup", true, iniPath);

    g_config.enablePotionHotkeys               = ReadIniBool(L"PotionHotkeys", L"Enabled", true, iniPath);
    g_config.healthPotionKey                   = ReadIniUint(L"PotionHotkeys", L"HealthKeyVK", VK_NUMPAD1, iniPath);
    g_config.staminaPotionKey                  = ReadIniUint(L"PotionHotkeys", L"StaminaKeyVK", VK_NUMPAD2, iniPath);
    g_config.manaPotionKey                     = ReadIniUint(L"PotionHotkeys", L"ManaKeyVK", VK_NUMPAD3, iniPath);
    g_config.potionHotkeyPreferStrongest       = ReadIniBool(L"PotionHotkeys", L"PreferStrongest", true, iniPath);
    g_config.disableNumpadMovement             = ReadIniBool(L"PotionHotkeys", L"DisableNumpadMovement", true, iniPath);
    g_config.blockPotionWhenFull               = ReadIniBool(L"PotionHotkeys", L"BlockPotionWhenFull", true, iniPath);

    g_config.warnFreeVirtualMB       = ReadIniUint(L"Memory", L"WarnFreeVirtualMB", 700, iniPath);
    g_config.criticalFreeVirtualMB   = ReadIniUint(L"Memory", L"CriticalFreeVirtualMB", 350, iniPath);
    g_config.autoEvictFreeVirtualMB  = ReadIniUint(L"Memory", L"AutoEvictFreeVirtualMB", 550, iniPath);
    g_config.autoEvictOnOOM          = ReadIniBool(L"Memory", L"AutoEvictOnOOM", true, iniPath);
    g_config.autoEvictCooldownMs     = ReadIniUint(L"Memory", L"AutoEvictCooldownMs", 15000, iniPath);

    g_config.showHudByDefault        = ReadIniBool(L"HUD", L"ShowByDefault", true, iniPath);
    g_config.hudToggleKey            = ReadIniUint(L"HUD", L"ToggleKeyVK", VK_F10, iniPath);
    g_config.manualDumpAndEvictKey   = ReadIniUint(L"HUD", L"DumpAndEvictKeyVK", VK_F11, iniPath);
    g_config.audioAlertOnCritical    = ReadIniBool(L"HUD", L"AudioAlertOnCritical", true, iniPath);

    g_config.enableSaveGuard         = ReadIniBool(L"SaveGuard", L"Enabled", true, iniPath);
    g_config.maxBackupsPerFile       = ReadIniUint(L"SaveGuard", L"MaxBackupsPerFile", 10, iniPath);
    g_config.alertOnSaveDuringRisk   = ReadIniBool(L"SaveGuard", L"AlertOnSaveDuringRisk", true, iniPath);

    g_config.enableHeapProfiler      = ReadIniBool(L"Profiler", L"EnableHeapProfiler", true, iniPath);
    g_config.enableD3DProfiler       = ReadIniBool(L"Profiler", L"EnableD3DProfiler", true, iniPath);
    g_config.telemetryIntervalSec    = ReadIniUint(L"Profiler", L"TelemetryIntervalSec", 60, iniPath);
    g_config.heapTrackMinBytes       = ReadIniUint(L"Profiler", L"HeapTrackMinBytes", 64, iniPath);
}
