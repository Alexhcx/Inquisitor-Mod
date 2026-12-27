#include "enemy_fixes.h"
#include "config.h"
#include "logger.h"
#include <cstring>
#include <cwchar>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, non-ASLR)
static constexpr uintptr_t ADDR_GLOBAL_GAME_PTR       = 0x006FFA50u;
static constexpr uintptr_t ADDR_FIND_GROUND_POTION    = 0x00455080u; // FUN_00455080 (__thiscall, RET 0x08)
static constexpr uintptr_t ADDR_LOAD_CHTDESC          = 0x004AE0A0u; // FUN_004ae0a0 (__thiscall, RET 0x04)

// CharType struct layout verified from FUN_004a7f20 & FUN_004ae0a0:
static constexpr size_t CHT_STRIDE           = 0x1040u;
static constexpr size_t CHT_OFF_NAME         = 0x0000u; // char[0x28]
static constexpr size_t CHT_OFF_ABILS        = 0x0064u; // uint32_t bitmask
static constexpr size_t CHT_OFF_IMMUNITIES   = 0x0084u; // uint8_t[6]: Phys, Fire, Frost, Light, Pois, Mag
static constexpr size_t CHT_OFF_ABILITIES    = 0x00E0u; // 33 skills, stride 0x20 (uint8_t at +idx*0x20)
static constexpr size_t CHT_SKILL_STRIDE     = 0x0020u;
static constexpr size_t CHT_OFF_VISNAME      = 0x0500u; // wchar_t[0x28]
static constexpr size_t CHT_VISNAME_MAXCHARS = 0x0028u;
static constexpr size_t CHT_OFF_ITEMS_PTR    = 0x0564u; // uint8_t* (stride 0x2C per item)
static constexpr size_t CHT_OFF_ITEMS_COUNT  = 0x0568u; // uint32_t
static constexpr size_t CHT_ITEM_STRIDE      = 0x002Cu; // +0x00 uint32_t cht_flags, +0x04 int32_t itemTypeId
static constexpr size_t CHT_OFF_NAME_GROUP   = 0x0FF5u; // uint8_t AttribNameGroup (1=male, 2=female)

// abils bitmask fields verified from FUN_0043d680 & FUN_00461bb0:
static constexpr uint32_t ABIL_FLAG_UNDEAD      = 0x00000008u;
static constexpr uint32_t ABIL_FLAG_DEMON       = 0x80000000u;
static constexpr uint32_t ABIL_ONHIT_EFF_MASK   = 0x00001F80u;
static constexpr uint32_t ABIL_ONHIT_PWR_MASK   = 0x000FE000u;
static constexpr uint32_t ABIL_ONHIT_DUR_MASK   = 0x03F00000u;
static constexpr uint32_t ABIL_ONHIT_ALL_MASK   = 0x03FFFF80u;

using PFN_FindGroundPotion = int32_t (__fastcall*)(void* pWorld, void* unusedEdx, int32_t mapIdx, int32_t charIdx);
using PFN_LoadChtDesc      = uint8_t (__fastcall*)(void* pCharTypeMgr, void* unusedEdx, const char* path);

static EnemyFixStatus g_status  = {};
static uintptr_t      g_exeBase = 0;

// ============================================================================
// Pure-logic helpers (shared between live hooks and unit tests)
// ============================================================================

int32_t EnemyFixesFindClosestWaypoint(const EnemyWaypoint* waypoints, uint32_t count,
                                      int32_t enemyX, int32_t enemyY) {
    if (!waypoints || count == 0) return 0;
    int32_t bestIdx = 0;
    int64_t bestDistSq = 0x7FFFFFFFFFFFFFFFLL;
    for (uint32_t i = 0; i < count; ++i) {
        const int64_t dx = static_cast<int64_t>(waypoints[i].x) - static_cast<int64_t>(enemyX);
        const int64_t dy = static_cast<int64_t>(waypoints[i].y) - static_cast<int64_t>(enemyY);
        const int64_t distSq = dx * dx + dy * dy;
        if (distSq <= bestDistSq) {
            bestDistSq = distSq;
            bestIdx = static_cast<int32_t>(i);
        }
    }
    return bestIdx;
}

static bool StrEqualsI(const char* a, const char* b) {
    if (!a || !b) return false;
    return _stricmp(a, b) == 0;
}

