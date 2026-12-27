#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Phase 6C: Forbidden Magic Lore & Roleplay Consistency (verified via Ghidra on Inquisitor.exe v1.10.18)
//
// Magic schools in Inquisitor (DAT_006e72ec / main.itm MagicType):
//   Allowed (Church / Inquisition):
//     0 (0x46) = Divine Magic          (MagickaKniha1 / Theologia Arcanea)
//     1 (0x47) = Magic of True Faith   (MagickaKniha2 / Adversum Maleficarum)
//     2 (0x48) = Magic of Miracles     (MagickaKniha3 / Diquisitiones Magicae)
//     3 (0x49) = Inquisitorial Magic   (MagickaKniha4 / Directorium Inquisitorum)
//   Forbidden (Dark / Banned by the Church):
//     4 (0x4A) = Heretical Magic       (MagickaKniha5 / Liber Artum Magicarum Prohibitarum, spells 0..9)
//     5 (0x4B) = Pagan Magic           (MagickaKniha6 / Elenchos Tes Pseudonymu Gnoseos,   spells 50..59)
//     6 (0x4C) = Infernal Magic        (MagickaKniha7 / Liber Lucifer Ordinis Novi,         spells 10..19)
//
// Features:
//   1. RemoveForbiddenMagicFromShops:
//      Filters Heretical, Pagan, and Infernal Magic Books (type 0x0F) and Spell Scrolls (type 0x10)
//      out of ALL merchant shop inventories (both during shop generation in FUN_00469e40 and
//      retroactively on existing saves when opening/restocking a shop in FUN_0046a440).
//      Dungeon/monster/chest loot is completely untouched, making forbidden grimoires & scrolls
//      exclusively obtainable via loot.
//   2. ForbiddenMagicAlignmentPenalty:
//      Applies visible alignment corruption (Character+0x118, range -50..+50) whenever the player
//      learns a forbidden magic book, learns a forbidden spell scroll, or casts a forbidden spell,
//      and logs feedback in the game's message console.
void MagicLoreInit();
void MagicLoreShutdown();
bool MagicLoreIsShopFilterActive();
bool MagicLoreIsAlignmentPenaltyActive();
void MagicLorePurgeVendorShop(int mapIdx, int charIdx);
