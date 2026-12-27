#include "stamina_qol.h"
#include "camera_zoom.h"
#include "config.h"
#include "engine_patches.h"
#include "logger.h"
#include <cmath>
#include <cstdint>
#include <cstring>

// Verified Inquisitor.exe v1.10.18 addresses (ImageBase 0x00400000, NO ASLR)
static constexpr uintptr_t ADDR_ROOT_PTR          = 0x006FFA50u; // DAT_006ffa50
static constexpr uintptr_t ADDR_SCREEN_WIDTH      = 0x0085D400u; // DAT_0085d400
static constexpr uintptr_t ADDR_SCREEN_HEIGHT     = 0x0085D368u; // DAT_0085d368
static constexpr uintptr_t ADDR_DEATH_ANIM_TABLE  = 0x00688340u; // DAT_00688340 (used in FUN_00486810)

static constexpr uintptr_t ADDR_IS_HOSTILE        = 0x0042E5E0u; // FUN_0042e5e0 (__thiscall/stdcall, RET 0xC)
static constexpr uintptr_t ADDR_GET_STAT          = 0x004853A0u; // FUN_004853a0 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_IS_SKILL_ACTIVE   = 0x00486510u; // FUN_00486510 (__thiscall, RET 0xC)
static constexpr uintptr_t ADDR_MODIFY_STAMINA    = 0x00487510u; // FUN_00487510 (__thiscall, RET 0x8)

// Exact 26-byte signature at 0x00486F9B inside FUN_00486810:
//   00486f9b: 6A 00                PUSH 0x0
//   00486f9d: 6A 00                PUSH 0x0
//   00486f9f: 6A 13                PUSH 0x13
//   00486fa1: 8B 4D C4             MOV ECX, [EBP - 0x3C]
//   00486fa4: E8 F7 E3 FF FF       CALL 0x004853a0        <-- patch 4-byte rel32 at 0x00486FA5
//   00486fa9: 89 45 F0             MOV [EBP - 0x10], EAX
//   00486fac: 8B 55 C4             MOV EDX, [EBP - 0x3C]
//   00486faf: 89 95 3C FF FF FF    MOV [EBP - 0xC4], EDX
static constexpr uintptr_t ADDR_REGEN_SIG         = 0x00486F9Bu;
static constexpr uintptr_t ADDR_REGEN_CALL        = 0x00486FA4u;

static const uint8_t kSigStaminaRegenCall[26] = {
    0x6A, 0x00,
    0x6A, 0x00,
    0x6A, 0x13,
    0x8B, 0x4D, 0xC4,
    0xE8, 0xF7, 0xE3, 0xFF, 0xFF,
    0x89, 0x45, 0xF0,
    0x8B, 0x55, 0xC4,
    0x89, 0x95, 0x3C, 0xFF, 0xFF, 0xFF
};

static constexpr int       MAX_MAP_SLOTS          = 0x11;   // 17 maps (matches FUN_00450cb0)
static constexpr int       MAX_CHAR_SLOTS         = 0xD8;   // 216 characters per map
static constexpr uint8_t   SKILL_STEALTH          = 0x62;   // Stealth / Sneaking
static constexpr uint32_t  CLOSE_ENEMY_DIST_PX    = 350u;   // Always in combat if enemy within 350px
static constexpr uint32_t  ALERT_ENEMY_DIST_PX    = 700u;   // Always in combat if enemy sees/hears us within 700px
static constexpr DWORD     COMBAT_CACHE_MS        = 100u;   // Re-evaluate enemy scan at most every 100ms
static constexpr int64_t   MIN_MS_PER_POINT       = 20;     // Cap at 50 stamina/sec (prevents div-by-zero)

