#include "hud_overlay.h"
#include "config.h"
#include "camera_zoom.h"
#include "ui_scaling.h"
#include <cstdio>
#include <cstring>
#include <cctype>

static bool g_hudVisible = true;

void HudInit() {
    g_hudVisible = g_config.showHudByDefault;
}

void HudSetVisible(bool visible) { g_hudVisible = visible; }
bool HudIsVisible() { return g_hudVisible; }
void HudToggleVisible() { g_hudVisible = !g_hudVisible; }

// Compact 5x7 uppercase + digits + punctuation bitmap font (5 columns x 7 rows, bit 4 = leftmost pixel)
static void GetGlyph5x7(char c, uint8_t rows[7]) {
    static const uint8_t kBlank[7] = {0,0,0,0,0,0,0};
    memcpy(rows, kBlank, 7);
    unsigned char uc = static_cast<unsigned char>(toupper(static_cast<unsigned char>(c)));

    auto set = [&](uint8_t r0, uint8_t r1, uint8_t r2, uint8_t r3, uint8_t r4, uint8_t r5, uint8_t r6) {
        rows[0]=r0; rows[1]=r1; rows[2]=r2; rows[3]=r3; rows[4]=r4; rows[5]=r5; rows[6]=r6;
    };

    switch (uc) {
        case '0': set(0x0E,0x11,0x13,0x15,0x19,0x11,0x0E); break;
        case '1': set(0x04,0x0C,0x04,0x04,0x04,0x04,0x0E); break;
        case '2': set(0x0E,0x11,0x01,0x02,0x04,0x08,0x1F); break;
        case '3': set(0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E); break;
        case '4': set(0x02,0x06,0x0A,0x12,0x1F,0x02,0x02); break;
        case '5': set(0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E); break;
        case '6': set(0x06,0x08,0x10,0x1E,0x11,0x11,0x0E); break;
        case '7': set(0x1F,0x01,0x02,0x04,0x08,0x08,0x08); break;
        case '8': set(0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E); break;
        case '9': set(0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C); break;
        case 'A': set(0x0E,0x11,0x11,0x1F,0x11,0x11,0x11); break;
        case 'B': set(0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E); break;
        case 'C': set(0x0E,0x11,0x10,0x10,0x10,0x11,0x0E); break;
        case 'D': set(0x1C,0x12,0x11,0x11,0x11,0x12,0x1C); break;
        case 'E': set(0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F); break;
        case 'F': set(0x1F,0x10,0x10,0x1E,0x10,0x10,0x10); break;
        case 'G': set(0x0E,0x11,0x10,0x17,0x11,0x11,0x0F); break;
        case 'H': set(0x11,0x11,0x11,0x1F,0x11,0x11,0x11); break;
        case 'I': set(0x0E,0x04,0x04,0x04,0x04,0x04,0x0E); break;
        case 'J': set(0x07,0x02,0x02,0x02,0x12,0x12,0x0C); break;
        case 'K': set(0x11,0x12,0x14,0x18,0x14,0x12,0x11); break;
        case 'L': set(0x10,0x10,0x10,0x10,0x10,0x10,0x1F); break;
        case 'M': set(0x11,0x1B,0x15,0x15,0x11,0x11,0x11); break;
        case 'N': set(0x11,0x19,0x15,0x13,0x11,0x11,0x11); break;
        case 'O': set(0x0E,0x11,0x11,0x11,0x11,0x11,0x0E); break;
        case 'P': set(0x1E,0x11,0x11,0x1E,0x10,0x10,0x10); break;
        case 'Q': set(0x0E,0x11,0x11,0x11,0x15,0x12,0x0D); break;
        case 'R': set(0x1E,0x11,0x11,0x1E,0x14,0x12,0x11); break;
        case 'S': set(0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E); break;
        case 'T': set(0x1F,0x04,0x04,0x04,0x04,0x04,0x04); break;
        case 'U': set(0x11,0x11,0x11,0x11,0x11,0x11,0x0E); break;
        case 'V': set(0x11,0x11,0x11,0x11,0x11,0x0A,0x04); break;
        case 'W': set(0x11,0x11,0x11,0x15,0x15,0x1B,0x11); break;
        case 'X': set(0x11,0x11,0x0A,0x04,0x0A,0x11,0x11); break;
        case 'Y': set(0x11,0x11,0x0A,0x04,0x04,0x04,0x04); break;
        case 'Z': set(0x1F,0x01,0x02,0x04,0x08,0x10,0x1F); break;
        case ':': set(0x00,0x04,0x04,0x00,0x04,0x04,0x00); break;
        case '.': set(0x00,0x00,0x00,0x00,0x00,0x0C,0x0C); break;
        case ',': set(0x00,0x00,0x00,0x00,0x04,0x04,0x08); break;
        case '-': set(0x00,0x00,0x00,0x1F,0x00,0x00,0x00); break;
        case '_': set(0x00,0x00,0x00,0x00,0x00,0x00,0x1F); break;
        case '/': set(0x01,0x01,0x02,0x04,0x08,0x10,0x10); break;
        case '|': set(0x04,0x04,0x04,0x04,0x04,0x04,0x04); break;
        case '!': set(0x04,0x04,0x04,0x04,0x04,0x00,0x04); break;
        case '(': set(0x02,0x04,0x08,0x08,0x08,0x04,0x02); break;
        case ')': set(0x08,0x04,0x02,0x02,0x02,0x04,0x08); break;
        case '[': set(0x0E,0x08,0x08,0x08,0x08,0x08,0x0E); break;
        case ']': set(0x0E,0x02,0x02,0x02,0x02,0x02,0x0E); break;
        case '=': set(0x00,0x00,0x1F,0x00,0x1F,0x00,0x00); break;
        case '+': set(0x00,0x04,0x04,0x1F,0x04,0x04,0x00); break;
        case '%': set(0x18,0x19,0x02,0x04,0x08,0x13,0x03); break;
        default: break;
    }
}

