#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

struct ModConfig {
    // General
    bool enabled = true;
    bool enableLFH = true;
    bool fixGlobalMemoryStatus = true;
    bool fixAvailableTextureMem = true;
    UINT clampedTextureMemMB = 512; // Safe value for legacy D3D8 engines

    // Display (Borderless Fullscreen & VSync)
    bool borderlessFullscreen = true;          // Start in true Borderless Fullscreen window (instant Alt+Tab, no DX8 device loss)
    bool borderlessUseNativeResolution = true; // Use the monitor's native resolution for Borderless Fullscreen
    bool enableVSync = true;                   // Synchronize Present() to monitor refresh rate (COPY_VSYNC/DWM in Borderless, INTERVAL_ONE in Exclusive)

    // Native D3D8 Graphics Enhancements (Phase 15 - World-only ps_1_4 shaders, Bilinear + Anti-Magenta Dilation, Clean Motion)
    bool  enableGraphicsEnhancements = true;   // Master switch for all native graphics enhancements
    UINT  graphicsToggleKey = VK_F8;           // Live Before/After toggle hotkey in-game (default: F8 = 119; Shift+F8 = cycle presets)
    UINT  graphicsPreset = 0;                  // 0=Gothic Remaster (uses INI values), 1=Dark Inquisitor, 2=Crisp Classic, 3=Cold Moonlit
    bool  worldBilinearFiltering = true;       // Smooth LINEAR filtering on world sprites/tiles (UI stays razor-sharp POINT)
    bool  antiMagentaEdgeDilation = true;      // Dilate opaque neighbor RGB into transparent (A=0) texels to eliminate magenta halos
    bool  disableMotionBlurGhosting = true;    // Remove vanilla 50% previous-frame ghosting (WantMotionBlur) while keeping RTT fast path
    bool  optimizeVertexBufferBatching = true; // Raise vanilla 32-vertex VB flush limit to reduce draw-call overhead
    UINT  vertexBufferBatchSize = 1024;        // Vertices per VB flush (32..4096, default 1024)
    bool  enablePostProcessing = true;         // Native D3D8 ps_1_4 GPU post-processing pass (World-only, UI/fonts untouched!)
    bool  enableEdgeAA = true;                 // Edge-aware silhouette anti-aliasing & zoom-out anti-shimmering pass
    float edgeAAStrength = 0.40f;              // Edge AA strength (0.00..1.00, default 0.40)
    bool  enableSharpening = true;             // 5-tap adaptive unsharp-mask world sharpening
    float sharpenStrength = 0.45f;             // Sharpening strength (0.00..1.00, default 0.45)
    bool  enableBloom = true;                  // Multi-pass soft bloom on torches, fire, spells, and glowing runes
    bool  enableDualScaleBloom = true;         // Dual-scale bloom (1/4 tight core + 1/8 wide atmospheric halo)
    float bloomThreshold = 0.62f;              // Luminance threshold for bloom extraction (0.25..0.95, default 0.62)
    float bloomIntensity = 0.35f;              // Soft bloom additive intensity (0.00..1.00, default 0.35)
    float contrastStrength = 0.28f;            // Cubic S-curve gothic contrast (-0.50..0.95, zero black crush, default 0.28)
    float vibranceBoost = 0.16f;               // Perceptual luma-preserving saturation boost (-0.50..0.85, default 0.16)
    bool  enableVignette = true;               // Smooth radial gothic edge vignette
    float vignetteStrength = 0.18f;            // Vignette edge darkening (0.00..0.45, default 0.18)
    float gothicWarmTint = 0.04f;              // Subtle color temperature cast (-0.15 cool .. 0.00 neutral .. +0.15 warm, default 0.04)
    bool  enableDynamicLantern = true;         // Warm radial Inquisitor lantern light that activates automatically at night & in dungeons
    float lanternStrength = 0.34f;             // Dynamic night/dungeon lantern intensity (0.00..0.60, default 0.34)
    bool  lanternFlicker = true;               // Subtle organic candle/torch flicker on the dynamic lantern

