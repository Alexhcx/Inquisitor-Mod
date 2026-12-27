#include "relic_class_loot.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cstdint>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR          = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_GET_ACTIVE_HERO   = 0x00444570u; // FUN_00444570 (__thiscall, 0 args)
static constexpr uintptr_t ADDR_ROLL_RELIC_ATTR   = 0x0052D6E0u; // FUN_0052d6e0 (__thiscall, RET 0x8)
static constexpr uintptr_t ADDR_GET_ATTR_MASK     = 0x0052D910u; // FUN_0052d910 (__cdecl, 1 arg)
static constexpr uintptr_t ADDR_APPLY_ATTR        = 0x0052DC50u; // FUN_0052dc50 (__thiscall, RET 0x8)

// Exact 32-byte signature at FUN_0052d6e0 entry:
//   0052d6e0: 55                PUSH EBP
//   0052d6e1: 8B EC             MOV EBP, ESP
//   0052d6e3: 83 EC 1C          SUB ESP, 0x1C       (6-byte prologue)
//   0052d6e6: 89 4D E4          MOV [EBP - 0x1C], ECX
static const uint8_t kSigRollRelicAttr[32] = {
    0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C,
    0x89, 0x4D, 0xE4,
    0x0F, 0xB6, 0x45, 0x0C,
    0x85, 0xC0,
    0x75, 0x61,
    0x8B, 0x4D, 0x08,
    0x8B, 0x11,
    0x8B, 0x45, 0xE4,
    0x8B, 0x88, 0xA0, 0x00, 0x00, 0x00,
    0x8D
};

enum class HeroClass : uint32_t {
    Unknown = 0,
    Paladin = 1, // player_paladin (Knight)
    Priest  = 2, // player_knez
    Thief   = 3  // player_zlodej
};

struct WeightedAttr {
    uint8_t attrId;
    uint8_t weight;
};

// Class-specific skill IDs (actual skills each class can train, excluding 0-cap skills)
static const uint8_t kPaladinSkills[] = {
    0x4D, // Melee Combat
    0x4F, // Armor Use
    0x50, // Perception
    0x58, // Shield Use
    0x59, // Sturdiness
    0x5A, // Holy Protection
    0x5B, // Enemy Estimation
    0x5C, // Divine Strike
    0x5D, // Defense
    0x5E, // Smithing
    0x66  // Identification
};

static const uint8_t kPriestSkills[] = {
    0x4E, // Ranged Combat
    0x50, // Perception
    0x51, // Holy Aura
    0x52, // Flagellantism
    0x53, // Authority
    0x54, // Wisdom
    0x55, // Alchemy
    0x56, // Mana Restoration
    0x57, // Spiritual Insight
    0x66  // Identification
};

static const uint8_t kThiefSkills[] = {
    0x4E, // Ranged Combat
    0x4F, // Armor Use
    0x50, // Perception
    0x5F, // Eloquence
    0x60, // Agility
    0x61, // Ambush
    0x62, // Stealth
    0x63, // Stealing
    0x64, // Thieving
    0x65, // Magical Attack
    0x66  // Identification
};

// Paladin / Knight relic pool: excludes INT, Mana, ManaRegen, DamageToMana, MagicSchool bonuses
static const WeightedAttr kPaladinPool[] = {
    // Universal (mask 7)
    {0xA0, 12}, // RAttStr
    {0xA2, 10}, // RAttCon
    {0xA1,  6}, // RAttDex
    {0xA4,  6}, // RAttSpd
    {0xA5,  8}, // RAttAll
    // Armor & Accessories (mask 6)
    {0xB7, 12}, // RArmourClass
    {0xB8,  7}, // RArmourClassMiss
    {0xA6, 10}, // RResPhys
    {0xAC,  9}, // RResAll
    {0xA7,  5}, // RResFire
    {0xA8,  5}, // RResCold
    {0xA9,  5}, // RResLight
    {0xAA,  5}, // RResPois
    {0xAE,  4}, // RImunPara
    {0xB1,  4}, // RImunFear
    {0xB4,  4}, // RImunCanNotAttack
    {0xB5,  5}, // RImunMagic
    {0xAD,  3}, // RImunBlind
    {0xB3,  3}, // RImunSlow
    // Weapons & Accessories (mask 5)
    {0xB6, 11}, // RAdd_P (+Attack)
    // Weapons only (mask 1)
    {0xB9, 14}, // RDamage
    {0xBE, 11}, // RCriticalHit
    {0xC1,  8}, // RDamageArmour
    {0xBC,  8}, // RDamageDaemon
    {0xBA,  7}, // RDamageUndead
    {0xBD,  6}, // RDamageHuman
    {0xC2,  6}, // RDamageFire
    {0xC4,  6}, // RDamageLight
    {0xC3,  5}, // RDamageCold
    {0xC0,  5}, // RChanceBlind
    // Weapons & Armor (mask 3)
    {0xC6,  6}, // RIndestructible
    // Armor only (mask 2)
    {0xC7, 12}, // RHealthRegen
    // Accessories only (mask 4)
    {0xCB, 12}, // RHealth
    {0xCA, 10}, // RStamina
    {0xCE, 10}, // RAbilOne (Paladin skill)
    {0xCF,  6}, // RAbilThree
    {0xCC,  5}  // RExperience
};