static void SetVisName(uint8_t* entry, const wchar_t* newName, uint8_t nameGroupIfZero) {
    wchar_t* dst = reinterpret_cast<wchar_t*>(entry + CHT_OFF_VISNAME);
    wcsncpy_s(dst, CHT_VISNAME_MAXCHARS, newName, _TRUNCATE);
    if (nameGroupIfZero != 0 && entry[CHT_OFF_NAME_GROUP] == 0) {
        entry[CHT_OFF_NAME_GROUP] = nameGroupIfZero;
    }
}

struct VisNameFixEntry {
    const char*    internalName;
    const wchar_t* visName;
    uint8_t        nameGroup;
};

static const VisNameFixEntry kVisNameFixes[] = {
    // 12 Act 3 vampire brides whose <name> column was sorted alphabetically without <visname>
    { "zena_Almina",    L"Almina",        2 },
    { "zena_Amelina",   L"Amelina",       2 },
    { "zena_Anna",      L"Anna",          2 },
    { "zena_Betuana",   L"Betuana",       2 },
    { "zena_Deneara",   L"Deneara",       2 },
    { "zena_Miraquel",  L"Miraquel",      2 },
    { "zena_Nicoletta", L"Nicoletta",     2 },
    { "zena_Petriella", L"Petriella",     2 },
    { "zena_Sylviana",  L"Sylviana",      2 },
    { "zena_Ulpie",     L"Ulpie",         2 },
    { "zena_Verra",     L"Verra",         2 },
    { "zena_Verena",    L"Verena",        2 },
    // 4 enemies completely missing from Local\chtdesc.txt (displayed raw Czech internal IDs)
    { "vlkodlak02_wiz", L"Werewolf Lord", 1 },
    { "Hill_duch01",    L"Ghost",         1 },
    { "Hill_duch02",    L"Ghost",         1 },
    { "Hill_duch03",    L"Ghost",         1 },
};

