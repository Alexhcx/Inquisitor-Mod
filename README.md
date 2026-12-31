# Inquisitor Unofficial Remaster (`v1.1.1`)

A native 32-bit C++ `d3d8.dll` proxy mod for **Inquisitor** (Cinemax, Steam `v1.10.18`).

All fixes and enhancements are applied **purely in memory at runtime** with exact byte-signature verification — zero `.dat` archives or game files are modified, and every single feature can be toggled or tuned in `InquisitorMod.ini`.

---

## Highlights & Feature Summary

### 1. Stability, Memory Leak Elimination & Save Protection
- **ZCombine2 Texture Leak Fix (`FixZCombine2RefCountLeak`):** Eliminates the permanent `+1 refCount` leak on every composited character sprite so managed D3D8 textures are properly freed.
- **Weapon-Swap / Equipment Leak Fix (`FixUncachedCharGfxTypeLeak`):** Fixes `CharGfxType::m_bNotCached` so switching weapons (`W`) or equipment no longer leaks thousands of textures.
- **Modern RAM Cache Budget Fix (`FixCacheBudgetFromRAM`):** Caps the RAM value reported to the engine's internal 70%-of-RAM sprite cache formula (`CacheBudgetRAM_MB=384`) so native cache eviction keeps 32-bit virtual memory flat during long sessions.
- **Low Fragmentation Heap (LFH) & D3D8 OOM Recovery:** Enables Windows LFH, clamps `GetAvailableTextureMem()` to prevent 32-bit overflows, and automatically runs `ResourceManagerDiscardBytes(0)` + retry on OOM.
- **Save Guard (`[SaveGuard]`):** Automatically creates rotating backups (up to 10 copies per slot) in `Documents\Inquisitor_SaveGames\_InquisitorMod_Backups\` before the game overwrites saves or autosaves, with HUD/audio warnings if memory is ever at risk.

### 2. Native Direct3D 8.1 Graphics Remaster (`[Graphics]`)
- **World-Only Native GPU Post-Processing (`ps_1_4`):** Runs directly inside `d3d8.dll` between world rendering and UI rendering — zero external wrappers (no ReShade/`d3d8to9` needed), keeping HUD, portraits, inventory, dialogue, and fonts 100% crisp and untouched.
- **Bilinear World Filtering + Anti-Magenta Edge Dilation (`WorldBilinearFiltering`, `AntiMagentaEdgeDilation`):** Smooths blocky zoomed world tiles and sprites (`D3DTEXF_LINEAR` + `MAXANISOTROPY=8`) while dilating opaque neighbor RGB into transparent (`A=0`) pixels across file-loaded, color-keyed, and `ZCombine2`/`ZCombine1` dynamic character textures — eliminating magenta (`#FF00FF` / `0x7C1F`) outlines even at maximum `2.50x` zoom.
- **Motion Blur Ghosting Removal (`DisableMotionBlurGhosting`):** Removes the vanilla 50% previous-frame ghosting smear (`WantMotionBlur=1`) while keeping the zero-copy RenderTarget fast path active.
- **Edge-Aware Silhouette Anti-Aliasing & Zoom-Out Anti-Shimmer (`EnableEdgeAA`):** Smooths jagged 1-pixel silhouette staircases without blurring interior stone/armor detail, and automatically adapts when zoomed out (`< 1.0x`) to suppress terrain and roof shimmering.
- **Dual-Scale Soft Bloom (`EnableBloom`, `EnableDualScaleBloom`):** Combines a `1/4`-res tight core with a `1/8`-res wide atmospheric halo so torches, campfires, fireballs, lightning, and divine spells glow naturally over dark environments.
- **Adaptive Sharpening, Cubic S-Curve Contrast & Vibrance:** 5-tap unsharp-mask world sharpening, luma-preserving vibrance, and cubic S-curve gothic contrast (deeper shadows & richer highlights with zero black crush).
- **Dynamic Night & Dungeon Inquisitor Lantern (`EnableDynamicLantern`, `LanternFlicker`):** Reads live map ambient darkness (`DAT_006fe704`) and automatically casts a warm, gently flickering golden torch pool around the hero at night and inside crypts/dungeons (completely inactive in daylight) with cool shadowy edge split-toning.
- **4 Live Visual Presets (`F8` / `Shift+F8`):** Press `F8` to toggle ON/OFF instantaneously, or `Shift+F8` to cycle live between **Gothic Remaster**, **Dark Inquisitor**, **Crisp Classic**, and **Cold Moonlit**.
- **Vertex Buffer Batching Boost (`VertexBufferBatchSize=1024`):** Raises the engine's tiny vanilla 32-vertex flush limit to reduce draw-call overhead.

