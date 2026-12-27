#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include "../src/spell_fixes.h"
#include "../src/config.h"
#include "../src/logger.h"

// Minimal stubs for linking spell_fixes.cpp directly in unit tests
ModConfig g_config;
void LogInfo(const char*, ...) {}
void LogWarn(const char*, ...) {}
void LogError(const char*, ...) {}

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        printf("[FAIL] %s\n", msg); \
        g_failures++; \
    } else { \
        printf("[PASS] %s\n", msg); \
    } \
} while (0)

static void MakeBuff(uint8_t out[0x58], uint8_t type, uint32_t param, uint8_t spellId,
                     uint8_t statId, float value, int32_t tickDelta) {
    memset(out, 0, 0x58);
    out[0x04] = type;
    memcpy(out + 0x08, &param, 4);
    out[0x0D] = spellId;
    out[0x14] = statId;
    memcpy(out + 0x18, &value, 4);
    memcpy(out + 0x40, &tickDelta, 4);
}

int main() {
    printf("=== Inquisitor Mod Phase 9 Spell Fixes Unit Tests ===\n");

    uint8_t b[0x58];

    // 1. Purge (0x20): Positive buffs MUST be preserved
    MakeBuff(b, 0x00, 0, 0x28, 0x16, 20.0f, 0); // Bless (+20 Attack)
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Bless (+Attack)");

    MakeBuff(b, 0x00, 0, 0x21, 0x08, 30.0f, 0); // Protection (+30% Phys Res)
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Protection");

    MakeBuff(b, 0x00, 0, 0x39, 0x05, 0.0f, +1); // Regeneration (+1 HP tick)
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Regeneration (+HP tick)");

    MakeBuff(b, 0x1D, 4, 0x43, 0x05, 0.0f, 0); // Halo
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Halo");

    MakeBuff(b, 0x00, 0, 0x3C, 0x14, 15.0f, 0); // Insight (+Mana Regen)
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Insight (+Mana Regen)");

    MakeBuff(b, 0x14, 0, 0x2D, 0x00, 0.50f, 0); // Reflect Wounds
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 100), "Purge preserves Reflect Wounds");

    // 2. Purge (0x20): Negative conditions & previously unreachable types MUST be removed
    MakeBuff(b, 0x01, 50, 0x0C, 0xFF, 0.0f, 0); // Poison
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 20), "Purge removes Poison (type 1)");

    MakeBuff(b, 0x05, (30u << 24), 0x07, 0x00, 0.0f, -1); // Plague danger 30
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Plague when danger <= power");
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 20), "Purge respects power check on Plague when danger > power");

    MakeBuff(b, 0x03, 1, 0x19, 0xFF, 0.0f, 0); // Crucifixion paralysis
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Crucifixion paralysis");

    MakeBuff(b, 0x10, 0, 0x38, 0xFF, 0.7f, 0); // Storm Movement Slow (formerly dead code!)
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Slow (type 0x10 - formerly dead code)");

    MakeBuff(b, 0x0F, 0, 0xFF, 0xFF, 0.0f, 0);
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes type 0x0F (formerly dead code)");

    MakeBuff(b, 0x23, 0, 0xFF, 0xFF, 0.0f, 0);
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes type 0x23 (formerly dead code)");

    MakeBuff(b, 0x0C, 0, 0xFF, 0x16, -25.0f, 0); // Attack debuff (formerly dead code!)
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Attack debuff 0x0C when |-25| <= 40");
    CHECK(!SpellFixesShouldPurgeRemoveBuff(b, 10), "Purge skips Attack debuff 0x0C when |-25| > 10");

    MakeBuff(b, 0x15, 0, 0x0F, 0x00, 0.0f, 0); // Frost paralysis
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Frost paralysis (0x15)");

    MakeBuff(b, 0x00, 1, 0x12, 0x05, 0.0f, -1); // Infernal Flames DoT
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes negative HP DoT");

    MakeBuff(b, 0x00, 0, 0x32, 0x00, -10.0f, 0); // Overdose -STR
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Overdose stat debuff");

    MakeBuff(b, 0x00, 0, 0x38, 0x3A, 1000.0f, 0); // Storm stat 0x3A debuff
    CHECK(SpellFixesShouldPurgeRemoveBuff(b, 40), "Purge removes Storm stat 0x3A debuff");

    // 3. Regeneration (0x39): Rank 4 longer & faster + 25ms tick floor at X >= 30
    int32_t tickMs = 0, durMs = 0;
    SpellFixesComputeRegeneration(15, 3, &tickMs, &durMs);
    CHECK(tickMs == 225 && durMs == 15000, "Regeneration Rank 3 lvl 15: tick=225ms, dur=15000ms");

    SpellFixesComputeRegeneration(16, 4, &tickMs, &durMs);
    CHECK(tickMs == 140 && durMs == 24000, "Regeneration Rank 4 lvl 16: tick=140ms, dur=24000ms (longer than R3!)");

    SpellFixesComputeRegeneration(30, 4, &tickMs, &durMs);
    CHECK(tickMs == 25 && durMs == 45000, "Regeneration Rank 4 lvl 30: tick clamped to 25ms (no zero/underflow!)");

    SpellFixesComputeRegeneration(40, 4, &tickMs, &durMs);
    CHECK(tickMs == 25 && durMs == 60000, "Regeneration Rank 4 lvl 40: tick clamped to 25ms");

    // 4. Insight (0x3C) Mana Regeneration bonus
    CHECK(SpellFixesComputeInsightManaRegen(1) == 5.0f,  "Insight R1 mana regen = +0.5/s (stat 0x14 = 5)");
    CHECK(SpellFixesComputeInsightManaRegen(2) == 10.0f, "Insight R2 mana regen = +1.0/s (stat 0x14 = 10)");
    CHECK(SpellFixesComputeInsightManaRegen(3) == 15.0f, "Insight R3 mana regen = +1.5/s (stat 0x14 = 15)");
    CHECK(SpellFixesComputeInsightManaRegen(4) == 20.0f, "Insight R4 mana regen = +2.0/s (stat 0x14 = 20)");

    // 5. Mana Cost uint8 underflow clamp
    CHECK(SpellFixesClampManaCost(0) == 1,     "Mana clamp: 0 -> 1");
    CHECK(SpellFixesClampManaCost(255) == 1,   "Mana clamp: 255 (-1 underflow) -> 1");
    CHECK(SpellFixesClampManaCost(254) == 1,   "Mana clamp: 254 (-2 underflow) -> 1");
    CHECK(SpellFixesClampManaCost(125) == 125, "Mana clamp: 125 (max real cost) unchanged");
    CHECK(SpellFixesClampManaCost(5) == 5,     "Mana clamp: 5 unchanged");

    // 6. Holy Ground (0x2F) DoT scaling
    CHECK(SpellFixesComputeHolyGroundTickDamage(15) == -15, "Holy Ground lvl 15 tick = -15 HP");
    CHECK(SpellFixesComputeHolyGroundTickIntervalMs(3) == 1000, "Holy Ground R3 interval = 1000ms (-X HP/s)");
    CHECK(SpellFixesComputeHolyGroundTickIntervalMs(4) == 500,  "Holy Ground R4 interval = 500ms (-2X HP/s)");

    printf("\n=== Spell Fixes Unit Test Result: %d failure(s) ===\n", g_failures);
    return g_failures;
}