// Priest relic pool: excludes STR, DEX, Stamina, Attack, CriticalHit, ArmorShred
static const WeightedAttr kPriestPool[] = {
    // Universal (mask 7)
    {0xA3, 14}, // RAttInt
    {0xA2, 10}, // RAttCon
    {0xA4,  6}, // RAttSpd
    {0xA5,  8}, // RAttAll
    // Armor & Accessories (mask 6)
    {0xAC, 10}, // RResAll
    {0xB7, 10}, // RArmourClass
    {0xB8,  7}, // RArmourClassMiss
    {0xA6,  8}, // RResPhys
    {0xB5,  8}, // RImunMagic
    {0xA7,  5}, // RResFire
    {0xA8,  5}, // RResCold
    {0xA9,  5}, // RResLight
    {0xAA,  5}, // RResPois
    {0xAF,  4}, // RImunInsan
    {0xAE,  4}, // RImunPara
    {0xB1,  4}, // RImunFear
    {0xB2,  4}, // RImunFuzzy
    // Weapons only (mask 1)
    {0xBF, 14}, // RDamageToMana
    {0xBC, 10}, // RDamageDaemon
    {0xBA, 10}, // RDamageUndead
    {0xC4,  9}, // RDamageLight
    {0xC2,  8}, // RDamageFire
    {0xC3,  8}, // RDamageCold
    {0xB9,  8}, // RDamage
    {0xC0,  5}, // RChanceBlind
    // Weapons & Armor (mask 3)
    {0xC6,  5}, // RIndestructible
    // Armor only (mask 2)
    {0xC7, 12}, // RHealthRegen
    // Accessories only (mask 4)
    {0xC8, 14}, // RManaRegen
    {0xC9, 14}, // RMana
    {0xD0, 12}, // RAbilMagicOne (learned/allowed school)
    {0xD1,  8}, // RAbilMagicAll
    {0xCB,  9}, // RHealth
    {0xCE,  9}, // RAbilOne (Priest skill)
    {0xCC,  5}  // RExperience
};

// Thief relic pool: excludes pure-caster Mana/ManaRegen/DamageToMana/AllMagic
static const WeightedAttr kThiefPool[] = {
    // Universal (mask 7)
    {0xA1, 14}, // RAttDex
    {0xA4, 11}, // RAttSpd
    {0xA0,  8}, // RAttStr
    {0xA2,  7}, // RAttCon
    {0xA3,  5}, // RAttInt
    {0xA5,  8}, // RAttAll
    // Armor & Accessories (mask 6)
    {0xB7, 10}, // RArmourClass
    {0xB8,  8}, // RArmourClassMiss
    {0xAC,  9}, // RResAll
    {0xAA,  7}, // RResPois
    {0xA6,  7}, // RResPhys
    {0xA7,  5}, // RResFire
    {0xA8,  5}, // RResCold
    {0xA9,  5}, // RResLight
    {0xB3,  5}, // RImunSlow
    {0xAE,  4}, // RImunPara
    {0xAD,  4}, // RImunBlind
    {0xB5,  4}, // RImunMagic
    // Weapons & Accessories (mask 5)
    {0xB6, 13}, // RAdd_P (+Attack)
    // Weapons only (mask 1)
    {0xBE, 14}, // RCriticalHit
    {0xB9, 13}, // RDamage
    {0xC5, 10}, // RDamagePois
    {0xC0,  8}, // RChanceBlind
    {0xC1,  8}, // RDamageArmour
    {0xBD,  7}, // RDamageHuman
    {0xBC,  6}, // RDamageDaemon
    {0xBA,  6}, // RDamageUndead
    {0xC2,  5}, // RDamageFire
    {0xC3,  5}, // RDamageCold
    // Weapons & Armor (mask 3)
    {0xC6,  5}, // RIndestructible
    // Armor only (mask 2)
    {0xC7, 10}, // RHealthRegen
    // Accessories only (mask 4)
    {0xCA, 11}, // RStamina
    {0xCB, 10}, // RHealth
    {0xCE, 12}, // RAbilOne (Thief skill)
    {0xCF,  6}, // RAbilThree
    {0xD0,  5}, // RAbilMagicOne
    {0xCC,  6}  // RExperience
};

