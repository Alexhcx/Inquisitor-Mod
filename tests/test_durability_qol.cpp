#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cmath>
#include "../src/durability_qol.h"
#include "../src/config.h"
#include "../src/logger.h"

// Stub globals/loggers for standalone unit testing
ModConfig g_config;
void LogInfo(const char*, ...) {}
void LogWarn(const char*, ...) {}
void LogError(const char*, ...) {}

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("[FAIL] %s\n", msg); } \
} while (0)

int main() {
    printf("=== Durability & Repair QoL Unit Tests ===\n");

    // 1. Difficulty wear scale & Hard HP compensation
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(0.50f, true, 0) - 0.50) < 1e-6, "Easy keeps 0.50x wear scale");
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(0.50f, true, 1) - 0.50) < 1e-6, "Normal keeps 0.50x wear scale");
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(0.50f, true, 2) - 0.25) < 1e-6, "Hard (2x enemy HP) halves wear scale to 0.25x");
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(0.50f, false, 2) - 0.50) < 1e-6, "Hard without compensation keeps 0.50x");
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(0.0f, true, 2) - 0.0) < 1e-6, "Zero wear scale = indestructible");
    CHECK(std::fabs(DurabilityComputeEffectiveWearScale(1.0f, true, 2) - 0.50) < 1e-6, "1.0x + Hard compensation = 0.50x");

    // 2. Probabilistic wear roll
    CHECK(DurabilityRollScaledAmount(1, 0.0, 0.0) == 0, "Indestructible mode blocks wear");
    CHECK(DurabilityRollScaledAmount(1000000, 0.0, 0.0) == 0, "Indestructible mode blocks shatter");
    CHECK(DurabilityRollScaledAmount(1000000, 0.50, 0.99) == 1000000, "Shatter preserved when wear > 0");
    CHECK(DurabilityRollScaledAmount(1, 0.50, 0.49) == 1, "0.50x roll < 0.50 deals 1 wear");
    CHECK(DurabilityRollScaledAmount(1, 0.50, 0.50) == 0, "0.50x roll >= 0.50 skips wear");
    CHECK(DurabilityRollScaledAmount(1, 0.25, 0.24) == 1, "0.25x (Hard) roll < 0.25 deals 1 wear");
    CHECK(DurabilityRollScaledAmount(1, 0.25, 0.26) == 0, "0.25x (Hard) roll >= 0.25 skips wear");
    CHECK(DurabilityRollScaledAmount(5, 0.50, 0.49) == 3, "Special 5 wear @ 0.50x (expected 2.5) rounds up to 3");
    CHECK(DurabilityRollScaledAmount(5, 0.50, 0.51) == 2, "Special 5 wear @ 0.50x (expected 2.5) rounds down to 2");

    // Verify statistical mean over 10,000 samples for 0.25x wear
    uint32_t totalWear = 0;
    for (int i = 0; i < 10000; ++i) {
        double u = static_cast<double>(i) / 10000.0;
        totalWear += DurabilityRollScaledAmount(1, 0.25, u);
    }
    CHECK(totalWear == 2500, "Exact unbiased 25% wear rate over uniform distribution");

    // 3. Repair price calculation & Trading bug fix
    // Bug fix check: higher Trading & disposition MUST REDUCE repair cost!
    uint32_t costNoTrading   = DurabilityComputeRepairPrice(1200, 0, 100, 0, 0, true, 0.40f);
    uint32_t costMidTrading  = DurabilityComputeRepairPrice(1200, 0, 100, 30, 14, true, 0.40f);  // bonus=100 -> 0.75x
    uint32_t costMaxTrading  = DurabilityComputeRepairPrice(1200, 0, 100, 100, 20, true, 0.40f); // bonus=200 -> 0.50x
    CHECK(costNoTrading == 80, "1200g broken item @ 0.40x, 0 bonus = 80g (1200/6 * 0.40)");
    CHECK(costMidTrading == 60, "1200g broken item @ 0.40x, 100 bonus = 60g (-25% Trading discount)");
    CHECK(costMaxTrading == 40, "1200g broken item @ 0.40x, 200 bonus = 40g (-50% max Trading discount)");
    CHECK(costMaxTrading < costMidTrading && costMidTrading < costNoTrading, "Higher Trading strictly reduces repair price");

    // Partial durability proportional check
    uint32_t costHalfBroken = DurabilityComputeRepairPrice(1200, 50, 100, 0, 0, true, 0.40f);
    CHECK(costHalfBroken == 40, "Half-damaged item costs exact half of fully broken item");

    // End-game enchanted unique item (25,000g) dampening check:
    // Vanilla with Trading 20 + disp 40 charged ~10,000g; fixed + rebalanced should be ~450g!
    uint32_t costEndgameUnique = DurabilityComputeRepairPrice(25000, 0, 100, 40, 20, true, 0.40f);
    CHECK(costEndgameUnique >= 400 && costEndgameUnique <= 500, "25,000g unique fully broken costs ~450g (vs ~10,000g vanilla)");

    // Minimum floor of 1 gold
    uint32_t costTinyDamage = DurabilityComputeRepairPrice(10, 99, 100, 100, 20, true, 0.40f);
    CHECK(costTinyDamage == 1, "Minimum repair cost floor is 1 gold");

    // Negative disposition shouldn't spike price above 1.0x when fixed
    uint32_t costHostile = DurabilityComputeRepairPrice(1200, 0, 100, -50, 0, true, 0.40f);
    CHECK(costHostile == 80, "Negative disposition clamped to 1.00x (no hostile repair gouging)");

    printf("Result: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