CharTypePatchSummary EnemyFixesPatchCharTypeArray(uint8_t* charTypesBase, uint32_t charTypeCount,
                                                  PFN_QueryItemInfo queryItemInfo) {
    CharTypePatchSummary summary = {};
    if (!charTypesBase || charTypeCount == 0) return summary;

    for (uint32_t i = 0; i < charTypeCount; ++i) {
        uint8_t* entry = charTypesBase + static_cast<size_t>(i) * CHT_STRIDE;
        const char* name = reinterpret_cast<const char*>(entry + CHT_OFF_NAME);
        if (!name[0]) continue;

        bool modified = false;

        uint32_t& abils = *reinterpret_cast<uint32_t*>(entry + CHT_OFF_ABILS);
        uint8_t*  imm   = entry + CHT_OFF_IMMUNITIES;
        auto skillRef = [&](size_t skillIdx) -> uint8_t& {
            return entry[CHT_OFF_ABILITIES + skillIdx * CHT_SKILL_STRIDE];
        };

        // --- 1. Display name fixes (12 scrambled zena_* + 4 missing visnames) ---
        for (const auto& vf : kVisNameFixes) {
            if (StrEqualsI(name, vf.internalName)) {
                SetVisName(entry, vf.visName, vf.nameGroup);
                summary.visNamesFixed++;
                modified = true;
                break;
            }
        }

        // --- 2. 2H Weapon + Shield auto-equip conflict (all 8 Cursed Knights/Paladins/Chaos) ---
        // If an auto-equipped Shield (type 1) appears BEFORE an auto-equipped 2H Weapon (type 2, 2H=1),
        // swap them so the 2H Weapon equips first in FUN_004839f0 instead of leaving the enemy bare-handed!
        if (queryItemInfo) {
            uint8_t* itemsPtr   = *reinterpret_cast<uint8_t**>(entry + CHT_OFF_ITEMS_PTR);
            uint32_t itemsCount = *reinterpret_cast<uint32_t*>(entry + CHT_OFF_ITEMS_COUNT);
            if (itemsPtr && itemsCount > 0 && itemsCount < 256) {
                int32_t firstEquipShieldIdx = -1;
                int32_t firstEquip2HIdx     = -1;
                for (uint32_t k = 0; k < itemsCount; ++k) {
                    uint8_t* itemRec = itemsPtr + static_cast<size_t>(k) * CHT_ITEM_STRIDE;
                    uint32_t chtFlags   = *reinterpret_cast<uint32_t*>(itemRec + 0x00);
                    int32_t  itemTypeId = *reinterpret_cast<int32_t*>(itemRec + 0x04);
                    if ((chtFlags & 2u) != 0 || (chtFlags & 1u) == 0) continue;
                    uint32_t itype = 0xFFFFFFFFu;
                    uint8_t  twoH  = 0;
                    if (!queryItemInfo(itemTypeId, &itype, &twoH)) continue;
                    if (itype == 1u && firstEquipShieldIdx < 0) {
                        firstEquipShieldIdx = static_cast<int32_t>(k);
                    } else if (itype == 2u && twoH == 1u && firstEquip2HIdx < 0) {
                        firstEquip2HIdx = static_cast<int32_t>(k);
                    }
                }
                if (firstEquipShieldIdx >= 0 && firstEquip2HIdx > firstEquipShieldIdx) {
                    uint8_t tmp[CHT_ITEM_STRIDE];
                    uint8_t* pShield = itemsPtr + static_cast<size_t>(firstEquipShieldIdx) * CHT_ITEM_STRIDE;
                    uint8_t* p2H     = itemsPtr + static_cast<size_t>(firstEquip2HIdx) * CHT_ITEM_STRIDE;
                    memcpy(tmp, pShield, CHT_ITEM_STRIDE);
                    memcpy(pShield, p2H, CHT_ITEM_STRIDE);
                    memcpy(p2H, tmp, CHT_ITEM_STRIDE);
                    summary.twoHandShieldSwaps++;
                    modified = true;
                }

                // Schultz (Hermann Schultz, L34): Broadsword (SirokyMec) lacked equip bit 0 (cht_flags=4)
                if (StrEqualsI(name, "Schultz")) {
                    for (uint32_t k = 0; k < itemsCount; ++k) {
                        uint8_t* itemRec = itemsPtr + static_cast<size_t>(k) * CHT_ITEM_STRIDE;
                        uint32_t& chtFlags  = *reinterpret_cast<uint32_t*>(itemRec + 0x00);
                        int32_t  itemTypeId = *reinterpret_cast<int32_t*>(itemRec + 0x04);
                        uint32_t itype = 0xFFFFFFFFu;
                        uint8_t  twoH  = 0;
                        if (queryItemInfo(itemTypeId, &itype, &twoH) && itype == 2u) {
                            if ((chtFlags & 1u) == 0) {
                                chtFlags |= 1u;
                                summary.schultzFixed++;
                                modified = true;
                            }
                            break;
                        }
                    }
                }
            }
        }

        // --- 3. Frost Bat (bat04) Fire/Frost copy-paste resistances ---
        if (StrEqualsI(name, "bat04")) {
            if (imm[1] == 90 && imm[2] == 0) {
                imm[1] = 0;  // Fire resist: 90 -> 0
                imm[2] = 90; // Frost resist: 0 -> 90
                summary.resistFixed++;
                modified = true;
            }
        }
        // --- 4. Mansfeld (Baron Mansfeld's Zombie) missing 90% Poison resist ---
        else if (StrEqualsI(name, "Mansfeld")) {
            if (imm[4] == 0) {
                imm[4] = 90;
                summary.resistFixed++;
                modified = true;
            }
        }
        // --- 5. TrevoriuvDuch (Ghost of Trevorius) missing 90% Physical & Poison resist ---
        else if (StrEqualsI(name, "TrevoriuvDuch")) {
            if (imm[0] == 0 && imm[4] == 0) {
                imm[0] = 90;
                imm[4] = 90;
                summary.resistFixed++;
                modified = true;
            }
        }

        // --- 6. Missing / Wrong Undead & Demon race flags ---
        if (StrEqualsI(name, "trpajzlik_king_se_sekerou")) {
            if ((abils & ABIL_FLAG_UNDEAD) == 0) {
                abils |= ABIL_FLAG_UNDEAD;
                summary.flagsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "Blutenreich")) {
            if ((abils & ABIL_FLAG_UNDEAD) == 0) {
                abils = (abils & ~ABIL_FLAG_DEMON) | ABIL_FLAG_UNDEAD;
                summary.flagsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "bat02_super")) {
            if ((abils & ABIL_FLAG_DEMON) == 0) {
                abils |= ABIL_FLAG_DEMON;
                summary.flagsFixed++;
                modified = true;
            }
        }

        // --- 7. Uncastable spells (skill = 0 for assigned spell school) ---
        if (StrEqualsI(name, "Harph")) {
            // Breath of Death (sp=2, Heretical school idx 4, req_lvl 1)
            if (skillRef(4) == 0) {
                skillRef(4) = 10; // skill level 7 (Rank 2)
                summary.skillsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "YulliettinoDite02")) {
            // Healing Touch (sp=43, Divine school idx 0, req_lvl 2)
            if (skillRef(0) == 0) {
                skillRef(0) = 15; // skill level 10 (Rank 2)
                summary.skillsFixed++;
                modified = true;
            }
        }

        // --- 8. Swapped / Zero combat skills ---
        if (StrEqualsI(name, "Hulph")) {
            // Carries Savle (melee saber) only, had Mel=0, Rng=50
            if (skillRef(7) == 0 && skillRef(8) == 50) {
                skillRef(7) = 50;
                skillRef(8) = 0;
                summary.skillsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "vojak_mc_srub_01") || StrEqualsI(name, "vojak_mc_srub_03") ||
                   StrEqualsI(name, "vojak_mc_srub_05") || StrEqualsI(name, "vojak_hill_straz")) {
            // Archer soldiers carrying Shortbow + Arrows, had Mel=15, Rng=0
            if (skillRef(7) == 15 && skillRef(8) == 0) {
                skillRef(7) = 0;
                skillRef(8) = 15;
                summary.skillsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "Downay")) {
            // Level 25 warrior carrying Double-Edged Sword & potions, had Mel=0
            if (skillRef(7) == 0) {
                skillRef(7) = 20;
                summary.skillsFixed++;
                modified = true;
            }
        } else if (StrEqualsI(name, "Gerbert")) {
            // Level 35 warrior carrying Great Axe & Plate Armor, had Mel=0
            if (skillRef(7) == 0) {
                skillRef(7) = 30;
                summary.skillsFixed++;
                modified = true;
            }
        }

        // --- 9. Broken zero-power / zero-duration on-hit special effects ---
        const uint32_t eff = (abils & ABIL_ONHIT_EFF_MASK) >> 7;
        const uint32_t pwr = (abils & ABIL_ONHIT_PWR_MASK) >> 13;
        const uint32_t dur = (abils & ABIL_ONHIT_DUR_MASK) >> 20;

        if (StrEqualsI(name, "spider01") && eff == 20u && pwr == 0u) {
            // Spider progression: spider01=25, spider02=50, spider03=75
            abils = (abils & ~ABIL_ONHIT_PWR_MASK) | (25u << 13);
            summary.onHitFixed++;
            modified = true;
        } else if ((StrEqualsI(name, "Vallarian") || StrEqualsI(name, "Vallarian2")) &&
                   eff == 31u && pwr == 0u) {
            // Confusion on-hit with dur=15s had pwr=0 -> FUN_0048c730 aborted
            abils = (abils & ~ABIL_ONHIT_PWR_MASK) | (30u << 13);
            summary.onHitFixed++;
            modified = true;
        } else if ((eff == 7u || eff == 1u) && pwr == 0u && dur == 0u) {
            // 13 Inquisitors (eff=7 ResMag-, pwr=0, dur=0) + Montreaux & HerbertiuvPoskok03
            // (eff=1 Disorient, dur=0): clear bogus zero-value effect that spammed log every hit
            abils &= ~ABIL_ONHIT_ALL_MASK;
            summary.onHitFixed++;
            modified = true;
        }

        if (modified) {
            summary.entriesModified++;
        }
    }

    return summary;
}

