/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
// =============================================================================
// ctrl_layout_cfg.cpp - Shared Visual On-Screen Controller Customizer (NVS gd_ctrl)
// =============================================================================

#include "ctrl_layout_cfg.h"

#include <Preferences.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio_engine.h"
#include "board_hal.h"
#include "ui_theme.h"
#include "user_config.h"

namespace {

static constexpr uint32_t kCtrlNvsMagic = 0x47435431UL; // 'GCT1'

struct StoredCtrlBlob {
    uint32_t         magic;
    CtrlLayoutConfig cfg;
};

enum EditorDragTarget : int8_t {
    DRAG_NONE       = -1,
    DRAG_DPAD       = 0,
    DRAG_ACTION_AB  = 1,
    DRAG_AUX_X      = 2,
    DRAG_TOP_PILLS  = 3,
    DRAG_SL_OPACITY = 4,
    DRAG_SL_SIZE    = 5
};

CtrlLayoutConfig s_edCfg{};
EditorDragTarget s_dragTarget = DRAG_NONE;
int8_t           s_selectedCluster = DRAG_DPAD;
int16_t          s_dragStartX = 0;
int16_t          s_dragStartY = 0;
int16_t          s_origDx     = 0;
int16_t          s_origDy     = 0;
bool             s_dirtyNvs   = false;
uint8_t          s_keyFocus   = 0U; // 0=Preset, 1=Opacity, 2=Size, 3=Reset, 4=Done

inline int16_t clampI16(int v, int lo, int hi) {
    return static_cast<int16_t>(v < lo ? lo : (v > hi ? hi : v));
}

inline uint16_t rgb888To565(uint32_t rgb) {
    const uint16_t r = static_cast<uint16_t>((rgb >> 19) & 0x1FU);
    const uint16_t g = static_cast<uint16_t>((rgb >> 10) & 0x3FU);
    const uint16_t b = static_cast<uint16_t>((rgb >> 3)  & 0x1FU);
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

// Floating HUD editor panel at top-center (x=98..382, y=38..116)
constexpr int16_t kHudX = 96;
constexpr int16_t kHudY = 38;
constexpr int16_t kHudW = 288;
constexpr int16_t kHudH = 82;

} // namespace

void ctrlLayoutSetDefaults(CtrlLayoutConfig& cfg) {
    cfg.opacityPct = 75U;
    cfg.sizePct    = 100U;
    cfg.preset     = CTRL_PRESET_STANDARD;
    cfg.reserved   = 0U;
    cfg.dpadDx     = 0;
    cfg.dpadDy     = 0;
    cfg.actDx      = 0;
    cfg.actDy      = 0;
    cfg.auxDx      = 0;
    cfg.auxDy      = 0;
    cfg.pillDx     = 0;
    cfg.pillDy     = 0;
}

void ctrlLayoutSanitize(CtrlLayoutConfig& cfg) {
    if (cfg.opacityPct < 15U)  cfg.opacityPct = 15U;
    if (cfg.opacityPct > 100U) cfg.opacityPct = 100U;
    if (cfg.sizePct < 70U)     cfg.sizePct    = 70U;
    if (cfg.sizePct > 140U)    cfg.sizePct    = 140U;
    if (cfg.preset >= CTRL_PRESET_COUNT) cfg.preset = CTRL_PRESET_STANDARD;
    cfg.dpadDx = clampI16(cfg.dpadDx, -90, 140);
    cfg.dpadDy = clampI16(cfg.dpadDy, -110, 90);
    cfg.actDx  = clampI16(cfg.actDx,  -150, 90);
    cfg.actDy  = clampI16(cfg.actDy,  -120, 90);
    cfg.auxDx  = clampI16(cfg.auxDx,  -160, 90);
    cfg.auxDy  = clampI16(cfg.auxDy,  -95,  110);
    cfg.pillDx = clampI16(cfg.pillDx, -80,  80);
    cfg.pillDy = clampI16(cfg.pillDy, -4,   80);
}

void ctrlLayoutLoad(CtrlLayoutConfig& out) {
    ctrlLayoutSetDefaults(out);
    bool loaded = false;
    Preferences p;
    if (p.begin("gd_ctrl", true)) {
        StoredCtrlBlob blob{};
        if (p.getBytes("cfg", &blob, sizeof(blob)) == sizeof(blob) && blob.magic == kCtrlNvsMagic) {
            out    = blob.cfg;
            loaded = true;
        }
        p.end();
    }
    if (!loaded) {
        Preferences leg;
        if (leg.begin("icm2_game", true)) {
            out.opacityPct = leg.getUChar("ov_opac", 75U);
            leg.end();
        }
    }
    ctrlLayoutSanitize(out);
}

void ctrlLayoutSave(const CtrlLayoutConfig& cfgIn) {
    CtrlLayoutConfig cfg = cfgIn;
    ctrlLayoutSanitize(cfg);
    StoredCtrlBlob blob{ kCtrlNvsMagic, cfg };
    Preferences p;
    if (p.begin("gd_ctrl", false)) {
        p.putBytes("cfg", &blob, sizeof(blob));
        p.end();
    }
    // Keep legacy icm2_game opacity synced for any direct readers
    Preferences leg;
    if (leg.begin("icm2_game", false)) {
        leg.putUChar("ov_opac", cfg.opacityPct);
        leg.end();
    }
}

void ctrlLayoutApplyPreset(CtrlLayoutConfig& cfg, uint8_t preset) {
    cfg.preset = static_cast<uint8_t>(preset % CTRL_PRESET_COUNT);
    cfg.dpadDx = cfg.dpadDy = 0;
    cfg.actDx  = cfg.actDy  = 0;
    cfg.auxDx  = cfg.auxDy  = 0;
    cfg.pillDx = cfg.pillDy = 0;
}

const char* ctrlLayoutPresetName(uint8_t preset) {
    switch (preset % CTRL_PRESET_COUNT) {
        case CTRL_PRESET_STANDARD:      return "Standard";
        case CTRL_PRESET_ERGONOMIC_ARC: return "Ergonomic Arc";
        case CTRL_PRESET_COMPACT_LOW:   return "Compact Low";
        case CTRL_PRESET_WIDE_SPLIT:    return "Wide Split";
        default:                        return "Standard";
    }
}

void ctrlLayoutComputeGeom(const CtrlLayoutConfig& cfgIn,
                           CtrlComputedGeom& out,
                           int16_t logW,
                           int16_t logH) {
    CtrlLayoutConfig cfg = cfgIn;
    ctrlLayoutSanitize(cfg);

    int16_t basePadX = 82,  basePadY = 226;
    int16_t baseAX   = 426, baseAY   = 238;
    int16_t baseBX   = 350, baseBY   = 274;
    int16_t baseXX[3] = { 446, 386, 326 };
    int16_t baseXY[3] = { 160, 178, 206 };

    switch (cfg.preset % CTRL_PRESET_COUNT) {
        case CTRL_PRESET_ERGONOMIC_ARC:
            basePadX = 86;  basePadY = 212;
            baseAX   = 424; baseAY   = 214;
            baseBX   = 352; baseBY   = 258;
            baseXX[0] = 438; baseXY[0] = 142;
            baseXX[1] = 378; baseXY[1] = 156;
            baseXX[2] = 324; baseXY[2] = 186;
            break;
        case CTRL_PRESET_COMPACT_LOW:
            basePadX = 72;  basePadY = 248;
            baseAX   = 434; baseAY   = 256;
            baseBX   = 366; baseBY   = 282;
            baseXX[0] = 448; baseXY[0] = 192;
            baseXX[1] = 396; baseXY[1] = 206;
            baseXX[2] = 344; baseXY[2] = 226;
            break;
        case CTRL_PRESET_WIDE_SPLIT:
            basePadX = 68;  basePadY = 222;
            baseAX   = 438; baseAY   = 232;
            baseBX   = 372; baseBY   = 274;
            baseXX[0] = 452; baseXY[0] = 156;
            baseXX[1] = 398; baseXY[1] = 172;
            baseXX[2] = 344; baseXY[2] = 198;
            break;
        case CTRL_PRESET_STANDARD:
        default:
            break;
    }

    const int sc = static_cast<int>(cfg.sizePct);
    out.padR  = clampI16((64 * sc) / 100, 42, 92);
    out.abR   = clampI16((33 * sc) / 100, 22, 48);
    out.xR    = clampI16((21 * sc) / 100, 15, 31);
    out.barH  = clampI16((28 * sc) / 100, 22, 36);
    out.pillW = clampI16((86 * sc) / 100, 64, 108);

    // Scale portrait coords proportionally if a game queries in 320x480 mode
    if (logW < 400 && logH > 400) {
        basePadX = 76;              basePadY = logH - 96;
        baseAX   = logW - 52;       baseAY   = logH - 104;
        baseBX   = logW - 118;      baseBY   = logH - 64;
        baseXX[0] = logW - 44;      baseXY[0] = logH - 168;
        baseXX[1] = logW - 96;      baseXY[1] = logH - 154;
        baseXX[2] = logW - 146;     baseXY[2] = logH - 132;
    }

    out.padCx = clampI16(basePadX + cfg.dpadDx, out.padR + 4, logW - out.padR - 4);
    out.padCy = clampI16(basePadY + cfg.dpadDy, TOP_CROP_PIXELS + 36 + out.padR, logH - out.padR - 4);

    out.aCx   = clampI16(baseAX + cfg.actDx, out.abR + 6, logW - out.abR - 4);
    out.aCy   = clampI16(baseAY + cfg.actDy, TOP_CROP_PIXELS + 36 + out.abR, logH - out.abR - 4);
    out.bCx   = clampI16(baseBX + cfg.actDx, out.abR + 6, logW - out.abR - 4);
    out.bCy   = clampI16(baseBY + cfg.actDy, TOP_CROP_PIXELS + 36 + out.abR, logH - out.abR - 4);

    for (int i = 0; i < 3; ++i) {
        out.xCx[i] = clampI16(baseXX[i] + cfg.auxDx, out.xR + 6, logW - out.xR - 4);
        out.xCy[i] = clampI16(baseXY[i] + cfg.auxDy, TOP_CROP_PIXELS + 34 + out.xR, logH - out.xR - 4);
    }

    out.barY  = clampI16(TOP_CROP_PIXELS + 4 + cfg.pillDy, TOP_CROP_PIXELS + 2, logH / 2);
    out.menuX = clampI16(6 + cfg.pillDx, 4, logW / 3);
    for (int i = 0; i < 3; ++i) {
        out.pillX[i] = clampI16(logW - 6 - (i + 1) * out.pillW - i * 6 + cfg.pillDx,
                                out.menuX + out.pillW + 6,
                                logW - out.pillW - 4);
    }
}

void ctrlLayoutEditorEnter() {
    ctrlLayoutLoad(s_edCfg);
    s_dragTarget      = DRAG_NONE;
    s_selectedCluster = DRAG_DPAD;
    s_dirtyNvs        = false;
    s_keyFocus        = 0U;
}

const CtrlLayoutConfig& ctrlLayoutEditorLiveCfg() {
    return s_edCfg;
}

void ctrlLayoutEditorDrawStrip(LGFX_Sprite& sp,
                               int16_t stripY,
                               int16_t stripH,
                               const UiThemePalette& pal) {
    const int16_t yEnd = stripY + stripH;
    auto mapY = [&](int y) -> int { return y - stripY; };

    // 1. Live Simulated Game Viewport Background + Tactical Grid
    sp.fillScreen(0x090E14UL);
    for (int gx = 0; gx < 480; gx += 32) {
        sp.drawFastVLine(gx, 0, stripH, 0x111A24UL);
    }
    for (int gy = (stripY / 32) * 32; gy < yEnd; gy += 32) {
        if (gy >= stripY) sp.drawFastHLine(0, mapY(gy), 480, 0x111A24UL);
    }
    // Simulated horizon & HUD hint
    if (168 >= stripY && 168 < yEnd) {
        sp.drawFastHLine(0, mapY(168), 480, 0x182635UL);
    }

    CtrlComputedGeom gm{};
    ctrlLayoutComputeGeom(s_edCfg, gm, 480, 320);

    // Poll up to 2 simultaneous FT6336 touch points and OR (|=) virtual button hits across both fingers
    uint32_t multiHitMask = 0U;
    {
        int16_t txs[2]{}, tys[2]{};
        const uint8_t nPts = boardHalReadTouchPoints(txs, tys, 2U);
        for (uint8_t ti = 0U; ti < nPts; ++ti) {
            const int tx = txs[ti], ty = tys[ti];
            const int dxP = tx - gm.padCx, dyP = ty - gm.padCy;
            if ((dxP * dxP + dyP * dyP) <= (gm.padR + 14) * (gm.padR + 14)) multiHitMask |= (1UL << 0);
            const int dxA = tx - gm.aCx, dyA = ty - gm.aCy;
            if ((dxA * dxA + dyA * dyA) <= (gm.abR + 12) * (gm.abR + 12))   multiHitMask |= (1UL << 1);
            const int dxB = tx - gm.bCx, dyB = ty - gm.bCy;
            if ((dxB * dxB + dyB * dyB) <= (gm.abR + 12) * (gm.abR + 12))   multiHitMask |= (1UL << 2);
            for (int xi = 0; xi < 3; ++xi) {
                const int dxx = tx - gm.xCx[xi], dyy = ty - gm.xCy[xi];
                if ((dxx * dxx + dyy * dyy) <= (gm.xR + 12) * (gm.xR + 12)) multiHitMask |= (1UL << (3 + xi));
            }
            if (ty >= (gm.barY - 6) && ty <= (gm.barY + gm.barH + 8))       multiHitMask |= (1UL << 6);
        }
    }

    // Alpha blend helper simulating exact in-game controller opacity (15%..100%)
    const uint8_t alphaFill = static_cast<uint8_t>((90U  * s_edCfg.opacityPct) / 100U);
    const uint8_t alphaLine = static_cast<uint8_t>((235U * s_edCfg.opacityPct) / 100U);
    const uint8_t alphaTxt  = static_cast<uint8_t>((250U * s_edCfg.opacityPct) / 100U);

    const uint32_t bgBase   = 0x090E14UL;
    const uint32_t colFill  = uiBlendRgb(bgBase, 0x223244UL, alphaFill);
    const uint32_t colFillOn= uiBlendRgb(bgBase, 0x18D860UL, max<uint8_t>(140U, alphaFill));
    const uint32_t colLine  = uiBlendRgb(bgBase, 0x00C8FFUL, alphaLine);
    const uint32_t colSel   = uiBlendRgb(bgBase, 0x18D860UL, max<uint8_t>(120U, alphaLine));
    const uint32_t colTxt   = uiBlendRgb(bgBase, 0xFFFFFFUL, alphaTxt);

    // 2. Top Pills Preview (MENU | OPT | START)
    if ((gm.barY + gm.barH + 4) >= stripY && (gm.barY - 4) < yEnd) {
        const bool pillOn = (multiHitMask & (1UL << 6)) != 0U;
        const uint32_t bd = (pillOn || s_selectedCluster == DRAG_TOP_PILLS) ? colSel : colLine;
        const uint32_t fl = pillOn ? colFillOn : colFill;
        sp.fillRoundRect(gm.menuX, mapY(gm.barY), gm.pillW, gm.barH, gm.barH / 2, fl);
        sp.drawRoundRect(gm.menuX, mapY(gm.barY), gm.pillW, gm.barH, gm.barH / 2, bd);
        sp.setTextDatum(MC_DATUM);
        sp.setFont(&fonts::Font2);
        sp.setTextColor(colTxt);
        sp.drawString("GUNK", gm.menuX + gm.pillW / 2, mapY(gm.barY + gm.barH / 2));

        const char* pNames[2] = { "START", "SELECT" };
        for (int i = 0; i < 2; ++i) {
            sp.fillRoundRect(gm.pillX[i], mapY(gm.barY), gm.pillW, gm.barH, gm.barH / 2, fl);
            sp.drawRoundRect(gm.pillX[i], mapY(gm.barY), gm.pillW, gm.barH, gm.barH / 2, bd);
            sp.drawString(pNames[i], gm.pillX[i] + gm.pillW / 2, mapY(gm.barY + gm.barH / 2));
        }
    }

    // 3. D-Pad Cluster Preview
    if ((gm.padCy + gm.padR + 4) >= stripY && (gm.padCy - gm.padR - 4) < yEnd) {
        const bool dpadOn = (multiHitMask & (1UL << 0)) != 0U;
        const uint32_t bd = (dpadOn || s_selectedCluster == DRAG_DPAD) ? colSel : colLine;
        const int cy = mapY(gm.padCy);
        sp.fillCircle(gm.padCx, cy, gm.padR, dpadOn ? colFillOn : colFill);
        sp.drawCircle(gm.padCx, cy, gm.padR, bd);
        sp.drawCircle(gm.padCx, cy, gm.padR - 1, bd);
        const int t = gm.padR - 8, a = max(10, gm.padR / 3), in = max(12, gm.padR / 3);
        sp.fillTriangle(gm.padCx, cy - t, gm.padCx - a, cy - in, gm.padCx + a, cy - in, colTxt);
        sp.fillTriangle(gm.padCx, cy + t, gm.padCx - a, cy + in, gm.padCx + a, cy + in, colTxt);
        sp.fillTriangle(gm.padCx - t, cy, gm.padCx - in, cy - a, gm.padCx - in, cy + a, colTxt);
        sp.fillTriangle(gm.padCx + t, cy, gm.padCx + in, cy - a, gm.padCx + in, cy + a, colTxt);
        sp.drawCircle(gm.padCx, cy, 8, bd);
    }

    // 4. Secondary X1..X3 Cluster Preview
    const char* xLbl[3] = { "X1", "X2", "X3" };
    for (int i = 0; i < 3; ++i) {
        if ((gm.xCy[i] + gm.xR + 3) >= stripY && (gm.xCy[i] - gm.xR - 3) < yEnd) {
            const bool xOn = (multiHitMask & (1UL << (3 + i))) != 0U;
            const uint32_t bd = (xOn || s_selectedCluster == DRAG_AUX_X) ? colSel : colLine;
            const int cy = mapY(gm.xCy[i]);
            sp.fillCircle(gm.xCx[i], cy, gm.xR, xOn ? colFillOn : colFill);
            sp.drawCircle(gm.xCx[i], cy, gm.xR, bd);
            sp.setTextDatum(MC_DATUM);
            sp.setFont(&fonts::Font2);
            sp.setTextColor(colTxt);
            sp.drawString(xLbl[i], gm.xCx[i], cy);
        }
    }

    // 5. Primary A / B Cluster Preview
    auto drawAb = [&](int cx, int cyRaw, const char* lbl, bool btnOn) {
        if ((cyRaw + gm.abR + 4) < stripY || (cyRaw - gm.abR - 4) >= yEnd) return;
        const uint32_t bd = (btnOn || s_selectedCluster == DRAG_ACTION_AB) ? colSel : colLine;
        const int cy = mapY(cyRaw);
        sp.fillCircle(cx, cy, gm.abR, btnOn ? colFillOn : colFill);
        sp.drawCircle(cx, cy, gm.abR, bd);
        sp.drawCircle(cx, cy, gm.abR - 1, bd);
        sp.setTextDatum(MC_DATUM);
        sp.setFont(&fonts::FreeSansBold9pt7b);
        sp.setTextColor(colTxt);
        sp.drawString(lbl, cx, cy);
    };
    drawAb(gm.aCx, gm.aCy, "A", (multiHitMask & (1UL << 1)) != 0U);
    drawAb(gm.bCx, gm.bCy, "B", (multiHitMask & (1UL << 2)) != 0U);

    // 6. Floating Modern Gunk Control Card (Opacity, Size, Preset, Reset, Done)
    if ((kHudY + kHudH + 22) >= stripY && (kHudY - 4) < yEnd) {
        const int hy = mapY(kHudY);
        sp.fillRoundRect(kHudX, hy, kHudW, kHudH, 8, 0x111821UL);
        sp.drawRoundRect(kHudX, hy, kHudW, kHudH, 8, pal.primary);

        // Top row inside card: [< DONE] | [Preset: ...] | [RESET]
        const int r1Y = hy + 5;
        sp.fillRoundRect(kHudX + 6, r1Y, 62, 22, 5, pal.primary);
        sp.setTextDatum(MC_DATUM);
        sp.setFont(&fonts::Font2);
        sp.setTextColor(pal.onPrimary);
        sp.drawString("< DONE", kHudX + 37, r1Y + 11);

        char preBuf[28];
        snprintf(preBuf, sizeof(preBuf), "%s", ctrlLayoutPresetName(s_edCfg.preset));
        sp.fillRoundRect(kHudX + 73, r1Y, 144, 22, 5, 0x1A2533UL);
        sp.drawRoundRect(kHudX + 73, r1Y, 144, 22, 5, (s_keyFocus == 0U) ? 0x00C8FFUL : pal.line);
        sp.setTextColor(0x00C8FFUL);
        sp.drawString(preBuf, kHudX + 145, r1Y + 11);

        sp.fillRoundRect(kHudX + 222, r1Y, 60, 22, 5, 0x2A161AUL);
        sp.drawRoundRect(kHudX + 222, r1Y, 60, 22, 5, 0xE04850UL);
        sp.setTextColor(0xFF9090UL);
        sp.drawString("RESET", kHudX + 252, r1Y + 11);

        // Slider 1: Opacity (15%..100%)
        auto drawMiniSlider = [&](int syOff, const char* lbl, int valPct, int minP, int maxP, bool active) {
            const int sy = hy + syOff;
            sp.setTextDatum(ML_DATUM);
            sp.setFont(&fonts::Font2);
            sp.setTextColor(0xDCE6F0UL);
            char lb[20];
            snprintf(lb, sizeof(lb), "%s %d%%", lbl, valPct);
            sp.drawString(lb, kHudX + 8, sy + 9);

            const int barX = kHudX + 102;
            const int barW = 176;
            sp.fillRoundRect(barX, sy + 3, barW, 12, 6, 0x0A0F15UL);
            sp.drawRoundRect(barX, sy + 3, barW, 12, 6, active ? 0xFFFFFFUL : 0x2C3D50UL);
            const int fillW = ((valPct - minP) * (barW - 4)) / max(1, (maxP - minP));
            if (fillW > 2) {
                sp.fillRoundRect(barX + 2, sy + 5, fillW, 8, 4, 0x18D860UL);
            }
            const int knobX = barX + 2 + fillW;
            sp.fillCircle(knobX, sy + 9, 6, 0xFFFFFFUL);
            sp.drawCircle(knobX, sy + 9, 6, 0x000000UL);
        };

        drawMiniSlider(32, "OPACITY", s_edCfg.opacityPct, 15, 100, s_dragTarget == DRAG_SL_OPACITY || s_keyFocus == 1U);
        drawMiniSlider(56, "BTN SIZE", s_edCfg.sizePct,   70, 140, s_dragTarget == DRAG_SL_SIZE    || s_keyFocus == 2U);

        // Drag hint pill directly below card
        const int hintY = hy + kHudH + 3;
        sp.setTextDatum(TC_DATUM);
        sp.setFont(&fonts::Font0);
        sp.setTextColor(0x7E96AEUL);
        sp.drawString("DRAG ANY BUTTON CLUSTER TO MOVE  -  SAVED TO ALL GAMES", 240, hintY);
    }
}

bool ctrlLayoutEditorHandleTouch(int16_t x,
                                 int16_t y,
                                 bool isDown,
                                 bool isEdgeDown,
                                 bool isEdgeUp,
                                 bool& outExitRequested) {
    outExitRequested = false;

    auto updateSliderFromX = [&](EditorDragTarget t, int16_t px) {
        const int barX = kHudX + 102;
        const int barW = 176;
        const int rel = constrain(static_cast<int>(px) - barX, 0, barW);
        if (t == DRAG_SL_OPACITY) {
            s_edCfg.opacityPct = static_cast<uint8_t>(15 + (rel * 85) / barW);
        } else if (t == DRAG_SL_SIZE) {
            s_edCfg.sizePct = static_cast<uint8_t>(70 + (rel * 70) / barW);
        }
        ctrlLayoutSanitize(s_edCfg);
        s_dirtyNvs = true;
    };

    if (isEdgeDown) {
        // 1. Check Floating HUD Controls first
        if (x >= kHudX && x < (kHudX + kHudW) && y >= kHudY && y < (kHudY + kHudH)) {
            const int ry = y - kHudY;
            if (ry < 29) {
                if (x < (kHudX + 70)) {
                    audioEnginePlayUiEvent(UI_AUDIO_BACK);
                    if (s_dirtyNvs) {
                        ctrlLayoutSave(s_edCfg);
                        s_dirtyNvs = false;
                    }
                    outExitRequested = true;
                    return true;
                }
                if (x >= (kHudX + 72) && x < (kHudX + 219)) {
                    audioEnginePlayUiEvent(UI_AUDIO_STEP);
                    ctrlLayoutApplyPreset(s_edCfg, static_cast<uint8_t>((s_edCfg.preset + 1U) % CTRL_PRESET_COUNT));
                    ctrlLayoutSave(s_edCfg);
                    s_dirtyNvs = false;
                    return true;
                }
                if (x >= (kHudX + 220)) {
                    audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                    ctrlLayoutSetDefaults(s_edCfg);
                    ctrlLayoutSave(s_edCfg);
                    s_dirtyNvs = false;
                    return true;
                }
            } else if (ry >= 29 && ry < 53) {
                s_dragTarget = DRAG_SL_OPACITY;
                updateSliderFromX(DRAG_SL_OPACITY, x);
                return true;
            } else {
                s_dragTarget = DRAG_SL_SIZE;
                updateSliderFromX(DRAG_SL_SIZE, x);
                return true;
            }
        }

        // 2. Hit-test draggable controller clusters on live preview
        CtrlComputedGeom gm{};
        ctrlLayoutComputeGeom(s_edCfg, gm, 480, 320);

        const int dxP = x - gm.padCx, dyP = y - gm.padCy;
        if ((dxP * dxP + dyP * dyP) <= (gm.padR + 14) * (gm.padR + 14)) {
            s_dragTarget      = DRAG_DPAD;
            s_selectedCluster = DRAG_DPAD;
            s_dragStartX      = x;
            s_dragStartY      = y;
            s_origDx          = s_edCfg.dpadDx;
            s_origDy          = s_edCfg.dpadDy;
            audioEnginePlayUiEvent(UI_AUDIO_TAP);
            return true;
        }

        const int dxA = x - gm.aCx, dyA = y - gm.aCy;
        const int dxB = x - gm.bCx, dyB = y - gm.bCy;
        if ((dxA * dxA + dyA * dyA) <= (gm.abR + 12) * (gm.abR + 12) ||
            (dxB * dxB + dyB * dyB) <= (gm.abR + 12) * (gm.abR + 12)) {
            s_dragTarget      = DRAG_ACTION_AB;
            s_selectedCluster = DRAG_ACTION_AB;
            s_dragStartX      = x;
            s_dragStartY      = y;
            s_origDx          = s_edCfg.actDx;
            s_origDy          = s_edCfg.actDy;
            audioEnginePlayUiEvent(UI_AUDIO_TAP);
            return true;
        }

        for (int i = 0; i < 3; ++i) {
            const int dxx = x - gm.xCx[i], dyy = y - gm.xCy[i];
            if ((dxx * dxx + dyy * dyy) <= (gm.xR + 12) * (gm.xR + 12)) {
                s_dragTarget      = DRAG_AUX_X;
                s_selectedCluster = DRAG_AUX_X;
                s_dragStartX      = x;
                s_dragStartY      = y;
                s_origDx          = s_edCfg.auxDx;
                s_origDy          = s_edCfg.auxDy;
                audioEnginePlayUiEvent(UI_AUDIO_TAP);
                return true;
            }
        }

        if (y >= (gm.barY - 6) && y <= (gm.barY + gm.barH + 8)) {
            s_dragTarget      = DRAG_TOP_PILLS;
            s_selectedCluster = DRAG_TOP_PILLS;
            s_dragStartX      = x;
            s_dragStartY      = y;
            s_origDx          = s_edCfg.pillDx;
            s_origDy          = s_edCfg.pillDy;
            audioEnginePlayUiEvent(UI_AUDIO_TAP);
            return true;
        }
    }

    if (isDown && s_dragTarget != DRAG_NONE) {
        if (s_dragTarget == DRAG_SL_OPACITY || s_dragTarget == DRAG_SL_SIZE) {
            updateSliderFromX(s_dragTarget, x);
            return true;
        }
        const int16_t ddx = static_cast<int16_t>(x - s_dragStartX);
        const int16_t ddy = static_cast<int16_t>(y - s_dragStartY);
        switch (s_dragTarget) {
            case DRAG_DPAD:      s_edCfg.dpadDx = s_origDx + ddx; s_edCfg.dpadDy = s_origDy + ddy; break;
            case DRAG_ACTION_AB: s_edCfg.actDx  = s_origDx + ddx; s_edCfg.actDy  = s_origDy + ddy; break;
            case DRAG_AUX_X:     s_edCfg.auxDx  = s_origDx + ddx; s_edCfg.auxDy  = s_origDy + ddy; break;
            case DRAG_TOP_PILLS: s_edCfg.pillDx = s_origDx + ddx; s_edCfg.pillDy = s_origDy + ddy; break;
            default: break;
        }
        ctrlLayoutSanitize(s_edCfg);
        s_dirtyNvs = true;
        return true;
    }

    if (isEdgeUp && s_dragTarget != DRAG_NONE) {
        s_dragTarget = DRAG_NONE;
        if (s_dirtyNvs) {
            ctrlLayoutSave(s_edCfg);
            s_dirtyNvs = false;
        }
        return true;
    }

    return false;
}

bool ctrlLayoutEditorHandleKeyStep(int8_t dir, bool activate, bool& outExitRequested) {
    outExitRequested = false;
    if (!activate) {
        s_keyFocus = static_cast<uint8_t>((s_keyFocus + 5 + (dir < 0 ? -1 : 1)) % 5);
        return true;
    }
    if (s_keyFocus == 0U) {
        ctrlLayoutApplyPreset(s_edCfg, static_cast<uint8_t>((s_edCfg.preset + 1U) % CTRL_PRESET_COUNT));
    } else if (s_keyFocus == 1U) {
        s_edCfg.opacityPct = static_cast<uint8_t>(s_edCfg.opacityPct >= 95U ? 15U : (s_edCfg.opacityPct + 15U));
    } else if (s_keyFocus == 2U) {
        s_edCfg.sizePct = static_cast<uint8_t>(s_edCfg.sizePct >= 135U ? 70U : (s_edCfg.sizePct + 10U));
    } else if (s_keyFocus == 3U) {
        ctrlLayoutSetDefaults(s_edCfg);
    } else {
        ctrlLayoutSave(s_edCfg);
        outExitRequested = true;
        return true;
    }
    ctrlLayoutSanitize(s_edCfg);
    ctrlLayoutSave(s_edCfg);
    return true;
}