struct RectBatch {
    static constexpr DWORD CAP = 2048;
    D3D8RECT rects[CAP];
    DWORD count = 0;
    LONG maxW = 1024;
    LONG maxH = 768;

    void Flush(void* pDevice, PFN_Device_Clear fnClear, DWORD color) {
        if (count > 0) {
            fnClear(pDevice, count, rects, D3D8CLEAR_TARGET, color, 0.0f, 0);
            count = 0;
        }
    }

    void AddRect(void* pDevice, PFN_Device_Clear fnClear, DWORD color, LONG x1, LONG y1, LONG x2, LONG y2) {
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 > maxW) x2 = maxW;
        if (y2 > maxH) y2 = maxH;
        if (x1 >= x2 || y1 >= y2) return;
        if (count >= CAP) Flush(pDevice, fnClear, color);
        rects[count++] = {x1, y1, x2, y2};
    }

    void DrawText(void* pDevice, PFN_Device_Clear fnClear, DWORD color, LONG x, LONG y, LONG scale, const char* text) {
        LONG curX = x;
        for (const char* p = text; *p; ++p) {
            if (*p == ' ') {
                curX += 6 * scale;
                continue;
            }
            uint8_t rows[7];
            GetGlyph5x7(*p, rows);
            for (int r = 0; r < 7; ++r) {
                uint8_t bits = rows[r];
                if (!bits) continue;
                for (int c = 0; c < 5; ++c) {
                    if (bits & (1u << (4 - c))) {
                        AddRect(pDevice, fnClear, color,
                                curX + c * scale,
                                y + r * scale,
                                curX + (c + 1) * scale,
                                y + (r + 1) * scale);
                    }
                }
            }
            curX += 6 * scale;
        }
        Flush(pDevice, fnClear, color);
    }
};