// ============================================================================
// Low-level patch helpers (identical safety model to spell_fixes.cpp)
// ============================================================================

static bool VerifyBytes(uintptr_t addr, const uint8_t* expected, size_t len) {
    if (!addr || !expected || len == 0) return false;
    return memcmp(reinterpret_cast<const void*>(addr), expected, len) == 0;
}

static bool WritePatchBytes(uintptr_t addr, const uint8_t* data, size_t len) {
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[EnemyFix] VirtualProtect failed at 0x%08X (err=%lu)",
                 static_cast<unsigned>(addr), GetLastError());
        return false;
    }
    memcpy(reinterpret_cast<void*>(addr), data, len);
    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), len, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(addr), len);
    return true;
}

static bool InstallJmp(uintptr_t siteAddr, void* targetFn, size_t totalBytes) {
    if (totalBytes < 5 || totalBytes > 64) return false;
    uint8_t buf[64];
    memset(buf, 0x90, totalBytes);
    buf[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(targetFn) - (siteAddr + 5));
    memcpy(buf + 1, &rel, 4);
    return WritePatchBytes(siteAddr, buf, totalBytes);
}

static bool InstallCall(uintptr_t siteAddr, void* targetFn) {
    uint8_t buf[5];
    buf[0] = 0xE8;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(targetFn) - (siteAddr + 5));
    memcpy(buf + 1, &rel, 4);
    return WritePatchBytes(siteAddr, buf, 5);
}