using PFN_GetActiveHero = BYTE*    (__fastcall*)(void* pGame, void* unusedEdx);
using PFN_RollRelicAttr = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int32_t* pItem, uint32_t slotIdx);
using PFN_GetAttrMask   = uint32_t (__cdecl*)(uint32_t attrId);
using PFN_ApplyAttr     = uint32_t (__fastcall*)(void* pItemMgr, void* unusedEdx, int32_t* pItem, uint32_t slotIdx, uint32_t attrId);

static bool               g_relicInit = false;
static bool               g_relicActive = false;
static uint8_t*           g_execPage = nullptr;
static PFN_RollRelicAttr  g_origRollRelicAttr = nullptr;
static uint8_t            g_savedRollBytes[6] = {0};
static bool               g_loggedFirstRelic = false;

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Deterministic SplitMix32 hash (completely independent of global CRT rand())
static uint32_t SplitMix32(uint32_t x) {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

static uint32_t DetSeed(uint32_t itemId, HeroClass cls, uint32_t slotIdx, uint32_t salt) {
    uint32_t h = itemId * 0x9E3779B1u;
    h ^= static_cast<uint32_t>(cls) * 0x85EBCA77u;
    h ^= (slotIdx + 1u) * 0xC2B2AE3Du;
    h ^= salt * 0x27D4EB2Fu;
    return SplitMix32(h);
}

static uint32_t DetRange(uint32_t seed, uint32_t lo, uint32_t hi) {
    if (hi <= lo) return lo;
    return lo + (SplitMix32(seed) % (hi - lo + 1u));
}

static HeroClass DetectHeroClassSEH(BYTE** outHeroPtr) {
    if (outHeroPtr) *outHeroPtr = nullptr;
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot || !*pRoot) return HeroClass::Unknown;
        void* pGame = *reinterpret_cast<void* const*>(pRoot);
        auto fnGetHero = reinterpret_cast<PFN_GetActiveHero>(ADDR_GET_ACTIVE_HERO);
        BYTE* pHero = fnGetHero(pGame, nullptr);
        if (!pHero) return HeroClass::Unknown;
        if (outHeroPtr) *outHeroPtr = pHero;

        const char* pCharType = *reinterpret_cast<const char* const*>(pHero + 4);
        if (pCharType) {
            if (_strnicmp(pCharType, "player_paladin", 14) == 0) return HeroClass::Paladin;
            if (_strnicmp(pCharType, "player_knez", 11) == 0)    return HeroClass::Priest;
            if (_strnicmp(pCharType, "player_zlodej", 13) == 0)  return HeroClass::Thief;
        }
        return HeroClass::Unknown;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return HeroClass::Unknown;
    }
}

static const char* HeroClassName(HeroClass cls) {
    switch (cls) {
        case HeroClass::Paladin: return "Paladin";
        case HeroClass::Priest:  return "Priest";
        case HeroClass::Thief:   return "Thief";
        default:                 return "Unknown";
    }
}