using PFN_IsHostile      = uint8_t  (__fastcall*)(void* pGame, void* unusedEdx, int mapIdx, int charA, int charB);
using PFN_GetStat        = uint32_t (__fastcall*)(void* pChar, void* unusedEdx, uint32_t statId, uint32_t* pOutBase, uint32_t flags);
using PFN_IsSkillActive  = uint8_t  (__fastcall*)(void* pChar, void* unusedEdx, uint32_t skillId, uint32_t lo, uint32_t hi);
using PFN_ModifyStamina  = uint32_t (__fastcall*)(void* pChar, void* unusedEdx, int32_t delta, uint32_t apply);

struct MoveRegenSlot {
    const void* charPtr = nullptr;
    int64_t     lastClockMs = 0;
    int64_t     accumMs = 0;
    bool        active = false;
};

static bool          g_staminaInit = false;
static bool          g_staminaHookActive = false;
static uint8_t       g_savedCallDisp[4] = {0};

// Cached combat state (main game thread only)
static DWORD         g_lastCombatCheckTick = 0;
static int           g_lastCombatMapIdx = -1;
static bool          g_lastOutOfCombat = false;
static bool          g_loggedFirstBoost = false;
static MoveRegenSlot g_moveSlots[MAX_CHAR_SLOTS];

