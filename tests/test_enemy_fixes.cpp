#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <vector>

#include "..\src\enemy_fixes.h"
#include "..\src\config.h"

// Minimal stubs so we can link enemy_fixes.cpp standalone
ModConfig g_config;
void LogInfo(const char*, ...) {}
void LogWarn(const char*, ...) {}
void LogError(const char*, ...) {}

static int g_passed = 0;
static int g_failed = 0;

#define EXPECT_TRUE(cond, msg) do { \
    if (cond) { g_passed++; } \
    else { g_failed++; printf("  [FAIL] %s (line %d)\n", msg, __LINE__); } \
} while (0)

#define EXPECT_EQ(a, b, msg) do { \
    auto _a = (a); auto _b = (b); \
    if (_a == _b) { g_passed++; } \
    else { g_failed++; printf("  [FAIL] %s: got %lld expected %lld (line %d)\n", msg, (long long)_a, (long long)_b, __LINE__); } \
} while (0)

// Fake item DB for testing 2H weapon + Shield swap & Schultz Broadsword equip
static bool MockQueryItemInfo(int32_t itemTypeId, uint32_t* outType, uint8_t* outTwoHanded) {
    // ID 10 = Shield (type 1, 2H=0)
    // ID 20 = 2H Axe (type 2, 2H=1)
    // ID 30 = 1H Broadsword (type 2, 2H=0)
    // ID 40 = Potion (type 3, 2H=0)
    if (itemTypeId == 10) { *outType = 1; *outTwoHanded = 0; return true; }
    if (itemTypeId == 20) { *outType = 2; *outTwoHanded = 1; return true; }
    if (itemTypeId == 30) { *outType = 2; *outTwoHanded = 0; return true; }
    if (itemTypeId == 40) { *outType = 3; *outTwoHanded = 0; return true; }
    return false;
}

static void InitCharEntry(uint8_t* entry, const char* name) {
    memset(entry, 0, 0x1040);
    strcpy_s(reinterpret_cast<char*>(entry), 0x28, name);
}

static void SetSkill(uint8_t* entry, size_t idx, uint8_t val) {
    entry[0x00E0 + idx * 0x20] = val;
}

static uint8_t GetSkill(const uint8_t* entry, size_t idx) {
    return entry[0x00E0 + idx * 0x20];
}