    // Engine Root-Cause Fixes (Phase 3 - verified via Ghidra on Inquisitor.exe v1.10.18)
    bool fixZCombine2RefCountLeak = true;
    bool fixUncachedCharGfxTypeLeak = true;
    bool fixCacheBudgetFromRAM = true;
    UINT cacheBudgetRAM_MB = 384; // Reported dwTotalPhys to FUN_0049a4a0 -> 40%/10%/20% = ~134/33/67 MB raw caches
    bool fixIdentificationRank1Bug = true; // Fixes FUN_0047dfc0 checking rank <= 1 instead of rank == 0 (Rank 1 dead)
    bool fixDivineStrikeBugs = true;       // Fixes FUN_0043d680 Rank 3 (defLvl-defLvl==0) & Rank 4 stun overwrite
    bool fixAllHeroSkillBugs = true;       // Phase 7: Fixes Defense R4 freeze/death, Shield Use R2/R3, Enemy Est R3, Holy Aura R1/R2, Flagellantism R4, Wisdom R3, Ambush R3, Stealth R2/R4, Stealing R3, Thieving R2
    bool fixInquisitorialMagicAlignment = true; // Aligns Inquisitorial Magic (0x49) with Good alignment alongside Divine/True Faith/Miracles
    bool fixAllSpellBugs = true;           // Phase 9: Fixes all 22 spell bugs & description mismatches across all 70 spells
    bool fixAllEnemyBugs = true;           // Phase 10: Fixes all enemy AI/engine bugs & CharType/chtdesc data bugs
    bool fixAllQuestBugs = true;           // Phase 12: Fixes Paladin/Thief quest ID mismatches, OOB teleports/spawns, broken script conds, missing quest items & Notes.txt bugs

    // Camera Zoom (Phase 4 - native MapView projection zoom)
    bool  enableCameraZoom = true;
    float defaultZoom = 1.50f;
    bool  rememberLastZoom = true;
    float lastZoom = 0.0f; // 0.0 = not yet saved -> use defaultZoom
    float minZoom = 0.75f;
    float maxZoom = 2.50f;
    float zoomStep = 0.125f;
    bool  enableCtrlMouseWheel = true;
    bool  showZoomToast = true;

    // UI Scaling (Phase 5 - automatic resolution-aware widescreen UI scaling)
    bool  enableUIScaling = true;
    float uiScaleFixed = 0.0f;         // 0.0 = Auto (based on screenHeight / uiAutoTargetHeight)
    UINT  uiAutoTargetHeight = 900;    // Target logical UI height in Auto mode (min 768)

    // Gameplay QoL (Phase 6)
    bool  enableCompanionPortraitTalk = true; // Block world-click talk on companions; left-click their portrait instead
    bool  fastOutOfCombatStaminaRegen = true; // Boost stamina regen when no hostile enemies are on screen / in combat
    float outOfCombatStaminaRegenMultiplier = 3.0f; // 3.0x -> ~33s full refill (vanilla 1.0x = 100s)
    bool  outOfCombatRegenWhileMoving = true; // Also regenerate stamina while walking/running out of combat

    // Lore & Magic Consistency (Phase 6C)
    bool  removeForbiddenMagicFromShops = true;     // Remove Heretical/Pagan/Infernal books & scrolls from all shops (loot-only)
    bool  forbiddenMagicAlignmentPenalty = true;    // Lower hero Alignment (-50..+50) when learning/casting forbidden magic
    UINT  forbiddenBookAlignmentPenalty = 15;       // Alignment drop when learning a forbidden Magic Book
    UINT  forbiddenScrollAlignmentPenalty = 5;      // Alignment drop when learning a forbidden Spell Scroll
    UINT  forbiddenCastAlignmentPenalty = 2;        // Alignment drop when casting a forbidden Spell

    // Quest Item Softlock Protection (Phase 6D)
    bool  protectQuestItemsFromDestroy = true;      // Prevent manual destruction of quest items & keys (preserves ScriptDestroy items)

    // Class-Tailored Deterministic Unique/Relic Items (Phase 6E)
    bool  classTailoredUniqueItems = true;          // Deterministic class-appropriate bonuses on all 74 unique/relic items

    // Persistent, Scaled & Organized Shops (Phase 6F)
    bool  noShopRefreshOnTalk = true;               // Prevent wiping/re-rolling vendor stock on every dialogue
    bool  shopRestockOnLevelUp = true;              // Restock vendor when hero levels up
    UINT  shopRestockMinutes = 30;                  // Also restock after N real minutes (0 = disable timer)
    bool  betterShopScaling = true;                 // Scale shop item tiers & enchantments with hero + city/vendor level
    bool  sortShopInventory = true;                 // Sort restocked shop inventory cleanly by category & value