static bool VerifySignatureSEH(uintptr_t addr, const uint8_t* sig, size_t len) {
    __try {
        return memcmp(reinterpret_cast<const void*>(addr), sig, len) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsCharAliveSEH(const BYTE* pChar) {
    if (!pChar) return false;
    // Current HP (+0x9C4), corpse/removed (+0xCE0 != -1), inactive (+0x10 == -3)
    const uint32_t hp = *reinterpret_cast<const uint32_t*>(pChar + 0x9C4);
    if (hp == 0) return false;
    const int32_t deadFlag = *reinterpret_cast<const int32_t*>(pChar + 0xCE0);
    if (deadFlag != -1) return false;
    const int32_t partyState = *reinterpret_cast<const int32_t*>(pChar + 0x10);
    if (partyState == -3) return false;

    const BYTE* pGfx = *reinterpret_cast<const BYTE* const*>(pChar);
    if (pGfx) {
        const int32_t animRaw = *reinterpret_cast<const int32_t*>(pGfx + 0x44);
        const uint32_t animMasked = (animRaw == -1) ? 0xFFFFFFFFu : (static_cast<uint32_t>(animRaw) & 0xFFFFFFF8u);
        const BYTE* pGfxType = *reinterpret_cast<const BYTE* const*>(pGfx + 0x34);
        if (pGfxType) {
            const uint16_t* pModelId = *reinterpret_cast<const uint16_t* const*>(pGfxType + 0x14);
            if (pModelId) {
                const uint32_t deathAnim = reinterpret_cast<const uint32_t*>(ADDR_DEATH_ANIM_TABLE)[*pModelId];
                if (animMasked == deathAnim) return false;
            }
        }
    }
    return true;
}

static int AbsInt(int v) {
    return (v < 0) ? -v : v;
}

// Returns true if ANY living hostile enemy is on screen, aggroed on the party,
// alerted nearby, or in close proximity.
static bool HasHostileThreatOnMapSEH(int mapIdx, int selfCharIdx) {
    __try {
        if (mapIdx < 0 || mapIdx >= MAX_MAP_SLOTS) return true;
        if (selfCharIdx < 0 || selfCharIdx >= MAX_CHAR_SLOTS) return true;

        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return true;
        BYTE* pGame = *reinterpret_cast<BYTE* const*>(pRoot);
        if (!pGame) return true;

        const BYTE* pLevel = *reinterpret_cast<const BYTE* const*>(pGame + 0x60 + mapIdx * 4);
        if (!pLevel) return true;

        // Active hero index (*pGame); fall back to selfCharIdx if hero is on another map/invalid
        int refIdx = *reinterpret_cast<const int32_t*>(pGame);
        if (refIdx < 0 || refIdx >= MAX_CHAR_SLOTS) {
            refIdx = selfCharIdx;
        }
        const BYTE* pRefChar = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + refIdx * 4);
        if (!pRefChar) {
            refIdx = selfCharIdx;
            pRefChar = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + refIdx * 4);
        }
        if (!pRefChar) return true;

        // Compute zoom-aware on-screen half-extents in world pixels
        int screenW = *reinterpret_cast<const int32_t*>(ADDR_SCREEN_WIDTH);
        int screenH = *reinterpret_cast<const int32_t*>(ADDR_SCREEN_HEIGHT);
        if (screenW < 640 || screenW > 8192) screenW = 1024;
        if (screenH < 480 || screenH > 4320) screenH = 768;

        float zoom = 1.0f;
        CameraZoomState zs = CameraZoomGetState();
        if (zs.enabled && zs.effectiveZoom > 0.25f && zs.effectiveZoom < 4.0f) {
            zoom = zs.effectiveZoom;
        }
        int visW = static_cast<int>(static_cast<float>(screenW) / zoom);
        int visH = static_cast<int>(static_cast<float>(screenH) / zoom);
        if (visW < 1024) visW = 1024;
        if (visH < 768)  visH = 768;
        const int halfW = (visW / 2) + 64;
        const int halfH = (visH / 2) + 64;

        bool hasRefPos = false;
        int refX = 0;
        int refY = 0;
        const BYTE* pRefGfx = *reinterpret_cast<const BYTE* const*>(pRefChar);
        if (pRefGfx) {
            refX = *reinterpret_cast<const int32_t*>(pRefGfx + 0x10);
            refY = *reinterpret_cast<const int32_t*>(pRefGfx + 0x14);
            hasRefPos = true;
        }

        auto fnIsHostile = reinterpret_cast<PFN_IsHostile>(ADDR_IS_HOSTILE);

        for (int i = 0; i < MAX_CHAR_SLOTS; ++i) {
            if (i == refIdx) continue;
            const BYTE* pOther = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + i * 4);
            if (!pOther) continue;

            // Fast skip: party members (faction/owner < 0x10) cannot be enemies in SP
            if (pOther[0xD1E] < 0x10) continue;

            if (!IsCharAliveSEH(pOther)) continue;

            // Verify hostility via engine's own faction/spell matrix
            if (fnIsHostile(pGame, nullptr, mapIdx, refIdx, i) == 0) {
                continue;
            }

            // 1. Enemy actively targeting / aggroed on any party member?
            const int32_t enemyTarget = *reinterpret_cast<const int32_t*>(pOther + 0xACC);
            if (enemyTarget >= 0 && enemyTarget < MAX_CHAR_SLOTS) {
                const BYTE* pTarget = *reinterpret_cast<const BYTE* const*>(pLevel + 4 + enemyTarget * 4);
                if (pTarget && pTarget[0xD1E] < 0x10) {
                    return true;
                }
            }

            // 2. Visibility / distance matrix against reference hero (and self if companion)
            const uint32_t visRefToEnemy = *reinterpret_cast<const uint32_t*>(
                pLevel + 0x578 + refIdx * 0x360 + i * 4);
            const uint32_t visEnemyToRef = *reinterpret_cast<const uint32_t*>(
                pLevel + 0x578 + i * 0x360 + refIdx * 4);
            const uint32_t distRef = visRefToEnemy & 0x0FFFFFFFu;

            if (distRef < CLOSE_ENEMY_DIST_PX) {
                return true;
            }
            if ((visEnemyToRef & 0xC0000000u) != 0 && distRef < ALERT_ENEMY_DIST_PX) {
                return true;
            }

            // 3. Visible on screen to the hero?
            if ((visRefToEnemy & 0x40000000u) != 0) {
                const BYTE* pOtherGfx = *reinterpret_cast<const BYTE* const*>(pOther);
                if (hasRefPos && pOtherGfx) {
                    const int otherX = *reinterpret_cast<const int32_t*>(pOtherGfx + 0x10);
                    const int otherY = *reinterpret_cast<const int32_t*>(pOtherGfx + 0x14);
                    if (AbsInt(otherX - refX) <= halfW && AbsInt(otherY - refY) <= halfH) {
                        return true;
                    }
                } else if (distRef <= static_cast<uint32_t>(halfW)) {
                    return true;
                }
            }

            // 4. If checking for a companion standing away from hero, check companion proximity/sight too
            if (selfCharIdx != refIdx) {
                const uint32_t visSelfToEnemy = *reinterpret_cast<const uint32_t*>(
                    pLevel + 0x578 + selfCharIdx * 0x360 + i * 4);
                const uint32_t visEnemyToSelf = *reinterpret_cast<const uint32_t*>(
                    pLevel + 0x578 + i * 0x360 + selfCharIdx * 4);
                const uint32_t distSelf = visSelfToEnemy & 0x0FFFFFFFu;
                if (distSelf < CLOSE_ENEMY_DIST_PX) {
                    return true;
                }
                if (((visSelfToEnemy | visEnemyToSelf) & 0xC0000000u) != 0 && distSelf < ALERT_ENEMY_DIST_PX) {
                    return true;
                }
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true; // Fail safe: treat as in combat on any unexpected pointer state
    }
}

static bool IsOutOfCombatCached(int mapIdx, int charIdx) {
    const DWORD nowTick = GetTickCount();
    if (mapIdx == g_lastCombatMapIdx && (nowTick - g_lastCombatCheckTick) < COMBAT_CACHE_MS) {
        return g_lastOutOfCombat;
    }
    const bool threat = HasHostileThreatOnMapSEH(mapIdx, charIdx);
    g_lastCombatCheckTick = nowTick;
    g_lastCombatMapIdx = mapIdx;
    g_lastOutOfCombat = !threat;
    return g_lastOutOfCombat;
}

static bool ReadGameClockMsSEH(int64_t* outNowMs) {
    __try {
        int* pRoot = *reinterpret_cast<int* const*>(ADDR_ROOT_PTR);
        if (!pRoot) return false;
        const BYTE* pTimeMgr = *reinterpret_cast<const BYTE* const*>(reinterpret_cast<const BYTE*>(pRoot) + 0x0C);
        if (!pTimeMgr) return false;
        *outNowMs = *reinterpret_cast<const int64_t*>(pTimeMgr + 0x08);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Replaces CALL 0x004853a0(stat=0x13, 0, 0) at VA 0x00486FA4 inside FUN_00486810.
static uint32_t __fastcall HookedGetStaminaRegenRate(
    void* pCharVoid, void* unusedEdx, uint32_t statId, uint32_t* pOutBase, uint32_t flags) {
    auto fnGetStat = reinterpret_cast<PFN_GetStat>(ADDR_GET_STAT);
    const uint32_t vanillaRate = fnGetStat(pCharVoid, unusedEdx, statId, pOutBase, flags);

    if (!g_config.fastOutOfCombatStaminaRegen || !pCharVoid || statId != 0x13u) {
        return vanillaRate;
    }

    const int32_t baseRate = static_cast<int32_t>(vanillaRate);
    if (baseRate <= 0) {
        return vanillaRate;
    }

    float mult = g_config.outOfCombatStaminaRegenMultiplier;
    if (mult < 1.0f) mult = 1.0f;
    if (mult > 20.0f) mult = 20.0f;

    __try {
        BYTE* pChar = reinterpret_cast<BYTE*>(pCharVoid);

        // Party members ONLY (player hero + companions/summons have owner/faction byte < 0x10)
        if (pChar[0xD1E] >= 0x10) {
            return vanillaRate;
        }

        const int mapIdx  = *reinterpret_cast<const int32_t*>(pChar + 0x08);
        const int charIdx = *reinterpret_cast<const int32_t*>(pChar + 0x0C);
        if (mapIdx < 0 || mapIdx >= MAX_MAP_SLOTS || charIdx < 0 || charIdx >= MAX_CHAR_SLOTS) {
            return vanillaRate;
        }

        MoveRegenSlot& slot = g_moveSlots[charIdx];
        const bool outOfCombat = IsOutOfCombatCached(mapIdx, charIdx);
        if (!outOfCombat) {
            slot.active = false;
            slot.accumMs = 0;
            return vanillaRate;
        }

        const int32_t maxStamina = static_cast<int32_t>(fnGetStat(pCharVoid, nullptr, 0x0Fu, nullptr, 0));
        if (maxStamina <= 0) {
            slot.active = false;
            return vanillaRate;
        }

        // Compute boosted rate safely capped so msPerPoint = 10,000,000 / (maxStamina * rate) >= MIN_MS_PER_POINT
        int64_t boostedRate = static_cast<int64_t>(static_cast<double>(baseRate) * static_cast<double>(mult) + 0.5);
        if (boostedRate < baseRate) boostedRate = baseRate;
        const int64_t maxSafeRate = 10000000LL / (static_cast<int64_t>(maxStamina) * MIN_MS_PER_POINT);
        if (maxSafeRate > 0 && boostedRate > maxSafeRate) {
            boostedRate = maxSafeRate;
        }
        if (boostedRate < 1) boostedRate = 1;

        int64_t msPerPoint = 10000000LL / (static_cast<int64_t>(maxStamina) * boostedRate);
        if (msPerPoint < MIN_MS_PER_POINT) msPerPoint = MIN_MS_PER_POINT;

        int64_t nowMs = 0;
        if (!ReadGameClockMsSEH(&nowMs)) {
            return static_cast<uint32_t>(boostedRate);
        }

        int64_t* pRegenTimer = reinterpret_cast<int64_t*>(pChar + 0xCD8);
        const int64_t regenTimer = *pRegenTimer;

        // Ignore uninitialized timer (< 2), let vanilla initialize it cleanly
        if (regenTimer < 2) {
            slot.active = false;
            return static_cast<uint32_t>(boostedRate);
        }

        if (nowMs > regenTimer) {
            // Standing still / idle out of combat -> vanilla FUN_00486810 will execute its regen path
            slot.active = false;
            slot.accumMs = 0;

            // Prevent Cinemax's 0x00487172 bug (timer += elapsed * ticks) when elapsed >= 2 * msPerPoint
            // (e.g. immediately after combat ends or after a frame hitch)
            const int64_t elapsed = nowMs - regenTimer;
            if (elapsed >= msPerPoint * 2) {
                *pRegenTimer = nowMs - msPerPoint - 1;
            }

            if (!g_loggedFirstBoost && mult > 1.01f) {
                g_loggedFirstBoost = true;
                LogInfo("[StaminaQoL] Out-of-combat fast stamina regen active (charIdx=%d, maxStamina=%d, rate=%u->%lld, %lld ms/pt, moveRegen=%d).",
                        charIdx, maxStamina, vanillaRate, boostedRate, msPerPoint,
                        g_config.outOfCombatRegenWhileMoving ? 1 : 0);
            }
            return static_cast<uint32_t>(boostedRate);
        }

        // Character is currently in movement/action cooldown (nowMs <= regenTimer).
        // Character+0xCCD: 0 = running, 1 = walking, 2/3 = attacking.
        const uint8_t actionMode = pChar[0xCCD];
        const uint32_t curStamina = *reinterpret_cast<const uint32_t*>(pChar + 0x9C8);
        auto fnIsSkillActive = reinterpret_cast<PFN_IsSkillActive>(ADDR_IS_SKILL_ACTIVE);
        const bool stealthActive = (fnIsSkillActive(pCharVoid, nullptr, SKILL_STEALTH, 0, 0) != 0);

        if (g_config.outOfCombatRegenWhileMoving &&
            actionMode <= 1 &&
            !stealthActive &&
            curStamina < static_cast<uint32_t>(maxStamina)) {
            if (!slot.active || slot.charPtr != pCharVoid || nowMs < slot.lastClockMs) {
                slot.charPtr = pCharVoid;
                slot.lastClockMs = nowMs;
                slot.accumMs = 0;
                slot.active = true;
            } else {
                int64_t dt = nowMs - slot.lastClockMs;
                slot.lastClockMs = nowMs;
                if (dt > 0 && dt <= 500) {
                    slot.accumMs += dt;
                    if (slot.accumMs >= msPerPoint) {
                        int32_t points = static_cast<int32_t>(slot.accumMs / msPerPoint);
                        slot.accumMs %= msPerPoint;
                        if (points > 20) points = 20;
                        auto fnModifyStamina = reinterpret_cast<PFN_ModifyStamina>(ADDR_MODIFY_STAMINA);
                        fnModifyStamina(pCharVoid, nullptr, points, 1);

                        if (!g_loggedFirstBoost) {
                            g_loggedFirstBoost = true;
                            LogInfo("[StaminaQoL] Out-of-combat moving stamina regen active (charIdx=%d, maxStamina=%d, rate=%u->%lld, %lld ms/pt).",
                                    charIdx, maxStamina, vanillaRate, boostedRate, msPerPoint);
                        }
                    }
                }
            }
        } else {
            slot.active = false;
            slot.accumMs = 0;
        }

        return static_cast<uint32_t>(boostedRate);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return vanillaRate;
    }
}

void StaminaQoLInit() {
    if (g_staminaInit) return;
    g_staminaInit = true;

    if (!g_config.fastOutOfCombatStaminaRegen) {
        LogInfo("[StaminaQoL] FastOutOfCombatStaminaRegen disabled by config.");
        return;
    }
    if (!EnginePatchesIsVerifiedInquisitor()) {
        return;
    }

    if (!VerifySignatureSEH(ADDR_REGEN_SIG, kSigStaminaRegenCall, sizeof(kSigStaminaRegenCall))) {
        LogWarn("[StaminaQoL] Signature mismatch at 0x%08X (FUN_00486810) - skipping hook.",
                static_cast<unsigned>(ADDR_REGEN_SIG));
        return;
    }

    uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_REGEN_CALL + 1);
    memcpy(g_savedCallDisp, pDisp, 4);

    DWORD oldProt = 0;
    if (!VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
        LogError("[StaminaQoL] VirtualProtect failed on 0x%p (err=%lu).", pDisp, GetLastError());
        return;
    }

    const int32_t newDisp = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&HookedGetStaminaRegenRate) - (ADDR_REGEN_CALL + 5));
    memcpy(pDisp, &newDisp, 4);
    VirtualProtect(pDisp, 4, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_REGEN_CALL), 5);

    g_staminaHookActive = true;
    LogInfo("[StaminaQoL] Active! Out-of-combat stamina regen hooked at 0x%08X (Multiplier=%.2fx, RegenWhileMoving=%d).",
            static_cast<unsigned>(ADDR_REGEN_CALL),
            g_config.outOfCombatStaminaRegenMultiplier,
            g_config.outOfCombatRegenWhileMoving ? 1 : 0);
}

void StaminaQoLShutdown() {
    if (!g_staminaInit) return;
    if (g_staminaHookActive) {
        uint8_t* pDisp = reinterpret_cast<uint8_t*>(ADDR_REGEN_CALL + 1);
        DWORD oldProt = 0;
        if (VirtualProtect(pDisp, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
            memcpy(pDisp, g_savedCallDisp, 4);
            VirtualProtect(pDisp, 4, oldProt, &oldProt);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(ADDR_REGEN_CALL), 5);
        }
        g_staminaHookActive = false;
    }
    g_staminaInit = false;
}

bool StaminaQoLIsActive() {
    return g_staminaHookActive;
}

bool StaminaQoLIsOutOfCombat() {
    return g_lastOutOfCombat;
}