int main() {
    printf("=== Phase 10 Enemy Fixes Unit Tests ===\n");

    // 1. Patrol Waypoint Distance Tests (including large coords that would overflow 32-bit int!)
    {
        EnemyWaypoint wps[3] = {
            { 100, 100 },     // closest to (0,0) - vanilla ALWAYS picked this!
            { 5000, 5000 },   // closest to enemy at (4950, 5020)
            { 9000, 9000 }
        };
        EXPECT_EQ(EnemyFixesFindClosestWaypoint(wps, 3, 4950, 5020), 1,
                  "Patrol picks waypoint closest to enemy, not (0,0)");
        EXPECT_EQ(EnemyFixesFindClosestWaypoint(wps, 3, 8900, 9100), 2,
                  "Patrol picks far waypoint when enemy is near it");

        EnemyWaypoint huge[2] = { { 1000, 1000 }, { 60000, 60000 } };
        EXPECT_EQ(EnemyFixesFindClosestWaypoint(huge, 2, 59900, 59900), 1,
                  "Patrol 64-bit distance avoids 32-bit overflow");
    }

    // 2. Full CharType Array Patch Tests (all 15 enemy data & visname fixes)
    {
        constexpr uint32_t kNum = 20;
        std::vector<uint8_t> buf(kNum * 0x1040, 0);
        auto entryAt = [&](uint32_t idx) -> uint8_t* { return buf.data() + idx * 0x1040; };

        // [0] proklety_rytir02: Shield(id=10, cf=17) BEFORE 2H Axe(id=20, cf=17)
        uint8_t itemsRytir[3 * 0x2C] = {};
        *reinterpret_cast<uint32_t*>(itemsRytir + 0 * 0x2C + 0) = 0;  // Potion
        *reinterpret_cast<int32_t*> (itemsRytir + 0 * 0x2C + 4) = 40;
        *reinterpret_cast<uint32_t*>(itemsRytir + 1 * 0x2C + 0) = 17; // Shield (equip)
        *reinterpret_cast<int32_t*> (itemsRytir + 1 * 0x2C + 4) = 10;
        *reinterpret_cast<uint32_t*>(itemsRytir + 2 * 0x2C + 0) = 17; // 2H Axe (equip)
        *reinterpret_cast<int32_t*> (itemsRytir + 2 * 0x2C + 4) = 20;
        InitCharEntry(entryAt(0), "proklety_rytir02");
        *reinterpret_cast<uint8_t**>(entryAt(0) + 0x564) = itemsRytir;
        *reinterpret_cast<uint32_t*>(entryAt(0) + 0x568) = 3;

        // [1] Schultz: Broadsword(id=30, cf=4 -> missing equip bit 1)
        uint8_t itemsSchultz[1 * 0x2C] = {};
        *reinterpret_cast<uint32_t*>(itemsSchultz + 0) = 4;
        *reinterpret_cast<int32_t*> (itemsSchultz + 4) = 30;
        InitCharEntry(entryAt(1), "Schultz");
        *reinterpret_cast<uint8_t**>(entryAt(1) + 0x564) = itemsSchultz;
        *reinterpret_cast<uint32_t*>(entryAt(1) + 0x568) = 1;

        // [2] bat04 (Frost bat): Fire=90, Frost=0
        InitCharEntry(entryAt(2), "bat04");
        entryAt(2)[0x84 + 0] = 40;
        entryAt(2)[0x84 + 1] = 90;
        entryAt(2)[0x84 + 2] = 0;

        // [3] Mansfeld: Poison=0
        InitCharEntry(entryAt(3), "Mansfeld");
        entryAt(3)[0x84 + 4] = 0;

        // [4] TrevoriuvDuch: Phys=0, Poison=0
        InitCharEntry(entryAt(4), "TrevoriuvDuch");
        entryAt(4)[0x84 + 0] = 0;
        entryAt(4)[0x84 + 4] = 0;

        // [5] trpajzlik_king_se_sekerou: missing Undead flag
        InitCharEntry(entryAt(5), "trpajzlik_king_se_sekerou");
        *reinterpret_cast<uint32_t*>(entryAt(5) + 0x64) = 0x0BCC8B41u;

        // [6] Blutenreich: Demon instead of Undead
        InitCharEntry(entryAt(6), "Blutenreich");
        *reinterpret_cast<uint32_t*>(entryAt(6) + 0x64) = 0x80000000u;

        // [7] bat02_super: missing Demon flag
        InitCharEntry(entryAt(7), "bat02_super");
        *reinterpret_cast<uint32_t*>(entryAt(7) + 0x64) = 0x14332707u;

        // [8] Harph: Heretical (idx 4) = 0
        InitCharEntry(entryAt(8), "Harph");

        // [9] YulliettinoDite02: Divine (idx 0) = 0
        InitCharEntry(entryAt(9), "YulliettinoDite02");

        // [10] Hulph: Mel=0, Rng=50
        InitCharEntry(entryAt(10), "Hulph");
        SetSkill(entryAt(10), 7, 0);
        SetSkill(entryAt(10), 8, 50);

        // [11] vojak_mc_srub_01: Mel=15, Rng=0
        InitCharEntry(entryAt(11), "vojak_mc_srub_01");
        SetSkill(entryAt(11), 7, 15);
        SetSkill(entryAt(11), 8, 0);

        // [12] Downay & [13] Gerbert: Mel=0
        InitCharEntry(entryAt(12), "Downay");
        InitCharEntry(entryAt(13), "Gerbert");

        // [14] spider01: Poison eff=20, pwr=0
        InitCharEntry(entryAt(14), "spider01");
        *reinterpret_cast<uint32_t*>(entryAt(14) + 0x64) = (20u << 7);

        // [15] Vallarian: Confusion eff=31, pwr=0, dur=15
        InitCharEntry(entryAt(15), "Vallarian");
        *reinterpret_cast<uint32_t*>(entryAt(15) + 0x64) = (31u << 7) | (15u << 20);

        // [16] inquisitor: bogus eff=7, pwr=0, dur=0
        InitCharEntry(entryAt(16), "inquisitor");
        *reinterpret_cast<uint32_t*>(entryAt(16) + 0x64) = (7u << 7) | 0x40000000u;

        // [17] zena_Almina (scrambled -> "Amelina")
        InitCharEntry(entryAt(17), "zena_Almina");
        wcscpy_s(reinterpret_cast<wchar_t*>(entryAt(17) + 0x500), 0x28, L"Amelina");

        // [18] vlkodlak02_wiz (missing visname)
        InitCharEntry(entryAt(18), "vlkodlak02_wiz");

        // [19] Hill_duch02 (missing visname)
        InitCharEntry(entryAt(19), "Hill_duch02");

        CharTypePatchSummary res = EnemyFixesPatchCharTypeArray(buf.data(), kNum, MockQueryItemInfo);

        EXPECT_EQ(res.entriesModified, 20u, "All 20 test entries modified");
        EXPECT_EQ(res.twoHandShieldSwaps, 1u, "2H/Shield swap count");
        EXPECT_EQ(*reinterpret_cast<int32_t*>(itemsRytir + 1 * 0x2C + 4), 20,
                  "proklety_rytir02 now has 2H Axe before Shield");
        EXPECT_EQ(*reinterpret_cast<int32_t*>(itemsRytir + 2 * 0x2C + 4), 10,
                  "proklety_rytir02 Shield preserved in backpack slot");
        EXPECT_EQ(*reinterpret_cast<uint32_t*>(itemsSchultz + 0), 5u,
                  "Schultz Broadsword now has equip bit 0 set");

        EXPECT_EQ(entryAt(2)[0x84 + 1], 0u,  "bat04 Fire resist = 0");
        EXPECT_EQ(entryAt(2)[0x84 + 2], 90u, "bat04 Frost resist = 90");
        EXPECT_EQ(entryAt(3)[0x84 + 4], 90u, "Mansfeld Poison resist = 90");
        EXPECT_EQ(entryAt(4)[0x84 + 0], 90u, "TrevoriuvDuch Phys resist = 90");
        EXPECT_EQ(entryAt(4)[0x84 + 4], 90u, "TrevoriuvDuch Poison resist = 90");

        EXPECT_TRUE((*reinterpret_cast<uint32_t*>(entryAt(5) + 0x64) & 0x8u) != 0,
                    "trpajzlik_king_se_sekerou has Undead flag");
        EXPECT_TRUE((*reinterpret_cast<uint32_t*>(entryAt(6) + 0x64) & 0x8u) != 0 &&
                    (*reinterpret_cast<uint32_t*>(entryAt(6) + 0x64) & 0x80000000u) == 0,
                    "Blutenreich swapped Demon -> Undead");
        EXPECT_TRUE((*reinterpret_cast<uint32_t*>(entryAt(7) + 0x64) & 0x80000000u) != 0,
                    "bat02_super has Demon flag");

        EXPECT_EQ(GetSkill(entryAt(8), 4), 10u,  "Harph Heretical skill = 10");
        EXPECT_EQ(GetSkill(entryAt(9), 0), 15u,  "YulliettinoDite02 Divine skill = 15");
        EXPECT_EQ(GetSkill(entryAt(10), 7), 50u, "Hulph Melee skill = 50");
        EXPECT_EQ(GetSkill(entryAt(10), 8), 0u,  "Hulph Ranged skill = 0");
        EXPECT_EQ(GetSkill(entryAt(11), 7), 0u,  "vojak_mc_srub_01 Melee = 0");
        EXPECT_EQ(GetSkill(entryAt(11), 8), 15u, "vojak_mc_srub_01 Ranged = 15");
        EXPECT_EQ(GetSkill(entryAt(12), 7), 20u, "Downay Melee = 20");
        EXPECT_EQ(GetSkill(entryAt(13), 7), 30u, "Gerbert Melee = 30");

        const uint32_t sp1Abils = *reinterpret_cast<uint32_t*>(entryAt(14) + 0x64);
        EXPECT_EQ((sp1Abils & 0xFE000u) >> 13, 25u, "spider01 Poison power = 25");

        const uint32_t valAbils = *reinterpret_cast<uint32_t*>(entryAt(15) + 0x64);
        EXPECT_EQ((valAbils & 0xFE000u) >> 13, 30u, "Vallarian Confusion power = 30");

        const uint32_t inqAbils = *reinterpret_cast<uint32_t*>(entryAt(16) + 0x64);
        EXPECT_EQ(inqAbils & 0x03FFFF80u, 0u, "inquisitor bogus 0-pwr/0-dur on-hit cleared");
        EXPECT_TRUE((inqAbils & 0x40000000u) != 0, "inquisitor humanoid flag preserved");

        EXPECT_TRUE(wcscmp(reinterpret_cast<const wchar_t*>(entryAt(17) + 0x500), L"Almina") == 0,
                    "zena_Almina visname fixed to Almina");
        EXPECT_TRUE(wcscmp(reinterpret_cast<const wchar_t*>(entryAt(18) + 0x500), L"Werewolf Lord") == 0,
                    "vlkodlak02_wiz visname fixed to Werewolf Lord");
        EXPECT_TRUE(wcscmp(reinterpret_cast<const wchar_t*>(entryAt(19) + 0x500), L"Ghost") == 0,
                    "Hill_duch02 visname fixed to Ghost");
        EXPECT_EQ(entryAt(18)[0xFF5], 1u, "vlkodlak02_wiz AttribNameGroup set to 1");
    }

    printf("Result: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