// Checks whether attrId is valid for itemType (mirrors FUN_0052dc50 lines 25-39)
static bool IsAttrCompatibleWithItem(uint32_t itemType, uint8_t attrId, const int32_t* pItem, uint32_t slotIdx) {
    auto fnGetMask = reinterpret_cast<PFN_GetAttrMask>(ADDR_GET_ATTR_MASK);
    const uint32_t mask = fnGetMask(attrId);
    if (mask == 0xFFFFFFFFu) return false;

    const uint32_t cat = mask & 7u;
    if (cat == 1u && itemType != 2u) return false;                              // Weapons only
    if (cat == 2u && itemType != 0u) return false;                              // Body armor only
    if (cat == 3u && itemType != 0u && itemType != 2u) return false;            // Weapons & armor only
    if (cat == 4u && (itemType == 0u || itemType == 2u)) return false;          // Accessories only
    if (cat == 5u && itemType == 0u) return false;                              // Not body armor
    if (cat == 6u && itemType == 2u) return false;                              // Not weapons

    // Must not duplicate an attribute already rolled in earlier slots
    const BYTE* pBytes = reinterpret_cast<const BYTE*>(pItem);
    for (uint32_t i = 0; i < slotIdx; ++i) {
        if (pBytes[0x0D + i * 5] == attrId) return false;
    }
    return true;
}

