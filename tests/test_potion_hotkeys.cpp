#ifndef POTION_HOTKEYS_UNIT_TEST
#define POTION_HOTKEYS_UNIT_TEST
#endif
#include "../src/potion_hotkeys.h"
#include <cstdio>
#include <cstring>

static int g_pass = 0;
static int g_fail = 0;

static void Expect(bool cond, const char* msg) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        printf("  [FAIL] %s\n", msg);
    }
}

static void MakePotionBytes(uint8_t out[0x26], int32_t itemId,
                            int8_t eff0, uint32_t q0,
                            int8_t eff1 = -1, uint32_t q1 = 0) {
    memset(out, 0, 0x26);
    memcpy(out, &itemId, sizeof(itemId));
    for (int i = 0; i < 5; ++i) {
        out[0x0D + i * 5] = 0xFFu;
    }
    if (eff0 != -1) {
        out[0x0D] = static_cast<uint8_t>(eff0);
        memcpy(out + 0x0E, &q0, sizeof(q0));
    }
    if (eff1 != -1) {
        out[0x0D + 5] = static_cast<uint8_t>(eff1);
        memcpy(out + 0x0E + 5, &q1, sizeof(q1));
    }
}

int main() {
    printf("=== Potion Hotkeys Unit Tests ===\n");

    // 1. Effect code mapping
    Expect(PotionHotkeysEffectCode(PotionHotkeyKind::Health)  == static_cast<int8_t>(0xF5), "Health effect = 0xF5 (-11)");
    Expect(PotionHotkeysEffectCode(PotionHotkeyKind::Mana)    == static_cast<int8_t>(0xF6), "Mana effect = 0xF6 (-10)");
    Expect(PotionHotkeysEffectCode(PotionHotkeyKind::Stamina) == static_cast<int8_t>(0xF7), "Stamina effect = 0xF7 (-9)");

    // 2. Analyze pure and hybrid potions
    uint8_t pot[0x26];
    bool isPure = false;
    uint32_t quality = 0;

    MakePotionBytes(pot, 10, static_cast<int8_t>(0xF5), 3);
    Expect(PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Health, &isPure, &quality) && isPure && quality == 3,
           "Pure Health potion Q3 detected");
    Expect(!PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Stamina, &isPure, &quality),
           "Health potion rejected for Stamina");
    Expect(!PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Mana, &isPure, &quality),
           "Health potion rejected for Mana");

    MakePotionBytes(pot, 11, static_cast<int8_t>(0xF7), 4);
    Expect(PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Stamina, &isPure, &quality) && isPure && quality == 4,
           "Pure Stamina potion Q4 detected");

    MakePotionBytes(pot, 12, static_cast<int8_t>(0xF6), 5);
    Expect(PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Mana, &isPure, &quality) && isPure && quality == 5,
           "Pure Mana potion Q5 detected");

    MakePotionBytes(pot, 13, static_cast<int8_t>(0xF0), 2, static_cast<int8_t>(0xF5), 4);
    Expect(PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Health, &isPure, &quality) && !isPure && quality == 4,
           "Hybrid Strength+Health potion detected as non-pure Q4");

    MakePotionBytes(pot, -1, static_cast<int8_t>(0xF5), 3);
    Expect(!PotionHotkeysAnalyzeInstance(pot, PotionHotkeyKind::Health, &isPure, &quality),
           "Empty slot (-1) rejected");

    // 3. Selection priority: Pure Quickbar > Pure Inventory > Hybrid Quickbar > Hybrid Inventory
    Expect(PotionHotkeysSelectBest(nullptr, 0, true) == -1, "Empty list returns -1");

    {
        PotionCandidate cands[4] = {
            {0, 0, false, false, 5}, // hybrid inv Q5
            {-3, 2, true, false, 5}, // hybrid quickbar slot 2
            {1, 0, false, true,  2}, // pure inv Q2
            {-3, 5, true, true,  1}  // pure quickbar slot 5
        };
        Expect(PotionHotkeysSelectBest(cands, 4, true) == 3, "Pure Quickbar beats Pure Inventory & Hybrids");
    }

    {
        PotionCandidate cands[3] = {
            {-3, 7, true, true, 5},
            {-3, 2, true, true, 1},
            {-3, 4, true, true, 3}
        };
        Expect(PotionHotkeysSelectBest(cands, 3, true) == 1, "Quickbar respects leftmost slot order");
    }

    {
        PotionCandidate cands[3] = {
            {0, 0, false, true, 2},
            {1, 0, false, true, 5},
            {2, 0, false, true, 3}
        };
        Expect(PotionHotkeysSelectBest(cands, 3, true) == 1, "Inventory prefers strongest when preferStrongest=true");
        Expect(PotionHotkeysSelectBest(cands, 3, false) == 0, "Inventory prefers weakest when preferStrongest=false");
    }

    {
        PotionCandidate cands[2] = {
            {0, 0, false, false, 5}, // hybrid inv
            {-3, 1, true, false, 2}  // hybrid quickbar
        };
        Expect(PotionHotkeysSelectBest(cands, 2, true) == 1, "Hybrid Quickbar beats Hybrid Inventory");
    }

    // 4. Stat ID mapping & Full-resource guard
    Expect(PotionHotkeysCurrentStatId(PotionHotkeyKind::Health)  == 5u && PotionHotkeysMaxStatId(PotionHotkeyKind::Health)  == 14u, "Health stat IDs = 5/14");
    Expect(PotionHotkeysCurrentStatId(PotionHotkeyKind::Stamina) == 6u && PotionHotkeysMaxStatId(PotionHotkeyKind::Stamina) == 15u, "Stamina stat IDs = 6/15");
    Expect(PotionHotkeysCurrentStatId(PotionHotkeyKind::Mana)    == 7u && PotionHotkeysMaxStatId(PotionHotkeyKind::Mana)    == 16u, "Mana stat IDs = 7/16");

    Expect(PotionHotkeysIsResourceFull(100, 100), "100/100 is full");
    Expect(PotionHotkeysIsResourceFull(120, 100), "120/100 (overcapped) is full");
    Expect(!PotionHotkeysIsResourceFull(99, 100), "99/100 is NOT full");
    Expect(!PotionHotkeysIsResourceFull(0, 0),    "0/0 (invalid max) is NOT full");

    // 5. Pure resource potion detection (for BlockPotionWhenFull)
    PotionHotkeyKind pureKind = PotionHotkeyKind::Health;
    MakePotionBytes(pot, 10, static_cast<int8_t>(0xF5), 3);
    Expect(PotionHotkeysDetectPureResource(pot, &pureKind) && pureKind == PotionHotkeyKind::Health, "Pure Health detected");
    MakePotionBytes(pot, 11, static_cast<int8_t>(0xF7), 2);
    Expect(PotionHotkeysDetectPureResource(pot, &pureKind) && pureKind == PotionHotkeyKind::Stamina, "Pure Stamina detected");
    MakePotionBytes(pot, 12, static_cast<int8_t>(0xF6), 5);
    Expect(PotionHotkeysDetectPureResource(pot, &pureKind) && pureKind == PotionHotkeyKind::Mana, "Pure Mana detected");
    MakePotionBytes(pot, 13, static_cast<int8_t>(0xF0), 2, static_cast<int8_t>(0xF5), 4);
    Expect(!PotionHotkeysDetectPureResource(pot, &pureKind), "Hybrid Strength+Health NOT blocked as pure resource");
    MakePotionBytes(pot, 14, static_cast<int8_t>(0xF0), 3);
    Expect(!PotionHotkeysDetectPureResource(pot, &pureKind), "Pure Strength buff potion NOT blocked");

    // 6. Blocked Numpad DIK codes (1-9 blocked; +/-/0/arrows/WASD NOT blocked)
    const uint8_t blocked[9] = {0x47, 0x48, 0x49, 0x4B, 0x4C, 0x4D, 0x4F, 0x50, 0x51};
    bool allBlocked = true;
    for (uint8_t b : blocked) {
        if (!PotionHotkeysIsBlockedNumpadDik(b)) allBlocked = false;
    }
    Expect(allBlocked, "All DIK_NUMPAD1..9 codes are blocked");
    Expect(!PotionHotkeysIsBlockedNumpadDik(0x4Au), "DIK_SUBTRACT (zoom -) NOT blocked");
    Expect(!PotionHotkeysIsBlockedNumpadDik(0x4Eu), "DIK_ADD (zoom +) NOT blocked");
    Expect(!PotionHotkeysIsBlockedNumpadDik(0x52u), "DIK_NUMPAD0 (zoom reset) NOT blocked");
    Expect(!PotionHotkeysIsBlockedNumpadDik(0x02u), "DIK_1 (top row quickslot 1) NOT blocked");

    printf("Result: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
