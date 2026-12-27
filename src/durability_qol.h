#pragma once
#include <cstdint>

struct DurabilityQoLStatus {
    bool armorWearOnHitOnlyApplied;
    bool noDoubleWeaponWearOnMissApplied;
    bool wearRateHookApplied;
    bool repairPriceHookApplied;
};

// Pure-logic helpers (shared between live hooks and unit tests)

// Returns the effective durability wear multiplier after optional difficulty HP compensation.
// difficulty: 0 = Easy/Novice (0.5x enemy HP), 1 = Normal/Paladin (1.0x), 2 = Hard/Inquisitor (2.0x)
double DurabilityComputeEffectiveWearScale(float baseWearScale,
                                           bool compensateDifficulty,
                                           uint8_t difficulty);

// Probabilistically scales an integer durability damage amount using an unbiased fractional roll
// (rngUnit in [0.0, 1.0)). Instant-shatter effects (amount >= 10000) stay intact unless effScale <= 0.
uint32_t DurabilityRollScaledAmount(uint32_t rawAmount,
                                    double effScale,
                                    double rngUnit);

// Computes fixed & rebalanced shop repair cost:
//   - Fixes the vanilla inverted Trading/disposition bug (higher Trading & friendliness now DISCOUNT repair cost)
//   - Applies gentle dampening to inflated magic-enchantment item value above 2,500 gold
//   - Scales proportionally by missing durability fraction and user-configured repairCostScale
uint32_t DurabilityComputeRepairPrice(uint32_t baseItemValue,
                                      uint32_t curDurability,
                                      uint32_t maxDurability,
                                      int32_t shopDisposition,
                                      int32_t tradingLevel,
                                      bool fixTradingDiscountBug,
                                      float repairCostScale);

void DurabilityQoLInit();
void DurabilityQoLShutdown();
DurabilityQoLStatus DurabilityQoLGetStatus();