// ============================================================================
// Runtime Hook 1: Patrol Waypoint Distance (FUN_005632d0 @ 0x0056347F)
// ============================================================================

static void __fastcall Helper_PickClosestPatrolWaypoint(uint8_t* pChar) {
    if (!pChar) return;
    const auto* waypoints = *reinterpret_cast<const EnemyWaypoint**>(pChar + 0xAE0);
    const uint32_t count  = *reinterpret_cast<const uint32_t*>(pChar + 0xAE4);
    if (!waypoints || count == 0) return;

    int32_t ex = 0;
    int32_t ey = 0;
    uint8_t* pSprite = *reinterpret_cast<uint8_t**>(pChar + 0x00);
    if (pSprite) {
        ex = *reinterpret_cast<const int32_t*>(pSprite + 0x10);
        ey = *reinterpret_cast<const int32_t*>(pSprite + 0x14);
        // Add bounding-box center if vtable is present (matches all other AI distance checks)
        void** vtbl = *reinterpret_cast<void***>(pSprite);
        if (vtbl && vtbl[0x54 / 4]) {
            using PFN_GetBBox = const int32_t* (__fastcall*)(void* pSelf);
            auto fnGetBBox = reinterpret_cast<PFN_GetBBox>(vtbl[0x54 / 4]);
            const int32_t* bbox = fnGetBBox(pSprite);
            if (bbox) {
                ex += (bbox[0] + bbox[2]) >> 1;
                ey += (bbox[1] + bbox[3]) >> 1;
            }
        }
    }

    const int32_t bestIdx = EnemyFixesFindClosestWaypoint(waypoints, count, ex, ey);
    *reinterpret_cast<int32_t*>(pChar + 0xAE8) = bestIdx;
}

__declspec(naked) static void Naked_PatrolWaypointDistance() {
    __asm {
        mov  ecx, dword ptr [ebp - 0x10] // pChar (piVar1)
        call Helper_PickClosestPatrolWaypoint
        mov  eax, 0x005634FB             // exit loop (best index stored in [pChar+0xAE8])
        jmp  eax
    }
}

// ============================================================================
// Runtime Hook 2: Idle Enemy Ground-Potion Infinite Loop (FUN_00562160 @ 0x005623EF)
// ============================================================================