// Writes a deterministic, strong value (upper half of vanilla range) for every relic attr 0xA0..0xD1
static void SetDeterministicRelicValueSEH(
    int32_t* pItem, uint32_t slotIdx, uint8_t attrId, uint32_t itemId, HeroClass cls, const BYTE* pHero) {
    __try {
        uint32_t* pVal = reinterpret_cast<uint32_t*>(reinterpret_cast<BYTE*>(pItem) + 0x0E + slotIdx * 5);
        const uint32_t s = DetSeed(itemId, cls, slotIdx, static_cast<uint32_t>(attrId) + 0x5555u);

        switch (attrId) {
            case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: // Attributes (vanilla 11..15)
            case 0xA6: case 0xA7: case 0xA8: case 0xA9: case 0xAA: case 0xAC: // Resistances (vanilla 11..15)
                *pVal = DetRange(s, 13u, 15u);
                break;
            case 0xAD: case 0xAE: case 0xAF: case 0xB0: case 0xB1:
            case 0xB2: case 0xB3: case 0xB4: case 0xB5:                       // Immunities (vanilla 21..25)
            case 0xB6: case 0xB7:                                             // +Attack, +AC (vanilla 21..25)
            case 0xC1:                                                        // Armor damage (vanilla 21..25)
                *pVal = DetRange(s, 23u, 25u);
                break;
            case 0xB8:                                                        // AC vs Ranged (vanilla 26..30)
                *pVal = DetRange(s, 28u, 30u);
                break;
            case 0xB9:                                                        // Damage % (vanilla 12..18)
                *pVal = DetRange(s, 15u, 18u);
                break;
            case 0xBA: case 0xBB: case 0xBC: case 0xBD:                       // Slayer dmg (vanilla 151..200)
                *pVal = DetRange(s, 175u, 200u);
                break;
            case 0xBE: case 0xC0: case 0xCC:                                  // Crit, Blind, XP (vanilla 13..15)
                *pVal = DetRange(s, 14u, 15u);
                break;
            case 0xBF:                                                        // Damage->Mana (vanilla 15..17)
                *pVal = DetRange(s, 16u, 17u);
                break;
            case 0xC2: case 0xC3: case 0xC4: case 0xC5:                       // Elemental dmg (vanilla 13..18)
                *pVal = DetRange(s, 15u, 18u);
                break;
            case 0xC6:                                                        // Indestructible
                *pVal = 0u;
                break;
            case 0xC7:                                                        // Health Regen (vanilla 4..5)
                *pVal = DetRange(s, 4u, 5u);
                break;
            case 0xC8:                                                        // Mana Regen (vanilla 2)
                *pVal = 2u;
                break;
            case 0xC9: case 0xCA: case 0xCB:                                  // Mana, Stamina, HP (vanilla 41..50)
                *pVal = DetRange(s, 45u, 50u);
                break;
            case 0xCE: {                                                      // RAbilOne -> hero's class skill ONLY
                const uint8_t* skills = kPaladinSkills;
                size_t count = sizeof(kPaladinSkills);
                if (cls == HeroClass::Priest) {
                    skills = kPriestSkills;
                    count = sizeof(kPriestSkills);
                } else if (cls == HeroClass::Thief) {
                    skills = kThiefSkills;
                    count = sizeof(kThiefSkills);
                }
                const uint8_t chosenSkill = skills[SplitMix32(s) % count];
                *pVal = static_cast<uint32_t>(chosenSkill - 0x46u);
                break;
            }
            case 0xD0: {                                                      // RAbilMagicOne -> learned or Church school
                uint32_t learned[7];
                uint32_t nLearned = 0;
                if (pHero) {
                    for (uint32_t sc = 0; sc < 7u; ++sc) {
                        if (pHero[0x120 + sc * 0x20] > 0) {
                            learned[nLearned++] = sc;
                        }
                    }
                }
                if (nLearned > 0) {
                    *pVal = learned[SplitMix32(s) % nLearned];
                } else {
                    *pVal = SplitMix32(s) % 4u; // Allowed Church/Inquisition schools (0..3)
                }
                break;
            }
            default:
                // 0xCF (RAbilThree) and 0xD1 (RAbilMagicAll) stay 0 as set by FUN_0052dc50
                break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static uint32_t __fastcall HookedRollRelicAttr(
    void* pItemMgr, void* unusedEdx, int32_t* pItem, uint32_t slotIdx) {
    if (!g_config.classTailoredUniqueItems || !pItemMgr || !pItem || *pItem < 0) {
        return g_origRollRelicAttr(pItemMgr, unusedEdx, pItem, slotIdx);
    }

    BYTE* pHero = nullptr;
    const HeroClass cls = DetectHeroClassSEH(&pHero);
    if (cls == HeroClass::Unknown) {
        return g_origRollRelicAttr(pItemMgr, unusedEdx, pItem, slotIdx);
    }

    __try {
        const uint32_t itemId = static_cast<uint32_t>(*pItem);
        const BYTE* mgr = reinterpret_cast<const BYTE*>(pItemMgr);
        const uint32_t itemCount = *reinterpret_cast<const uint32_t*>(mgr + 0xA4);
        if (itemId >= itemCount) {
            return g_origRollRelicAttr(pItemMgr, unusedEdx, pItem, slotIdx);
        }

        const BYTE* pDataBuf = *reinterpret_cast<const BYTE* const*>(mgr + 0x8C);
        const uint32_t* pOffsets = *reinterpret_cast<const uint32_t* const*>(mgr + 0xA0);
        if (!pDataBuf || !pOffsets) {
            return g_origRollRelicAttr(pItemMgr, unusedEdx, pItem, slotIdx);
        }

        const BYTE* pDef = pDataBuf + pOffsets[itemId];
        const uint32_t itemType = *reinterpret_cast<const uint32_t*>(pDef);
        const char* itemName = reinterpret_cast<const char*>(pDef + 4);
        const uint32_t slot = slotIdx & 0xFFu;

        auto fnApply = reinterpret_cast<PFN_ApplyAttr>(ADDR_APPLY_ATTR);

        // Preserve Cinemax's signature bonus on relikvie_Inkvizitor (slot 0 -> RDamageDaemon 0xBC)
        if (slot == 0u && _stricmp(itemName, "relikvie_Inkvizitor") == 0) {
            uint32_t ok = fnApply(pItemMgr, nullptr, pItem, 0u, 0xBCu);
            if ((ok & 0xFFu) != 0) {
                SetDeterministicRelicValueSEH(pItem, 0u, 0xBCu, itemId, cls, pHero);
                return 1u;
            }
        }

        const WeightedAttr* pool = kPaladinPool;
        size_t poolLen = sizeof(kPaladinPool) / sizeof(kPaladinPool[0]);
        if (cls == HeroClass::Priest) {
            pool = kPriestPool;
            poolLen = sizeof(kPriestPool) / sizeof(kPriestPool[0]);
        } else if (cls == HeroClass::Thief) {
            pool = kThiefPool;
            poolLen = sizeof(kThiefPool) / sizeof(kThiefPool[0]);
        }

        // Compute total weight of compatible, non-duplicate attributes in the class pool
        uint32_t totalWeight = 0;
        for (size_t i = 0; i < poolLen; ++i) {
            if (IsAttrCompatibleWithItem(itemType, pool[i].attrId, pItem, slot)) {
                totalWeight += pool[i].weight;
            }
        }

        if (totalWeight > 0) {
            for (uint32_t attempt = 0; attempt < 16u; ++attempt) {
                uint32_t roll = DetSeed(itemId, cls, slot, attempt) % totalWeight;
                uint8_t chosenAttr = 0;
                for (size_t i = 0; i < poolLen; ++i) {
                    if (!IsAttrCompatibleWithItem(itemType, pool[i].attrId, pItem, slot)) continue;
                    if (roll < pool[i].weight) {
                        chosenAttr = pool[i].attrId;
                        break;
                    }
                    roll -= pool[i].weight;
                }
                if (chosenAttr != 0) {
                    uint32_t ok = fnApply(pItemMgr, nullptr, pItem, slot, chosenAttr);
                    if ((ok & 0xFFu) != 0) {
                        SetDeterministicRelicValueSEH(pItem, slot, chosenAttr, itemId, cls, pHero);
                        if (!g_loggedFirstRelic) {
                            g_loggedFirstRelic = true;
                            LogInfo("[RelicClassLoot] Generated deterministic %s relic bonus on '%s' (itemId=%u, slot=%u, attr=0x%02X).",
                                    HeroClassName(cls), itemName, itemId, slot, chosenAttr);
                        }
                        return 1u;
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    return g_origRollRelicAttr(pItemMgr, unusedEdx, pItem, slotIdx);
}

void RelicClassLootInit() {
    if (g_relicInit) return;
    g_relicInit = true;

    if (!g_config.classTailoredUniqueItems) {
        LogInfo("[RelicClassLoot] ClassTailoredUniqueItems disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    if (!VerifySignatureSEH(ADDR_ROLL_RELIC_ATTR, kSigRollRelicAttr, sizeof(kSigRollRelicAttr))) {
        LogWarn("[RelicClassLoot] Signature mismatch at 0x%08X (FUN_0052d6e0) - skipping hook.",
                static_cast<unsigned>(ADDR_ROLL_RELIC_ATTR));
        return;
    }

    g_execPage = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_execPage) {
        LogError("[RelicClassLoot] Failed to allocate executable trampoline page.");
        return;
    }

    // 11-byte trampoline for FUN_0052d6e0 (6-byte prologue + JMP 0x0052D6E6)
    memcpy(g_savedRollBytes, reinterpret_cast<const void*>(ADDR_ROLL_RELIC_ATTR), 6);
    memcpy(g_execPage, g_savedRollBytes, 6);
    g_execPage[6] = 0xE9;
    int32_t relBack = static_cast<int32_t>(
        (ADDR_ROLL_RELIC_ATTR + 6) - (reinterpret_cast<uintptr_t>(g_execPage + 6) + 5));
    memcpy(g_execPage + 7, &relBack, 4);
    g_origRollRelicAttr = reinterpret_cast<PFN_RollRelicAttr>(g_execPage);

    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[RelicClassLoot] VirtualProtect failed on FUN_0052d6e0 (err=%lu).", GetLastError());
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
        return;
    }
    uint8_t* pEntry = reinterpret_cast<uint8_t*>(ADDR_ROLL_RELIC_ATTR);
    pEntry[0] = 0xE9;
    int32_t relHook = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedRollRelicAttr) - (ADDR_ROLL_RELIC_ATTR + 5));
    memcpy(pEntry + 1, &relHook, 4);
    pEntry[5] = 0x90;
    VirtualProtect(reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6, oldProt, &oldProt);

    FlushInstructionCache(GetCurrentProcess(), g_execPage, 32);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6);

    g_relicActive = true;
    LogInfo("[RelicClassLoot] Active! Unique/relic items deterministically roll class-tailored bonuses (Paladin/Priest/Thief).");
}

void RelicClassLootShutdown() {
    if (!g_relicInit) return;
    if (g_relicActive) {
        DWORD oldProt = 0;
        if (VirtualProtect(reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), g_savedRollBytes, 6);
            VirtualProtect(reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_ROLL_RELIC_ATTR), 6);
        }
        g_relicActive = false;
    }
    if (g_execPage) {
        VirtualFree(g_execPage, 0, MEM_RELEASE);
        g_execPage = nullptr;
    }
    g_relicInit = false;
}

bool RelicClassLootIsActive() {
    return g_relicActive;
}