### 3. Modern Display, Camera Zoom & Widescreen UI Scaling
- **Borderless Fullscreen & VSync (`[Display]`):** Launches cleanly in native-resolution Borderless Fullscreen (DPI-aware, instant Alt+Tab, no DX8 device loss) with VSync (`COPY_VSYNC` + DWM fallback / `INTERVAL_ONE`).
- **Automatic Widescreen UI Scaling (`[UIScaling]`):** Proportionally scales portraits, bars, inventory, character sheet, dialogue, tooltips, and fonts for 1080p / 1440p / 1600p / 4K monitors while preserving aspect ratio, pixel-perfect mouse picking, and eliminating 1-pixel magenta/red UI bleed artifacts above `1920x1200`.
- **Native Hardware Camera Zoom (`[CameraZoom]`):** Uses the engine's native D3D8 projection so the HUD stays sharp at 1:1 and ground item labels (`ALT`) stay clickable at every zoom level. Supports `Ctrl + Mouse Wheel`, `+`/`-`, `Home`/`Numpad 0`, and persistent zoom (`RememberLastZoom=1`).

### 4. Comprehensive Gameplay Bugfix Suite (Engine, Skills, Spells, Enemies & Quests)
- **Hero Skills (`FixIdentificationRank1Bug`, `FixDivineStrikeBugs`, `FixAllHeroSkillBugs`, `FixInquisitorialMagicAlignment`):**
  - **Paladin:** Fixes Identification Rank 1, Divine Strike Rank 3 & Rank 4, Defense Rank 4 infinite freeze / lethal survival / divide-by-zero, Shield Use Ranks 2 & 3, and Enemy Estimation Rank 3.
  - **Priest:** Fixes Holy Aura Ranks 1 & 2, Flagellantism Rank 4, Wisdom Rank 3, and aligns Inquisitorial Magic with Good alignment alongside Divine / True Faith / Miracles.
  - **Thief:** Fixes Ambush Rank 3, Stealth Ranks 2 & 4, Stealing Rank 3, and Thieving Rank 2.