static int32_t __fastcall Hook_FindGroundPotionForIdle(void* pWorld, void* unusedEdx,
                                                       int32_t mapIdx, int32_t charIdx) {
    // Check charObj->charId (+0x10). FUN_00560790 refuses pickup for charId >= 16,
    // so letting non-party enemies pursue ground potions traps them in an infinite loop.
    __try {
        uint8_t** rootPtr = *reinterpret_cast<uint8_t***>(ADDR_GLOBAL_GAME_PTR);
        uint8_t* gameObj = rootPtr ? rootPtr[0] : nullptr;
        if (gameObj && mapIdx >= 0 && mapIdx < 0x11 && charIdx >= 0 && charIdx < 0xD8) {
            uint8_t* pMap = *reinterpret_cast<uint8_t**>(gameObj + 0x60 + mapIdx * 4);
            if (pMap) {
                uint8_t* pChar = *reinterpret_cast<uint8_t**>(pMap + 4 + charIdx * 4);
                if (pChar) {
                    uint32_t charId = *reinterpret_cast<uint32_t*>(pChar + 0x10);
                    if (charId >= 0x10u) {
                        return -1;
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    auto orig = reinterpret_cast<PFN_FindGroundPotion>(ADDR_FIND_GROUND_POTION);
    return orig(pWorld, unusedEdx, mapIdx, charIdx);
}

// ============================================================================
// Runtime Hook 4: Enemy Vision Cone Y Index Bug (FUN_00450690 @ 0x00450C25)
// ============================================================================

__declspec(naked) static void Naked_VisionConeY() {
    __asm {
        mov  ecx, dword ptr [ebp - 0x34]          // i = 0..4
        mov  eax, dword ptr [ebp + ecx*8 - 0x2C]  // points[i].y (vanilla read points[0].y!)
        sub  eax, dword ptr [ebp - 0x50]          // dy = points[i].y - selfY
        push eax
        mov  eax, 0x00450C2C
        jmp  eax
    }
}

// ============================================================================
// Runtime Hook 5: Follower AI Disengage OOB & target=0 Bug (FUN_00563a10 @ 0x00563B3D)
// ============================================================================

__declspec(naked) static void Naked_FollowerDisengage() {
    __asm {
        // EDX = &distMatrix[ownerIdx][0], [ebp-4] = follower pChar (target [pChar+0xACC] != -1)
        mov  eax, dword ptr [ebp - 0x04]
        mov  eax, dword ptr [eax + 0xACC]         // current targetCharIdx (not nearestEnemy!)
        cmp  eax, 0xD8
        jae  skip_disengage                       // unsigned check guards negative & >= 0xD8
        mov  ecx, dword ptr [edx + eax*4]
        and  ecx, 0x0FFFFFFF
        cmp  ecx, 0x1F4                           // <= 500px -> stay engaged
        jbe  skip_disengage
        mov  edx, dword ptr [ebp - 0x04]
        mov  dword ptr [edx + 0xACC], 0xFFFFFFFF  // -1 (vanilla wrote 0 = Player slot 0!)
        mov  eax, 0x00563B63                      // continue into FUN_00454d60(map, char, 0)
        jmp  eax
    skip_disengage:
        mov  eax, 0x00563B7B
        jmp  eax
    }
}

// ============================================================================
// Runtime Hook 6: Monster On-Hit Stamina Drain Bug (FUN_0043d680 @ 0x0043EF5E)
// ============================================================================

__declspec(naked) static void Naked_StaminaDrainOnHit() {
    __asm {
        push 1
        mov  eax, dword ptr [ebp - 0x54]          // configured power (local_58)
        neg  eax                                  // drain -power (vanilla pushed 0xF0000001!)
        push eax
        mov  eax, 0x0043EF65
        jmp  eax
    }
}

// ============================================================================
// Runtime Hook 7: Party XP Multiplier Compounding (FUN_00441830 @ 0x004418E3 & 0x004419AE)
// ============================================================================

static uint32_t s_savedBaseXp = 0;

__declspec(naked) static void Naked_XpSaveBase() {
    __asm {
        mov  eax, dword ptr [ebp - 0x0C]
        mov  s_savedBaseXp, eax
        // NOTE: In MSVC inline asm, `mov ecx, dword ptr [0x006FFA50]` assembles as
        // immediate `MOV ECX, 0x006FFA50` (B9 50 FA 6F 00) instead of a memory load!
        // Always load the address into ECX first, then dereference [ECX].
        mov  ecx, 0x006FFA50
        mov  ecx, dword ptr [ecx]                 // original instruction: MOV ECX, [0x006FFA50]
        mov  eax, 0x004418E9
        jmp  eax
    }
}

__declspec(naked) static void Naked_XpRestorePerChar() {
    __asm {
        mov  eax, s_savedBaseXp
        mov  dword ptr [ebp - 0x0C], eax          // restore uncompounded base XP for this member
        cmp  dword ptr [ebp + 0x10], 0
        jl   skip_mult
        mov  eax, 0x004419B4
        jmp  eax
    skip_mult:
        mov  eax, 0x004419D8
        jmp  eax
    }
}

// ============================================================================
// Runtime Hook 9: Post-Load CharType & chtdesc.txt Patcher (FUN_005647c0 @ 0x00564C79)
// ============================================================================

static bool QueryLiveItemInfo(int32_t itemTypeId, uint32_t* outType, uint8_t* outTwoHanded) {
    if (itemTypeId < 0) return false;
    uint8_t** globalPtr = *reinterpret_cast<uint8_t***>(ADDR_GLOBAL_GAME_PTR);
    if (!globalPtr) return false;
    uint8_t* itemDb = globalPtr[4]; // DAT_006ffa50[4]
    if (!itemDb) return false;

    const uint8_t*  dataBase = *reinterpret_cast<const uint8_t* const*>(itemDb + 0x8C);
    const uint32_t* offsets  = *reinterpret_cast<const uint32_t* const*>(itemDb + 0xA0);
    const uint32_t  count    = *reinterpret_cast<const uint32_t*>(itemDb + 0xA4);
    if (!dataBase || !offsets || static_cast<uint32_t>(itemTypeId) >= count) return false;

    const uint8_t* rec = dataBase + offsets[itemTypeId];
    if (outType)      *outType      = *reinterpret_cast<const uint32_t*>(rec + 0x00);
    if (outTwoHanded) *outTwoHanded = rec[0xAE];
    return true;
}

static uint8_t __fastcall Hook_LoadChtDescAndPatch(void* pCharTypeMgr, void* unusedEdx, const char* path) {
    auto orig = reinterpret_cast<PFN_LoadChtDesc>(ADDR_LOAD_CHTDESC);
    uint8_t ok = orig(pCharTypeMgr, unusedEdx, path);

    if (pCharTypeMgr) {
        uint8_t* base  = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(pCharTypeMgr) + 0x0C);
        uint32_t count = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(pCharTypeMgr) + 0x10);
        CharTypePatchSummary res = EnemyFixesPatchCharTypeArray(base, count, QueryLiveItemInfo);
        g_status.charTypesPatchedCount = res.entriesModified;
        g_status.visNamesPatchedCount  = res.visNamesFixed;
        g_status.twoHandShieldSwaps    = res.twoHandShieldSwaps;
        LogInfo("[EnemyFix] Post-load CharType & chtdesc patch complete (%u CharTypes scanned): "
                "modified=%u (visNames=%u 2H/ShieldSwaps=%u schultz=%u resists=%u flags=%u skills=%u onHit=%u)",
                count, res.entriesModified, res.visNamesFixed, res.twoHandShieldSwaps,
                res.schultzFixed, res.resistFixed, res.flagsFixed, res.skillsFixed, res.onHitFixed);
    }

    return ok;
}

// ============================================================================
// Initialization & Shutdown
// ============================================================================

void EnemyFixesInit() {
    g_status  = {};
    g_exeBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

    if (!g_config.fixAllEnemyBugs) {
        LogInfo("[EnemyFix] FixAllEnemyBugs disabled by INI.");
        return;
    }

    if (g_exeBase != 0x00400000u) {
        LogWarn("[EnemyFix] Unexpected exe image base 0x%08X (expected 0x00400000); skipping patches.",
                static_cast<unsigned>(g_exeBase));
        return;
    }

    int applied = 0;

    // 1. Patrol Waypoint Distance (FUN_005632d0 @ 0x0056347F, 9 bytes -> JMP + 4 NOPs)
    {
        static const uint8_t kSig[] = { 0x8B, 0x55, 0xF0, 0x8B, 0x82, 0xE0, 0x0A, 0x00, 0x00 };
        if (VerifyBytes(0x0056347Fu, kSig, sizeof(kSig)) &&
            InstallJmp(0x0056347Fu, reinterpret_cast<void*>(&Naked_PatrolWaypointDistance), 9)) {
            g_status.patrolDistancePatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Patrol Waypoint Distance @ 0x0056347F.");
        }
    }

    // 2. Idle Enemy Ground-Potion Infinite Loop (FUN_00562160 @ 0x005623EF, CALL 0x00455080)
    {
        static const uint8_t kSig[] = { 0xE8, 0x8C, 0x2C, 0xEF, 0xFF };
        if (VerifyBytes(0x005623EFu, kSig, sizeof(kSig)) &&
            InstallCall(0x005623EFu, reinterpret_cast<void*>(&Hook_FindGroundPotionForIdle))) {
            g_status.potionLoopPatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Enemy Potion Loop @ 0x005623EF.");
        }
    }

    // 3. StrategyTrap2 Ambush Trigger (FUN_00562c50 @ 0x00562C74, CMP [EAX+0xAE4], 2 -> 1)
    {
        static const uint8_t kSig[]   = { 0x83, 0xB8, 0xE4, 0x0A, 0x00, 0x00, 0x02 };
        static const uint8_t kPatch[] = { 0x83, 0xB8, 0xE4, 0x0A, 0x00, 0x00, 0x01 };
        if (VerifyBytes(0x00562C74u, kSig, sizeof(kSig)) &&
            WritePatchBytes(0x00562C74u, kPatch, sizeof(kPatch))) {
            g_status.strategyTrap2Patched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for StrategyTrap2 @ 0x00562C74.");
        }
    }

    // 4. Enemy Vision Cone Bounding-Box Y Bug (FUN_00450690 @ 0x00450C25, 7 bytes)
    {
        static const uint8_t kSig[] = { 0x8B, 0x45, 0xD4, 0x2B, 0x45, 0xB0, 0x50 };
        if (VerifyBytes(0x00450C25u, kSig, sizeof(kSig)) &&
            InstallJmp(0x00450C25u, reinterpret_cast<void*>(&Naked_VisionConeY), 7)) {
            g_status.visionConeYPatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Vision Cone Y @ 0x00450C25.");
        }
    }

    // 5. Follower AI Disengage OOB & target=0 Bug (FUN_00563a10 @ 0x00563B3D, 8 bytes)
    {
        static const uint8_t kSig[] = { 0x8B, 0x45, 0xE8, 0x8B, 0x48, 0x04, 0x8B, 0x01 };
        if (VerifyBytes(0x00563B3Du, kSig, sizeof(kSig)) &&
            InstallJmp(0x00563B3Du, reinterpret_cast<void*>(&Naked_FollowerDisengage), 8)) {
            g_status.followerDisengagePatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Follower Disengage @ 0x00563B3D.");
        }
    }

    // 6. Monster On-Hit Stamina Drain Bug (FUN_0043d680 @ 0x0043EF5E, 7 bytes)
    {
        static const uint8_t kSig[] = { 0x6A, 0x01, 0x68, 0x01, 0x00, 0x00, 0xF0 };
        if (VerifyBytes(0x0043EF5Eu, kSig, sizeof(kSig)) &&
            InstallJmp(0x0043EF5Eu, reinterpret_cast<void*>(&Naked_StaminaDrainOnHit), 7)) {
            g_status.staminaDrainOnHitPatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Stamina Drain On-Hit @ 0x0043EF5E.");
        }
    }

    // 7. Party XP Multiplier Compounding (FUN_00441830 @ 0x004418E3 & 0x004419AE)
    {
        static const uint8_t kSigSave[]    = { 0x8B, 0x0D, 0x50, 0xFA, 0x6F, 0x00 };
        static const uint8_t kSigRestore[] = { 0x83, 0x7D, 0x10, 0x00, 0x7C, 0x24 };
        if (VerifyBytes(0x004418E3u, kSigSave, sizeof(kSigSave)) &&
            VerifyBytes(0x004419AEu, kSigRestore, sizeof(kSigRestore)) &&
            InstallJmp(0x004418E3u, reinterpret_cast<void*>(&Naked_XpSaveBase), 6) &&
            InstallJmp(0x004419AEu, reinterpret_cast<void*>(&Naked_XpRestorePerChar), 6)) {
            g_status.xpLoopCompoundingPatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Party XP Loop @ 0x004418E3/0x004419AE.");
        }
    }

    // 8. Flee Direction Array Loop Overread (FUN_0042dfd0 @ 0x0042E23C, CMP [EBP-8], 8 -> 7)
    {
        static const uint8_t kSig[]   = { 0x83, 0x7D, 0xF8, 0x08 };
        static const uint8_t kPatch[] = { 0x83, 0x7D, 0xF8, 0x07 };
        if (VerifyBytes(0x0042E23Cu, kSig, sizeof(kSig)) &&
            WritePatchBytes(0x0042E23Cu, kPatch, sizeof(kPatch))) {
            g_status.fleeLoopBoundsPatched = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for Flee Loop Bounds @ 0x0042E23C.");
        }
    }

    // 9. Post-Load CharType & chtdesc.txt Hook (FUN_005647c0 @ 0x00564C79, CALL 0x004AE0A0)
    {
        static const uint8_t kSig[] = { 0xE8, 0x22, 0x94, 0xF4, 0xFF };
        if (VerifyBytes(0x00564C79u, kSig, sizeof(kSig)) &&
            InstallCall(0x00564C79u, reinterpret_cast<void*>(&Hook_LoadChtDescAndPatch))) {
            g_status.charTypePostLoadHooked = true;
            applied++;
        } else {
            LogWarn("[EnemyFix] Signature mismatch for CharType/chtdesc load hook @ 0x00564C79.");
        }
    }

    LogInfo("[EnemyFix] Phase 10 Enemy AI & Data Fixes initialized: %d/9 patch groups active "
            "(Patrol=%d PotionLoop=%d Trap2=%d VisionY=%d Follower=%d StaminaDrain=%d XpLoop=%d Flee=%d DataHook=%d)",
            applied,
            g_status.patrolDistancePatched,
            g_status.potionLoopPatched,
            g_status.strategyTrap2Patched,
            g_status.visionConeYPatched,
            g_status.followerDisengagePatched,
            g_status.staminaDrainOnHitPatched,
            g_status.xpLoopCompoundingPatched,
            g_status.fleeLoopBoundsPatched,
            g_status.charTypePostLoadHooked);
}

void EnemyFixesShutdown() {
    // Patches live in process image until exit
}

EnemyFixStatus EnemyFixesGetStatus() {
    return g_status;
}