    // High-Visibility Floating Combat Text & Critical Hits (Phase 8)
    bool  enhanceFloatingDamage = true;             // Bigger, outlined floating combat numbers with clear Crit distinction
    float floatingDamageNormalScale = 1.25f;        // Font scale for normal hits & healing (vanilla = 1.00)
    float floatingDamageCritScale = 1.45f;          // Font scale for Critical Hits (vanilla = 1.00)
    bool  floatingDamageShowCritLabel = true;       // Show "CRIT! -68" (1) or "-68!" (0) on Critical Hits
    bool  floatingDamageDrawOutline = true;         // Crisp black outline + drop-shadow around floating numbers
    bool  floatingDamageElementalColors = true;     // Distinct colors for Fire/Frost/Lightning/Poison damage
    UINT  floatingDamageNormalDurationMs = 1800;    // Display duration for normal hits & healing (vanilla = 1500ms)
    UINT  floatingDamageCritDurationMs = 2200;      // Display duration for Critical Hits (vanilla = 1500ms)

    // Equipment Durability & Shop Repair Fixes / Rebalance (Phase 11)
    bool  enableDurabilityRebalance = true;         // Master switch for durability bugfixes & repair cost rebalance
    bool  fixArmorWearOnMiss = true;                // Armor/shield/helm/boots/gloves only degrade on confirmed HIT (never on miss/dodge)
    bool  fixDoubleWeaponWearOnMiss = true;         // Remove duplicate melee weapon wear roll on missed swings
    bool  fixRepairTradingBug = true;               // Fix inverted Trading/disposition formula (now discounts repair up to 50% off)
    float durabilityWearScale = 0.50f;              // Base wear multiplier (0.50 = 2x slower decay, 0.00 = indestructible, 1.00 = vanilla)
    bool  compensateDifficultyWear = true;          // Auto-halve wear per hit on Hard/Inquisitor (compensates 2x enemy HP)
    float repairCostScale = 0.40f;                  // Shop repair price multiplier (0.40 = 60% cheaper + magic inflation soft-cap)

    // Stackable Consumables, Ammo & Gems (Phase 13)
    bool  enableStackableConsumables = true;        // Master switch for stackable consumables, ammo & gems
    UINT  maxConsumableStack = 99;                  // Max stack size (1..255, default 99)
    bool  stackPotions = true;                      // Stack identical Potions (Type 3) up to maxConsumableStack
    bool  stackScrolls = true;                      // Stack identical Spell Scrolls (Type 16) up to maxConsumableStack
    bool  stackMagicBooks = true;                   // Stack identical Magic Books (Type 15) up to maxConsumableStack
    bool  stackGems = true;                         // Stack non-quest sellable Gems (Type 14, flags & 6 == 0) up to maxConsumableStack
    bool  stackAmmoToMax = true;                    // Raise Arrows (50->99) & Throwing Weapons (30->99) stack cap (preserves vanilla loot drop counts)
    bool  autoStackOnPickup = true;                 // Auto-merge into existing Quickbar/Quiver/Inventory stacks before using empty slots

    // Dedicated Potion Hotkeys (Phase 14)
    bool  enablePotionHotkeys = true;               // Master switch for dedicated Health/Stamina/Mana potion hotkeys
    UINT  healthPotionKey = VK_NUMPAD1;             // Default: Numpad 1 (97) -> Health Potion
    UINT  staminaPotionKey = VK_NUMPAD2;            // Default: Numpad 2 (98) -> Stamina Potion
    UINT  manaPotionKey = VK_NUMPAD3;               // Default: Numpad 3 (99) -> Mana Potion
    bool  potionHotkeyPreferStrongest = true;       // When drinking from backpack, prefer highest quality (1) or lowest (0)
    bool  disableNumpadMovement = true;             // Disable vanilla Numpad 1-9 directional character movement
    bool  blockPotionWhenFull = true;               // Prevent wasting Health/Stamina/Mana potions when the bar is already 100% full

    // Memory thresholds (MB of free virtual address space)
    UINT warnFreeVirtualMB = 700;
    UINT criticalFreeVirtualMB = 350;
    UINT autoEvictFreeVirtualMB = 550;
    bool autoEvictOnOOM = true;
    UINT autoEvictCooldownMs = 15000;

    // HUD & Alerts
    bool showHudByDefault = true;
    UINT hudToggleKey = VK_F10;
    UINT manualDumpAndEvictKey = VK_F11;
    bool audioAlertOnCritical = true;

    // Save Guard
    bool enableSaveGuard = true;
    UINT maxBackupsPerFile = 10;
    bool alertOnSaveDuringRisk = true;

    // Leak Profiler
    bool enableHeapProfiler = true;
    bool enableD3DProfiler = true;
    UINT telemetryIntervalSec = 60;
    UINT heapTrackMinBytes = 64; // Track individual blocks >= 64 bytes (all allocs still counted per callsite!)
};

extern ModConfig g_config;

void LoadModConfig(HMODULE hSelfModule);
void GetModDirectoryW(wchar_t* outBuf, size_t outChars);
void SaveLastZoomToIni(float zoom);