void HudRenderOnBackBuffer(void* pDevice,
                           PFN_Device_Clear fnClear,
                           UINT backBufferWidth,
                           UINT backBufferHeight,
                           const MemoryHealthSnapshot& mem,
                           const D3D8StatsSnapshot& d3d) {
    if (!pDevice || !fnClear) return;

    char bannerText[256] = {0};
    bool bannerCrit = false;
    bool hasBanner = MemoryGuardGetAlertBanner(bannerText, sizeof(bannerText), &bannerCrit);
    CameraZoomState zoom = CameraZoomGetState();
    bool forceShow = hasBanner || zoom.showToast || (mem.level == HealthLevel::CRITICAL) || mem.redPolygonRisk;
    if (!g_hudVisible && !forceShow) return;

    RectBatch batch;
    batch.maxW = (backBufferWidth > 0) ? static_cast<LONG>(backBufferWidth) : 1024;
    batch.maxH = (backBufferHeight > 0) ? static_cast<LONG>(backBufferHeight) : 768;

    const DWORD colBgDark   = 0xFF10141A;
    const DWORD colBorderOk = 0xFF28A745;
    const DWORD colBorderWn = 0xFFE6A800;
    const DWORD colBorderCr = 0xFFDC2626;
    const DWORD colTextWht  = 0xFFF2F4F8;
    const DWORD colTextOk   = 0xFF6EE7B7;
    const DWORD colTextWn   = 0xFFFDE047;
    const DWORD colTextCr   = 0xFFFF8A8A;

    DWORD statusColor = colTextOk;
    DWORD borderColor = colBorderOk;
    const char* statusTag = "OK";
    if (mem.level == HealthLevel::CRITICAL || mem.redPolygonRisk) {
        statusColor = colTextCr;
        borderColor = colBorderCr;
        statusTag = "CRITICAL";
    } else if (mem.level == HealthLevel::WARNING) {
        statusColor = colTextWn;
        borderColor = colBorderWn;
        statusTag = "WARNING";
    }

    if (g_hudVisible || mem.level == HealthLevel::CRITICAL) {
        UIScalingState uiSt = UIScalingGetState();
        char line1[180];
        char line2[180];
        _snprintf_s(line1, sizeof(line1), _TRUNCATE,
                    "INQ-MOD [%s] | RAM:%llu/%lluMB FREE:%lluMB MAXBLK:%lluMB | %s",
                    statusTag,
                    mem.usedVirtualBytes / (1024 * 1024),
                    mem.totalVirtualBytes / (1024 * 1024),
                    mem.freeVirtualBytes / (1024 * 1024),
                    mem.largestFreeBlockBytes / (1024 * 1024),
                    mem.isLargeAddressAware ? "4GB" : "2GB!");

        if (zoom.enabled && uiSt.active) {
            _snprintf_s(line2, sizeof(line2), _TRUNCATE,
                        "TEX:%u (%lluMB) | ZOOM:%.2fX UI:%.2fX | OOM:%u BKP:%u | F8:GFX F10:HUD F11:DUMP",
                        d3d.liveTextures,
                        d3d.liveTextureBytes / (1024 * 1024),
                        zoom.inGameplay ? zoom.effectiveZoom : zoom.targetZoom,
                        uiSt.scaleFactor,
                        mem.textureAllocFailures,
                        mem.saveBackupsCreated);
        } else if (zoom.enabled) {
            _snprintf_s(line2, sizeof(line2), _TRUNCATE,
                        "TEX:%u (%lluMB) | ZOOM:%.2fX | OOM:%u REC:%u | BKP:%u | F8:GFX F10:HUD F11:DUMP",
                        d3d.liveTextures,
                        d3d.liveTextureBytes / (1024 * 1024),
                        zoom.inGameplay ? zoom.effectiveZoom : zoom.targetZoom,
                        mem.textureAllocFailures,
                        mem.oomRecoveredCount,
                        mem.saveBackupsCreated);
        } else {
            _snprintf_s(line2, sizeof(line2), _TRUNCATE,
                        "TEX:%u (%lluMB) | OOM:%u REC:%u | BKP:%u | F8:GFX F10:HUD F11:DUMP",
                        d3d.liveTextures,
                        d3d.liveTextureBytes / (1024 * 1024),
                        mem.textureAllocFailures,
                        mem.oomRecoveredCount,
                        mem.saveBackupsCreated);
        }

        LONG hudScale = (batch.maxW >= 1800) ? 2 : 1;
        size_t maxChars = (strlen(line1) > strlen(line2)) ? strlen(line1) : strlen(line2);
        LONG boxW = static_cast<LONG>(maxChars * 6 * hudScale + 16);
        if (boxW > batch.maxW - 16) {
            hudScale = 1;
            boxW = static_cast<LONG>(maxChars * 6 + 16);
            if (boxW > batch.maxW - 16) boxW = batch.maxW - 16;
        }
        LONG boxH = (hudScale == 2) ? 44 : 26;
        // Center HUD horizontally at top so it never covers party portraits (top-left) or skill bar (right)
        LONG boxX = (batch.maxW - boxW) / 2;
        if (boxX < 8) boxX = 8;
        LONG boxY = 8;

        // Background + left status bar
        batch.AddRect(pDevice, fnClear, colBgDark, boxX, boxY, boxX + boxW, boxY + boxH);
        batch.Flush(pDevice, fnClear, colBgDark);

        batch.AddRect(pDevice, fnClear, borderColor, boxX, boxY, boxX + (hudScale == 2 ? 4 : 3), boxY + boxH);
        batch.Flush(pDevice, fnClear, borderColor);

        batch.DrawText(pDevice, fnClear, statusColor, boxX + 8, boxY + (hudScale == 2 ? 6 : 4), hudScale, line1);
        batch.DrawText(pDevice, fnClear, colTextWht,  boxX + 8, boxY + (hudScale == 2 ? 24 : 15), hudScale, line2);
    }

    // Prominent alert banner if SaveGuard or OOM fired
    if (hasBanner) {
        DWORD flash = ((GetTickCount() / 400) & 1u);
        DWORD bgCol = bannerCrit ? (flash ? 0xFF991B1B : 0xFF7F1D1D) : 0xFF78350F;
        DWORD fgCol = 0xFFFFFFFF;
        LONG scale = (batch.maxW >= 900 && strlen(bannerText) < 75) ? 2 : 1;
        LONG textW = static_cast<LONG>(strlen(bannerText) * 6 * scale);
        LONG bx = (batch.maxW - textW - 20) / 2;
        if (bx < 8) bx = 8;
        LONG by = (batch.maxW >= 1800) ? 58 : 40;
        LONG bw = textW + 20;
        LONG bh = 7 * scale + 12;

        batch.AddRect(pDevice, fnClear, bgCol, bx, by, bx + bw, by + bh);
        batch.Flush(pDevice, fnClear, bgCol);
        batch.DrawText(pDevice, fnClear, fgCol, bx + 10, by + 6, scale, bannerText);
    }

    // Brief zoom indicator toast in top-right corner when user adjusts zoom (even if F9 HUD is hidden)
    if (zoom.showToast) {
        char toast[128];
        _snprintf_s(toast, sizeof(toast), _TRUNCATE,
                    "ZOOM %.2fX (%dX%d) | CTRL+WHEEL / +- / HOME",
                    zoom.effectiveZoom, zoom.viewWidth, zoom.viewHeight);
        LONG scale = (batch.maxW >= 1600) ? 2 : 1;
        LONG textW = static_cast<LONG>(strlen(toast) * 6 * scale);
        LONG tw = textW + 18;
        LONG th = 7 * scale + 12;
        LONG tx = batch.maxW - tw - 10;
        if (tx < 8) tx = 8;
        LONG ty = 8;

        batch.AddRect(pDevice, fnClear, colBgDark, tx, ty, tx + tw, ty + th);
        batch.Flush(pDevice, fnClear, colBgDark);
        batch.AddRect(pDevice, fnClear, 0xFF38BDF8, tx, ty, tx + 3, ty + th);
        batch.Flush(pDevice, fnClear, 0xFF38BDF8);
        batch.DrawText(pDevice, fnClear, 0xFFBAE6FD, tx + 9, ty + 6, scale, toast);
    }
}