- **All 70 Spells (`FixAllSpellBugs`):** Fixes 22 spell bugs & description mismatches including Crucifixion healing enemies instead of damaging them, Plague expiring in ~5ms, Divine Wrath broken object destruction & damage scaling, Purge stripping buffs and skipping 4 debuff types, Protection/Levitation OOB guard, Infernal Hounds & Regeneration inverted Rank 3/4 durations, Storm rank checks, Insight missing mana regen + infinite stacking, Halo/Light/Endurance stacking, mana cost underflow, Turn to Ashes, Vampirism, Breath of Death, Sacrifice, Reflect Wounds, Holy Ground, and Ball of Lightning.
- **Enemy AI, Engine & Data (`FixAllEnemyBugs`):** Fixes 15 enemy bugs including broken patrol waypoint distance, enemy ground-potion infinite chase loops, 1-point trap ambushes, vision-cone Y scan, follower disengage OOB/slot-0 target, stamina-drain wipe, party XP compounding, flee bounds, all 8 Act 3 Cursed Knight/Paladin elites equipping shields over 2H axes (forcing bare-handed attacks), Frost Bat fire/frost resistance swap, uncastable enemy spells/swapped weapon skills, broken on-hit effects/log spam, undead/demon flags, and scrambled Act 3 vampire bride / missing enemy display names.
- **Quests, Dialogues, Maps & Notes (`FixAllQuestBugs`):** Fixes Paladin & Thief progression blockers across all 3 Acts — including 63 `.dlg` files checking bare Priest quest IDs instead of `_pal`/`_thi` (unblocking all 7 Alvaron witnesses for Paladin's Act III endgame rank quest while keeping Priest-exclusive self-arrest/execution notes intact), Paladin's Act III torture OOB teleport softlock (`muceni_pal.dlg`), Rowan Van Leerin `<KILLED>` syntax error, missing NPC quest items (`YullietteHeidrick`, `Hulph`), Royal Tomb 1 secret shrine self-blocking guard, Alvaron OOB bandit spawn, 4 broken Priest warrant notes in `Notes.txt`, and broken dialogue variable typos / unbalanced parentheses.

### 5. Quality of Life, Progression & Balance Enhancements
- **Stackable Consumables, Ammo & Gems (`[StackableItems]`):** Activates native stacking up to `99` (configurable `1..255`) for identical Potions, Spell Scrolls, Magic Books, non-quest Gems, Arrows, and Throwing Weapons — with automatic stacking into Quickbar/Quiver/Inventory, full-stack pickup & moving (even with a shop window open; hold `Shift + Click` to split 1 potion), balanced loot/starting/shop quantities, and seamless compatibility with existing saves.
- **Dedicated Potion Hotkeys (`[PotionHotkeys]`):** Drink **Health (`Numpad 1`)**, **Stamina (`Numpad 2`)**, or **Mana (`Numpad 3`)** potions directly from your Quickbar or Inventory with a single keypress, disables vanilla Numpad 1–9 character movement, and prevents wasting Health/Stamina/Mana potions when the bar is already 100% full (all configurable in `InquisitorMod.ini`).
- **Durability & Repair Fixes + Rebalance (`[Durability]`):** Fixes 3 vanilla bugs (armor wearing on enemy misses, double melee weapon wear on missed swings, and inverted Trading/disposition making repairs *more* expensive), scales decay cleanly (`DurabilityWearScale=0.50`, auto-halved on Hard/Inquisitor to compensate 2x enemy HP), and rebalances inflated endgame shop repair costs (`RepairCostScale=0.40`).
- **High-Visibility Floating Combat Text (`[FloatingDamage]`):** Larger, crisp-outlined damage numbers with distinct elemental colors and clear Critical Hit differentiation (`CRIT!` label, `1.45x` scale, anti-merge protection).
- **Companion Portrait Talk (`CompanionPortraitTalk`):** Prevents accidental companion dialogues during combat when clicking in the world — left-click a companion's portrait in the top-left HUD to talk instead.
- **Out-of-Combat Stamina Regeneration (`FastOutOfCombatStaminaRegen`):** 3x faster stamina regeneration (including while walking/running) when no hostile enemies are visible or engaged; 100% vanilla in combat.
- **Lore-Accurate Forbidden Magic (`RemoveForbiddenMagicFromShops`, `ForbiddenMagicAlignmentPenalty`):** Removes Heretical, Pagan, and Infernal books/scrolls from merchant shops (loot-only) and applies visible Alignment penalties when learning or casting forbidden magic.
- **Quest Item Softlock Protection (`ProtectQuestItemsFromDestroy`):** Prevents accidental manual destruction of critical quest items and keys while preserving all 5 items that require manual destruction via `<ScriptDestroy>`.
- **Class-Tailored Unique/Relic Items (`ClassTailoredUniqueItems`):** All 74 named unique/relic items deterministically roll strong, class-appropriate bonuses for Paladin, Priest, or Thief instead of random off-class dead stats.
- **Persistent, Scaled & Organized Shops (`[GameplayQoL]`):** Stops merchant inventories from wiping/re-rolling on every dialogue; restocks on hero level-up or timer, scales gear tiers & enchantments with hero + city level, and sorts stock cleanly by category and value.

---

## Installation (Manual)

1. Download the latest `InquisitorMod_v1.1.1.zip` from the [Releases](https://github.com/Alexhcx/Inquisitor-Mod/releases) page.
2. Open your Inquisitor `Game` folder (the folder containing `Inquisitor.exe`), for example:
   ```text
   ...\Steam\steamapps\common\Inquisitor\Game\
   ```
3. Copy **both** files into that folder:
   - `d3d8.dll`
   - `InquisitorMod.ini`
4. Launch the game normally.

> **Optional:** You can also apply the NTCore 4GB Patch (`LARGE_ADDRESS_AWARE`) to `Inquisitor.exe` for additional virtual memory headroom on 64-bit Windows, though the mod's leak fixes already keep memory usage flat on standard 2GB executables.

### Uninstallation
Delete `d3d8.dll` and `InquisitorMod.ini` (and any generated `InquisitorMod*.log` / `InquisitorMod_Leaks*.txt` files) from your `Game` folder.

---

## In-Game Hotkeys

| Shortcut | Action |
|---|---|
| `Ctrl + Mouse Wheel` or `+` / `-` | Camera zoom in / out |
| `Home` or `Numpad 0` | Reset camera zoom to `1.00x` |
| `Numpad 1` / `Numpad 2` / `Numpad 3` | Drink Health / Stamina / Mana potion (Quickbar or Inventory; Numpad 1–9 movement disabled) |
| `Left-click` companion portrait | Talk to companion (world clicks won't trigger dialogue) |
| `F8` | Toggle Native Graphics Remaster ON / OFF (instant Before vs After) |
| `Shift + F8` | Cycle live visual presets (Gothic Remaster / Dark Inquisitor / Crisp Classic / Cold Moonlit) |
| `F10` | Toggle telemetry HUD |
| `F11` | Force D3D8 cache eviction + write memory leak report |

---

## Configuration (`InquisitorMod.ini`)

Every fix and enhancement can be toggled or customized individually in `config/InquisitorMod.ini`:

- **`[General]`** — Master enable switch, Windows LFH, `GlobalMemoryStatus` & `GetAvailableTextureMem` fixes.
- **`[Display]`** — Borderless Fullscreen (`BorderlessFullscreen`, `BorderlessUseNativeResolution`) and `EnableVSync`.
- **`[Graphics]`** — Native D3D8 Graphics Remaster master switch, `Preset` (`0..3`), `ToggleKeyVK=119` (`F8`), bilinear world filtering, anti-magenta edge dilation, motion-blur ghosting removal, vertex buffer batching, `EnableEdgeAA`, sharpening, dual-scale bloom, cubic S-curve contrast, vibrance, vignette, warm/cool tint, and dynamic night/dungeon lantern.
- **`[EngineFixes]`** — Memory leak patches, Hero Skill fixes, all 70 Spell fixes, Enemy AI/data fixes, and Quest/Dialogue/Map/Notes fixes.
- **`[CameraZoom]`** — Default zoom, `RememberLastZoom`, zoom bounds/step, `Ctrl + Mouse Wheel`, and zoom toast.
- **`[UIScaling]`** — Auto (`AutoTargetHeight=900`) or fixed widescreen UI scaling multiplier.
- **`[GameplayQoL]`** — Companion Portrait Talk, Out-of-Combat Stamina Regen (`3.0x`), Forbidden Magic lore rules, Quest Item destroy protection, Class-Tailored Uniques, and Persistent/Scaled/Sorted Shops.
- **`[FloatingDamage]`** — Normal/Crit font scale (`1.25x` / `1.45x`), `CRIT!` label, text outline, elemental colors, and duration.
- **`[Durability]`** — Wear bugfixes, `DurabilityWearScale`, Hard/Inquisitor wear compensation, and `RepairCostScale`.
- **`[StackableItems]`** — `MaxStackSize=99` (`1..255`), per-category toggles (Potions, Scrolls, Magic Books, Gems, Arrows/Throwing Weapons), and `AutoStackOnPickup`.
- **`[PotionHotkeys]`** — Configurable Virtual-Key codes (`HealthKeyVK=97`, `StaminaKeyVK=98`, `ManaKeyVK=99`), `PreferStrongest`, `DisableNumpadMovement`, and `BlockPotionWhenFull`.
- **`[SaveGuard]` & `[HUD]`** — Automatic rotating save backups (`MaxBackupsPerFile=10`) and telemetry HUD toggle/dump hotkeys.

---

## Building From Source

Requires Visual Studio Build Tools with 32-bit (`x86`) MSVC C++ toolchain:

```bat
build.bat
```

Outputs `build\d3d8.dll`, `build\InquisitorMod.ini`, and all 8 automated unit/integration/GPU test suites (`test_d3d8_mod.exe`, `test_spell_fixes.exe`, `test_enemy_fixes.exe`, `test_durability_qol.exe`, `test_quest_fixes.exe`, `test_stackable_items.exe`, `test_potion_hotkeys.exe`, `test_graphics.exe`).

---

## License

This project is licensed under the GNU General Public License, version 3 (GPL-3.0). See [LICENSE](LICENSE) for details.
