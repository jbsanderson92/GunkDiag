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
// games/game_overlay.cpp - Unified transparent controller + dual-core DMA presenter
// =============================================================================
#include "game_overlay.h"

#include <Preferences.h>
#include <esp_heap_caps.h>
#include <LovyanGFX.hpp>

#include "../user_config.h"
#include "../shared_state.h"
#include "../display_hw.h"
#include "../ui_theme.h"
#include "game_boot.h"
#include "game_audio.h"

namespace ov {
namespace {

constexpr int16_t kPhysW = sa::kW;   // 480 (DisplayHw physical landscape width)
constexpr int16_t kPhysH = sa::kH;   // 320 (DisplayHw physical landscape height)
constexpr int     kMaxIv = 6;        // overlay x-intervals per row (standard layout fast-path)

// ---- Shared control geometry (standard landscape mode for CubeBoy / DOOM / OpenLara) -------
constexpr int16_t kPadCx = 82, kPadCy = 226, kPadR = 66;
constexpr int16_t kACx = 426, kACy = 238, kBCx = 350, kBCy = 274, kAbR = 34;
constexpr int16_t kXCx[3] = { 446, 386, 326 };
constexpr int16_t kXCy[3] = { 160, 178, 206 };
constexpr int16_t kXR = 22;
constexpr int16_t kBarY = TOP_CROP_PIXELS + 4, kBarH = 30, kPillW = 92;
constexpr int16_t kMenuX = 6;
constexpr int16_t kPillX[3] = { kPhysW - 6 - kPillW, kPhysW - 6 - 2 * kPillW - 6, kPhysW - 6 - 3 * kPillW - 12 };

// Paint codes -> RGB565 colour + base alpha (0..32)
constexpr uint16_t kCodeColor[P_COUNT] = {
    0x0000, // P_NONE
    0xFFFF, // P_BASE
    0xFFFF, // P_FILL
    0x3EFE, // P_FILL_ON (cyan-white)
    0xFFFF, // P_LINE
    0xFFFF, // P_LINE_ON
    0xFFFF, // P_LABEL
    0xFFFF, // P_ARROW
    0x3EFE, // P_ARROW_ON
    0x18E3, // P_DECK_BG (dark slate)
    0xFD20, // P_ACCENT (amber/gold)
    0xF986, // P_RED (crimson/fire)
    0xDEFB  // P_GEAR (gear badge)
};
constexpr uint8_t kCodeAlpha[P_COUNT] = {
    0,  // P_NONE
    5,  // P_BASE
    8,  // P_FILL
    19, // P_FILL_ON
    21, // P_LINE
    32, // P_LINE_ON
    29, // P_LABEL
    15, // P_ARROW
    30, // P_ARROW_ON
    26, // P_DECK_BG
    28, // P_ACCENT
    24, // P_RED
    24  // P_GEAR
};

enum Kind : uint8_t { K_DPAD, K_CIRCLE, K_PILL };
struct El { Btn id; Kind kind; int16_t x, y, w, h; const char* label; };

El            s_el[B_COUNT];
int           s_nEl = 0;
Layout        s_layout{};
Video         s_video{};
size_t        s_fbCapBytes = 0;
uint16_t*     s_buf[2] = { nullptr, nullptr };
volatile int  s_backIdx = 0;
volatile int  s_frontIdx = 1;
uint16_t*     s_xLut = nullptr;      // allocated to 480 entries max
uint16_t*     s_yLut = nullptr;      // allocated to 480 entries max
uint8_t*      s_ivN  = nullptr;
uint16_t*     s_iv   = nullptr;      // [kPhysH][kMaxIv][2]
LGFX_Sprite*  s_ovl  = nullptr;      // 480x320 or 320x480 8-bit paint-code layer (PSRAM)

bool             s_portraitCCW   = false;
CtrlLayoutConfig s_ctrlCfg{};
CtrlComputedGeom s_geom{};
uint8_t          s_opacityPct    = 75;
bool             s_opacityLoaded = false;
CustomPaintFn    s_customFn      = nullptr;
void*            s_customCtx     = nullptr;
volatile bool    s_ovlDirty      = false;

portMUX_TYPE  s_touchMux = portMUX_INITIALIZER_UNLOCKED;
RawTouch      s_rawPts[5]{};
uint8_t       s_rawCount = 0;

SemaphoreHandle_t s_frontFree  = nullptr;
SemaphoreHandle_t s_frameReady = nullptr;
TaskHandle_t      s_task       = nullptr;
volatile bool     s_run        = false;
volatile bool     s_stopped    = true;
volatile bool     s_pauseReq   = false;
volatile bool     s_paused     = false;
volatile bool     s_forceFull  = true;
volatile uint32_t s_held       = 0;
volatile bool     s_menuTap    = false;
volatile uint32_t s_fps        = 0;

void loadOpacityNvs() {
    if (s_opacityLoaded) return;
    s_opacityLoaded = true;
    ctrlLayoutLoad(s_ctrlCfg);
    s_opacityPct = s_ctrlCfg.opacityPct;
    ctrlLayoutComputeGeom(s_ctrlCfg, s_geom, s_portraitCCW ? kPhysH : kPhysW, s_portraitCCW ? kPhysW : kPhysH);
}

void saveOpacityNvs() {
    s_ctrlCfg.opacityPct = s_opacityPct;
    ctrlLayoutSave(s_ctrlCfg);
}

inline uint16_t blend565(uint16_t fg, uint16_t bg, uint32_t a32) {
    if (a32 == 0U) return bg;
    if (a32 >= 32U) return fg;
    uint32_t f = (fg | (static_cast<uint32_t>(fg) << 16)) & 0x07E0F81FUL;
    uint32_t b = (bg | (static_cast<uint32_t>(bg) << 16)) & 0x07E0F81FUL;
    uint32_t r = ((f * a32 + b * (32U - a32)) >> 5) & 0x07E0F81FUL;
    return static_cast<uint16_t>(r | (r >> 16));
}

inline uint32_t effectiveAlpha(uint8_t code) {
    uint32_t base = kCodeAlpha[code];
    if (code == P_GEAR) {
        uint32_t a = (base * s_opacityPct) / 100U;
        return (a < 16U) ? 16U : a;
    }
    uint32_t a = (base * s_opacityPct) / 100U;
    return (a > 32U) ? 32U : a;
}

void rebuildScaleLuts() {
    if (!s_xLut || !s_yLut) return;
    const int dw = (s_video.dstW > 0 && s_video.dstW <= 480) ? s_video.dstW : 1;
    const int dh = (s_video.dstH > 0 && s_video.dstH <= 480) ? s_video.dstH : 1;
    for (int i = 0; i < dw; i++) {
        s_xLut[i] = static_cast<uint16_t>((static_cast<int32_t>(i) * s_video.srcW) / dw);
    }
    for (int i = 0; i < dh; i++) {
        s_yLut[i] = static_cast<uint16_t>((static_cast<int32_t>(i) * s_video.srcH) / dh);
    }
}

void addEl(Btn id, Kind k, int16_t x, int16_t y, int16_t w, int16_t h, const char* label) {
    if (s_nEl < static_cast<int>(B_COUNT)) s_el[s_nEl++] = El{ id, k, x, y, w, h, label };
}

void buildElements() {
    ctrlLayoutComputeGeom(s_ctrlCfg, s_geom, s_portraitCCW ? kPhysH : kPhysW, s_portraitCCW ? kPhysW : kPhysH);
    s_nEl = 0;
    addEl(B_UP, K_DPAD, s_geom.padCx, s_geom.padCy, s_geom.padR, s_geom.padR, nullptr);
    if (s_layout.a) addEl(B_A, K_CIRCLE, s_geom.aCx, s_geom.aCy, s_geom.abR, s_geom.abR, s_layout.a);
    if (s_layout.b) addEl(B_B, K_CIRCLE, s_geom.bCx, s_geom.bCy, s_geom.abR, s_geom.abR, s_layout.b);
    for (int i = 0; i < 3; i++) {
        if (s_layout.x[i]) addEl(static_cast<Btn>(B_X1 + i), K_CIRCLE, s_geom.xCx[i], s_geom.xCy[i], s_geom.xR, s_geom.xR, s_layout.x[i]);
    }
    for (int i = 0; i < 3; i++) {
        if (s_layout.pill[i]) addEl(static_cast<Btn>(B_P1 + i), K_PILL, s_geom.pillX[i], s_geom.barY, s_geom.pillW, s_geom.barH, s_layout.pill[i]);
    }
    addEl(B_MENU, K_PILL, s_geom.menuX, s_geom.barY, s_geom.pillW, s_geom.barH, "GUNK");
}

void buildIntervals() {
    for (int y = 0; y < kPhysH; y++) {
        uint16_t a0[B_COUNT], a1[B_COUNT];
        int n = 0;
        for (int e = 0; e < s_nEl; e++) {
            const El& el = s_el[e];
            int x0, x1, y0, y1;
            if (el.kind == K_PILL) { x0 = el.x - 1; x1 = el.x + el.w + 1; y0 = el.y - 1; y1 = el.y + el.h + 1; }
            else { x0 = el.x - el.w - 2; x1 = el.x + el.w + 3; y0 = el.y - el.h - 2; y1 = el.y + el.h + 3; }
            if (y < y0 || y >= y1) continue;
            if (x0 < 0) x0 = 0;
            if (x1 > kPhysW) x1 = kPhysW;
            if (x1 <= x0) continue;
            a0[n] = static_cast<uint16_t>(x0); a1[n] = static_cast<uint16_t>(x1); n++;
        }
        for (int i = 1; i < n; i++) {
            const uint16_t s0 = a0[i], s1 = a1[i];
            int j = i - 1;
            while (j >= 0 && a0[j] > s0) { a0[j + 1] = a0[j]; a1[j + 1] = a1[j]; j--; }
            a0[j + 1] = s0; a1[j + 1] = s1;
        }
        int m = 0;
        uint16_t* row = s_iv + y * kMaxIv * 2;
        for (int i = 0; i < n; i++) {
            if (m > 0 && a0[i] <= row[(m - 1) * 2 + 1]) {
                if (a1[i] > row[(m - 1) * 2 + 1]) row[(m - 1) * 2 + 1] = a1[i];
            } else if (m < kMaxIv) {
                row[m * 2] = a0[i]; row[m * 2 + 1] = a1[i]; m++;
            } else {
                row[(m - 1) * 2 + 1] = a1[i];
            }
        }
        s_ivN[y] = static_cast<uint8_t>(m);
    }
}

void drawLabel(LGFX_Sprite& g, const char* s, int16_t cx, int16_t cy, bool big) {
    g.setFont(big ? &fonts::FreeSansBold12pt7b : &fonts::FreeSansBold9pt7b);
    g.setTextDatum(MC_DATUM);
    g.setTextColor(static_cast<uint8_t>(P_LABEL));
    g.drawString(s, cx, cy);
}

void renderOverlay(uint32_t held) {
    if (!s_ovl) return;
    LGFX_Sprite& g = *s_ovl;
    if (s_customFn) {
        const int16_t lw = s_portraitCCW ? kPhysH : kPhysW;
        const int16_t lh = s_portraitCCW ? kPhysW : kPhysH;
        s_customFn(g, lw, lh, s_customCtx);
        return;
    }
    g.fillScreen(static_cast<uint8_t>(P_NONE));
    for (int e = 0; e < s_nEl; e++) {
        const El& el = s_el[e];
        if (el.kind == K_DPAD) {
            const int cx = el.x, cy = el.y, r = el.w;
            g.fillCircle(cx, cy, r, static_cast<uint8_t>(P_BASE));
            g.drawCircle(cx, cy, r, static_cast<uint8_t>(P_LINE));
            g.drawCircle(cx, cy, r - 1, static_cast<uint8_t>(P_LINE));
            const int a = 20, t = r - 8, in = 22;
            auto arrow = [&](Btn b, int tx, int ty, int bx1, int by1, int bx2, int by2) {
                const bool on = (held & btnMask(b)) != 0U;
                g.fillTriangle(tx, ty, bx1, by1, bx2, by2, static_cast<uint8_t>(on ? P_ARROW_ON : P_ARROW));
            };
            arrow(B_UP,    cx, cy - t, cx - a, cy - in, cx + a, cy - in);
            arrow(B_DOWN,  cx, cy + t, cx - a, cy + in, cx + a, cy + in);
            arrow(B_LEFT,  cx - t, cy, cx - in, cy - a, cx - in, cy + a);
            arrow(B_RIGHT, cx + t, cy, cx + in, cy - a, cx + in, cy + a);
            g.drawCircle(cx, cy, 10, static_cast<uint8_t>(P_LINE));
            continue;
        }
        const bool on = (held & btnMask(el.id)) != 0U;
        if (el.kind == K_CIRCLE) {
            g.fillCircle(el.x, el.y, el.w, static_cast<uint8_t>(on ? P_FILL_ON : P_FILL));
            g.drawCircle(el.x, el.y, el.w, static_cast<uint8_t>(on ? P_LINE_ON : P_LINE));
            g.drawCircle(el.x, el.y, el.w - 1, static_cast<uint8_t>(on ? P_LINE_ON : P_LINE));
            drawLabel(g, el.label, el.x, el.y, el.w >= kAbR);
        } else {
            g.fillRoundRect(el.x, el.y, el.w, el.h, el.h / 2, static_cast<uint8_t>(on ? P_FILL_ON : P_FILL));
            g.drawRoundRect(el.x, el.y, el.w, el.h, el.h / 2, static_cast<uint8_t>(on ? P_LINE_ON : P_LINE));
            drawLabel(g, el.label, el.x + el.w / 2, el.y + el.h / 2, false);
        }
    }
}

uint32_t pollTouch() {
    lgfx::touch_point_t tp[5];
    const uint8_t n = static_cast<uint8_t>(sa::tft().getTouch(tp, 5));
    RawTouch mapped[5];
    for (uint8_t i = 0; i < n; i++) {
        if (s_portraitCCW) {
            int16_t px = tp[i].y;
            int16_t py = static_cast<int16_t>((kPhysW - 1) - tp[i].x);
            if (px < 0) px = 0; else if (px >= kPhysH) px = kPhysH - 1;
            if (py < 0) py = 0; else if (py >= kPhysW) py = kPhysW - 1;
            mapped[i] = { px, py, static_cast<uint8_t>(tp[i].id) };
        } else {
            mapped[i] = { tp[i].x, tp[i].y, static_cast<uint8_t>(tp[i].id) };
        }
    }
    portENTER_CRITICAL(&s_touchMux);
    s_rawCount = n;
    for (uint8_t i = 0; i < n; i++) s_rawPts[i] = mapped[i];
    portEXIT_CRITICAL(&s_touchMux);

    if (s_customFn) return 0U;

    uint32_t m = 0;
    for (uint8_t i = 0; i < n; i++) {
        const int x = mapped[i].x, y = mapped[i].y;
        const int dx = x - s_geom.padCx, dy = y - s_geom.padCy, d2 = dx * dx + dy * dy;
        const int padHitR = s_geom.padR + 22;
        if (d2 <= padHitR * padHitR && x < (s_geom.padCx + padHitR + 12) && y > (s_geom.barY + s_geom.barH)) {
            if (d2 >= 11 * 11) {
                if (dy < 0 && -dy * 5 > abs(dx) * 2) m |= btnMask(B_UP);
                if (dy > 0 &&  dy * 5 > abs(dx) * 2) m |= btnMask(B_DOWN);
                if (dx < 0 && -dx * 5 > abs(dy) * 2) m |= btnMask(B_LEFT);
                if (dx > 0 &&  dx * 5 > abs(dy) * 2) m |= btnMask(B_RIGHT);
            }
            continue;
        }
        bool used = false;
        for (int e = 0; e < s_nEl && !used; e++) {
            const El& el = s_el[e];
            if (el.kind == K_PILL && sa::hit(x, y, el.x - 4, el.y - 6, el.w + 8, el.h + 14)) { m |= btnMask(el.id); used = true; }
        }
        if (used) continue;
        int best = -1;
        int32_t bestScore = INT32_MAX;
        for (int e = 0; e < s_nEl; e++) {
            const El& el = s_el[e];
            if (el.kind != K_CIRCLE) continue;
            const int ex = x - el.x, ey = y - el.y, rr = el.w + 12;
            const int32_t dd = ex * ex + ey * ey;
            if (dd > rr * rr) continue;
            const int32_t score = (dd * 1024) / (rr * rr);
            if (score < bestScore) { bestScore = score; best = e; }
        }
        if (best >= 0) m |= btnMask(s_el[best].id);
    }
    return m;
}

// DisplayHw strip callback (core 0): scale (+ optional 90° CCW rotate) front frame + blend overlay.
void composeStrip(LGFX_Sprite& sp, int16_t stripY, int16_t stripH, void* ctx) {
    const uint16_t* front = static_cast<const uint16_t*>(ctx);
    uint16_t* buf = static_cast<uint16_t*>(sp.getBuffer());
    const Video& v = s_video;
    const uint16_t bgS = __builtin_bswap16(v.bg565);
    const uint8_t* ovl = static_cast<const uint8_t*>(s_ovl->getBuffer());

    uint32_t alphaLut[P_COUNT];
    for (uint8_t c = 0; c < P_COUNT; c++) alphaLut[c] = effectiveAlpha(c);

    if (!s_portraitCCW) {
        for (int16_t r = 0; r < stripH; r++) {
            const int16_t y = static_cast<int16_t>(stripY + r);
            uint16_t* dst = buf + r * kPhysW;
            if (y >= v.dstY && y < v.dstY + v.dstH) {
                const uint16_t* src = front + static_cast<int32_t>(s_yLut[y - v.dstY]) * v.srcW;
                int x = 0;
                for (; x < v.dstX; x++) dst[x] = bgS;
                uint16_t* d = dst + v.dstX;
                for (int i = 0; i < v.dstW; i++) d[i] = __builtin_bswap16(src[s_xLut[i]]);
                for (x = v.dstX + v.dstW; x < kPhysW; x++) dst[x] = bgS;
            } else {
                for (int x = 0; x < kPhysW; x++) dst[x] = bgS;
            }
            const uint8_t* orow = ovl + y * kPhysW;
            if (s_customFn) {
                for (int x = 0; x < kPhysW; x++) {
                    const uint8_t c = orow[x];
                    if (c == P_NONE || c >= P_COUNT) continue;
                    const uint16_t base = __builtin_bswap16(dst[x]);
                    dst[x] = __builtin_bswap16(blend565(kCodeColor[c], base, alphaLut[c]));
                }
            } else {
                const uint8_t n = s_ivN[y];
                if (n == 0) continue;
                const uint16_t* iv = s_iv + y * kMaxIv * 2;
                for (uint8_t k = 0; k < n; k++) {
                    for (int x = iv[k * 2]; x < iv[k * 2 + 1]; x++) {
                        const uint8_t c = orow[x];
                        if (c == P_NONE || c >= P_COUNT) continue;
                        const uint16_t base = __builtin_bswap16(dst[x]);
                        dst[x] = __builtin_bswap16(blend565(kCodeColor[c], base, alphaLut[c]));
                    }
                }
            }
        }
    } else {
        // 90° CCW Portrait: logical (px in 0..319, py in 0..479) <-> physical (lx = 479 - py, ly = px)
        const int16_t logW = kPhysH; // 320
        for (int16_t r = 0; r < stripH; r++) {
            const int16_t px = static_cast<int16_t>(stripY + r); // physical ly == logical px (0..319)
            uint16_t* dst = buf + r * kPhysW;
            const bool inX = (px >= v.dstX && px < v.dstX + v.dstW);
            const uint16_t sx = inX ? s_xLut[px - v.dstX] : 0;

            for (int16_t lx = 0; lx < kPhysW; lx++) {
                const int16_t py = static_cast<int16_t>((kPhysW - 1) - lx); // logical py (0..479)
                uint16_t pixNative = v.bg565;
                if (inX && py >= v.dstY && py < v.dstY + v.dstH) {
                    const uint16_t sy = s_yLut[py - v.dstY];
                    pixNative = front[static_cast<int32_t>(sy) * v.srcW + sx];
                }
                const uint8_t c = ovl[static_cast<int32_t>(py) * logW + px];
                if (c != P_NONE && c < P_COUNT) {
                    pixNative = blend565(kCodeColor[c], pixNative, alphaLut[c]);
                }
                dst[lx] = __builtin_bswap16(pixNative);
            }
        }
    }
}

void presenterTask(void* arg) {
    (void)arg;
    uint32_t prevHeld = 0xFFFFFFFFUL;
    uint32_t prevMenu = 0;
    uint32_t frames = 0, fpsT0 = millis();
    while (s_run) {
        if (s_pauseReq) {
            s_paused = true;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        s_paused = false;
        const bool newFrame = xSemaphoreTake(s_frameReady, pdMS_TO_TICKS(16)) == pdTRUE;
        if (s_pauseReq) {
            if (newFrame) xSemaphoreGive(s_frameReady);
            continue;
        }
        const uint32_t h = pollTouch();
        const uint32_t menuNow = h & btnMask(B_MENU);
        if (menuNow && !prevMenu) s_menuTap = true;
        prevMenu = menuNow;
        s_held = h;
        bool dirty = newFrame || s_forceFull;
        if (s_customFn) {
            if (s_ovlDirty) {
                s_ovlDirty = false;
                renderOverlay(0);
                dirty = true;
            }
        } else if (h != prevHeld) {
            prevHeld = h;
            renderOverlay(h);
            dirty = true;
        }
        if (dirty) {
            s_forceFull = false;
            FrameRenderTimings t{};
            g_displayHw.renderDirtyStrips(g_displayHw.allStripsMask(), composeStrip, s_buf[s_frontIdx], t);
            frames++;
            if (g_displayHw.isRevealPending()) {
                g_displayHw.revealAfterFirstFrame(200U, 180U, true);
            }
        }
        if (newFrame) xSemaphoreGive(s_frontFree);
        const uint32_t now = millis();
        if (now - fpsT0 >= 1000UL) { s_fps = frames; frames = 0; fpsT0 = now; }
        vTaskDelay(1);
    }
    s_stopped = true;
    vTaskDelete(nullptr);
}

void* allocFrame(size_t bytes, bool preferInternal) {
    void* p = nullptr;
    if (preferInternal && heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > bytes + 48000U) {
        p = heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!p) p = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p;
}

bool recreateOverlaySprite(bool portraitCCW) {
    if (!s_ovl) {
        s_ovl = new LGFX_Sprite(&sa::tft());
    } else {
        s_ovl->deleteSprite();
    }
    s_ovl->setPsram(true);
    s_ovl->setColorDepth(8);
    const int16_t lw = portraitCCW ? kPhysH : kPhysW;
    const int16_t lh = portraitCCW ? kPhysW : kPhysH;
    return s_ovl->createSprite(lw, lh) != nullptr;
}

void cleanupBuffers() {
    for (int i = 0; i < 2; i++) {
        if (s_buf[i]) { heap_caps_free(s_buf[i]); s_buf[i] = nullptr; }
    }
    if (s_xLut) { heap_caps_free(s_xLut); s_xLut = nullptr; }
    if (s_yLut) { heap_caps_free(s_yLut); s_yLut = nullptr; }
    if (s_ivN)  { heap_caps_free(s_ivN);  s_ivN  = nullptr; }
    if (s_iv)   { heap_caps_free(s_iv);   s_iv   = nullptr; }
    if (s_ovl)  { s_ovl->deleteSprite(); delete s_ovl; s_ovl = nullptr; }
    if (s_frontFree)  { vSemaphoreDelete(s_frontFree);  s_frontFree  = nullptr; }
    if (s_frameReady) { vSemaphoreDelete(s_frameReady); s_frameReady = nullptr; }
    s_fbCapBytes = 0;
    s_customFn   = nullptr;
    s_customCtx  = nullptr;
}

} // namespace

bool begin(const Layout& layout, const Video& video, bool preferInternal,
           bool portraitCCW, int16_t maxSrcW, int16_t maxSrcH) {
    if (s_run) return true;
    loadOpacityNvs();
    s_layout      = layout;
    s_video       = video;
    s_portraitCCW = portraitCCW;
    const int16_t allocW = (maxSrcW > video.srcW) ? maxSrcW : video.srcW;
    const int16_t allocH = (maxSrcH > video.srcH) ? maxSrcH : video.srcH;
    s_fbCapBytes  = static_cast<size_t>(allocW) * static_cast<size_t>(allocH) * 2U;

    s_buf[0] = static_cast<uint16_t*>(allocFrame(s_fbCapBytes, preferInternal));
    s_buf[1] = static_cast<uint16_t*>(allocFrame(s_fbCapBytes, preferInternal));
    s_xLut   = static_cast<uint16_t*>(heap_caps_malloc(480 * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    s_yLut   = static_cast<uint16_t*>(heap_caps_malloc(480 * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    s_ivN    = static_cast<uint8_t*>(heap_caps_calloc(kPhysH, 1, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    s_iv     = static_cast<uint16_t*>(heap_caps_calloc(kPhysH * kMaxIv * 2, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!s_buf[0] || !s_buf[1] || !s_xLut || !s_yLut || !s_ivN || !s_iv || !g_displayHw.spriteReady()) {
        cleanupBuffers();
        return false;
    }
    rebuildScaleLuts();
    if (!recreateOverlaySprite(s_portraitCCW)) {
        cleanupBuffers();
        return false;
    }
    buildElements();
    buildIntervals();
    renderOverlay(0);
    s_frontFree  = xSemaphoreCreateBinary();
    s_frameReady = xSemaphoreCreateBinary();
    if (!s_frontFree || !s_frameReady) {
        cleanupBuffers();
        return false;
    }
    xSemaphoreGive(s_frontFree);
    s_backIdx   = 0;
    s_frontIdx  = 1;
    s_held      = 0;
    s_menuTap   = false;
    s_pauseReq  = false;
    s_paused    = false;
    s_forceFull = true;
    s_ovlDirty  = true;
    s_run       = true;
    s_stopped   = false;
    if (xTaskCreatePinnedToCore(presenterTask, "SA_Present", 16384, nullptr, 6, &s_task, 0) != pdPASS) {
        s_run     = false;
        s_stopped = true;
        cleanupBuffers();
        return false;
    }
    return true;
}

uint16_t* back() { return s_buf[s_backIdx]; }

bool canSubmit() { return s_frontFree && uxSemaphoreGetCount(s_frontFree) > 0; }

void submit(bool wait) {
    if (!s_run) return;
    if (xSemaphoreTake(s_frontFree, wait ? pdMS_TO_TICKS(200) : 0) != pdTRUE) return;
    s_frontIdx = s_backIdx;
    s_backIdx ^= 1;
    xSemaphoreGive(s_frameReady);
}

uint32_t held() { return s_held; }

bool takeMenuTap() {
    if (!s_menuTap) return false;
    s_menuTap = false;
    return true;
}

void pause() {
    if (!s_run) return;
    s_pauseReq = true;
    const uint32_t t0 = millis();
    while (!s_paused && (millis() - t0) < 600UL) vTaskDelay(pdMS_TO_TICKS(2));
    s_held = 0;
}

void resume() {
    if (!s_run) return;
    sa::waitRelease();
    s_menuTap   = false;
    s_ovlDirty  = true;
    s_forceFull = true;
    s_pauseReq  = false;
}

void end() {
    if (!s_run) return;
    s_pauseReq = false;
    s_run      = false;
    const uint32_t t0 = millis();
    while (!s_stopped && (millis() - t0) < 600UL) vTaskDelay(pdMS_TO_TICKS(2));
    s_task = nullptr;
    cleanupBuffers();
}

uint32_t presentedFps() { return s_fps; }

int menu(const char* title, const char* const* items, int n, bool keepPaused) {
    pause();
    const int sel = sa::pickFromList(title, items, n, "Resume");
    if (!keepPaused) resume();
    return sel;
}

bool setVideoAndOrientation(const Video& video, bool portraitCCW) {
    const size_t needed = static_cast<size_t>(video.srcW) * static_cast<size_t>(video.srcH) * 2U;
    if (needed > s_fbCapBytes) return false;
    const bool wasRunning = s_run && !s_paused;
    if (wasRunning) pause();
    s_video       = video;
    s_portraitCCW = portraitCCW;
    if (s_buf[0]) memset(s_buf[0], 0, needed);
    if (s_buf[1]) memset(s_buf[1], 0, needed);
    rebuildScaleLuts();
    recreateOverlaySprite(s_portraitCCW);
    renderOverlay(0);
    s_ovlDirty  = true;
    s_forceFull = true;
    if (wasRunning) resume();
    return true;
}

bool    isPortraitCCW() { return s_portraitCCW; }
int16_t logicalW()      { return s_portraitCCW ? kPhysH : kPhysW; }
int16_t logicalH()      { return s_portraitCCW ? kPhysW : kPhysH; }

void setOpacityPct(uint8_t pct) {
    loadOpacityNvs();
    if (pct < 15U) pct = 15U;
    if (pct > 100U) pct = 100U;
    s_opacityPct = pct;
    saveOpacityNvs();
    s_forceFull = true;
}

uint8_t opacityPct() {
    loadOpacityNvs();
    return s_opacityPct;
}

const CtrlLayoutConfig& ctrlConfig() {
    loadOpacityNvs();
    return s_ctrlCfg;
}

void reloadCtrlConfig() {
    s_opacityLoaded = false;
    loadOpacityNvs();
    if (s_run) {
        buildElements();
        buildIntervals();
        s_ovlDirty  = true;
        s_forceFull = true;
    }
}

void playExitFadeOutTransition() {
    const uint8_t startBl = g_displayHw.currentBacklight();
    if (startBl > 0U) {
        for (int step = 1; step <= 12; ++step) {
            const float prog = static_cast<float>(step) / 12.0f;
            g_displayHw.setBacklight(icmGammaRampDown(startBl, prog));
            vTaskDelay(pdMS_TO_TICKS(16));
        }
    }
    g_displayHw.setBacklight(0U);
    {
        Spi2Guard guard(false);
        sa::tft().fillScreen(TFT_BLACK);
    }
}

int gunkSettingsModal(GunkSettingsDesc& desc) {
    pause();
    sa::waitRelease();

    LGFX_Sprite canvas(&sa::tft());
    canvas.setPsram(true);
    canvas.setColorDepth(16);

    bool localPortrait = desc.allowPortrait ? desc.portraitCCW : s_portraitCCW;
    bool confirmExit   = false;
    bool redraw        = true;
    bool wasDown       = false;
    bool draggingVol   = false;
    int16_t downX = 0, downY = 0;
    int16_t lastX = 0, lastY = 0;
    char statusPill[44] = "";
    uint32_t statusUntilMs = 0U;

    // Modern Smooth Gunk UI Palette (matte obsidian cards + emerald / cyan accents)
    constexpr uint32_t kBgObsidian = 0x090D12UL;
    constexpr uint32_t kHdrBg      = 0x0E151EUL;
    constexpr uint32_t kCardBg     = 0x131C26UL;
    constexpr uint32_t kCardBorder = 0x243446UL;
    constexpr uint32_t kEmerald    = 0x18D860UL;
    constexpr uint32_t kEmeraldBg  = 0x0E2E1DUL;
    constexpr uint32_t kCyan       = 0x00C8FFUL;
    constexpr uint32_t kCyanBg     = 0x0C2636UL;
    constexpr uint32_t kTextBright = 0xF0F6FCUL;
    constexpr uint32_t kTextMuted  = 0x8BA0B6UL;
    constexpr uint32_t kCrimson    = 0xE54850UL;
    constexpr uint32_t kCrimsonBg  = 0x2C1115UL;

    auto flushModal = [&]() {
        const uint16_t* cbuf = static_cast<const uint16_t*>(canvas.getBuffer());
        if (!cbuf) return;
        if (!localPortrait) {
            Spi2Guard guard(false);
            canvas.pushSprite(&sa::tft(), 0, 0);
        } else {
            struct RotCtx { const uint16_t* src; };
            RotCtx rctx{ cbuf };
            auto rotCb = [](LGFX_Sprite& sp, int16_t stripY, int16_t stripH, void* p) {
                const uint16_t* src = static_cast<const RotCtx*>(p)->src;
                uint16_t* dst = static_cast<uint16_t*>(sp.getBuffer());
                for (int16_t r = 0; r < stripH; r++) {
                    const int16_t px = static_cast<int16_t>(stripY + r);
                    uint16_t* row = dst + r * kPhysW;
                    for (int16_t lx = 0; lx < kPhysW; lx++) {
                        const int16_t py = static_cast<int16_t>((kPhysW - 1) - lx);
                        row[lx] = src[static_cast<int32_t>(py) * kPhysH + px];
                    }
                }
            };
            FrameRenderTimings t{};
            g_displayHw.renderDirtyStrips(g_displayHw.allStripsMask(), rotCb, &rctx, t);
        }
    };

    int result = 0;
    for (;;) {
        const uint32_t nowMs = millis();
        if (statusUntilMs != 0U && static_cast<int32_t>(nowMs - statusUntilMs) >= 0) {
            statusUntilMs = 0U;
            statusPill[0] = '\0';
            redraw = true;
        }

        const int16_t lw = localPortrait ? kPhysH : kPhysW;
        const int16_t lh = localPortrait ? kPhysW : kPhysH;
        const int16_t padX = 10;
        const int16_t fullW = lw - 2 * padX;

        // Responsive coordinates for Landscape (480x320) & 90 CCW Portrait (320x480)
        const int16_t hdrH   = 36;
        const int16_t saveY  = hdrH + 6;
        const int16_t saveH  = 38;
        const int16_t volY   = saveY + saveH + 6;
        const int16_t volH   = 42;
        const int16_t chtY   = volY + volH + 6;
        const int16_t chtH   = localPortrait ? 136 : 92;
        const int16_t optY   = chtY + chtH + 6;
        const int16_t optH   = 36;
        const int16_t botH   = 40;
        const int16_t botY   = lh - botH - 6;

        const int16_t slTrackX = padX + (localPortrait ? 86 : 114);
        const int16_t slTrackW = fullW - (localPortrait ? 142 : 174);

        if (redraw) {
            redraw = false;
            if (canvas.width() != lw || canvas.height() != lh) {
                canvas.deleteSprite();
                canvas.createSprite(lw, lh);
            }
            canvas.fillScreen(kBgObsidian);

            // 1. Modern Gunk Top Header + [RESUME] Pill
            canvas.fillRect(0, 0, lw, hdrH, kHdrBg);
            canvas.drawFastHLine(0, hdrH - 1, lw, kCyan);
            canvas.fillCircle(16, hdrH / 2, 4, kEmerald);
            canvas.setFont(&fonts::FreeSansBold9pt7b);
            canvas.setTextDatum(ML_DATUM);
            canvas.setTextColor(kTextBright);
            canvas.drawString(desc.gameTitle ? desc.gameTitle : "GUNK SETTINGS", 26, hdrH / 2);

            const int16_t resW = 88;
            canvas.fillRoundRect(lw - padX - resW, 5, resW, hdrH - 10, (hdrH - 10) / 2, kEmerald);
            canvas.setFont(&fonts::Font2);
            canvas.setTextDatum(MC_DATUM);
            canvas.setTextColor(0x05120AUL);
            canvas.drawString("RESUME >", lw - padX - resW / 2, hdrH / 2);

            // 2. Row 1: Save State / Progress Card + Optional Secondary Action
            const bool hasExtra = (desc.extraLabel && desc.extraLabel[0] != '\0');
            const int16_t saveW = hasExtra ? ((fullW - 8) / 2) : fullW;
            canvas.fillRoundRect(padX, saveY, saveW, saveH, 8, kEmeraldBg);
            canvas.drawRoundRect(padX, saveY, saveW, saveH, 8, kEmerald);
            canvas.setFont(&fonts::Font2);
            canvas.setTextDatum(MC_DATUM);
            canvas.setTextColor(kEmerald);
            canvas.drawString(statusPill[0] ? statusPill : (desc.saveLabel ? desc.saveLabel : "SAVE GAME"),
                              padX + saveW / 2, saveY + saveH / 2);

            if (hasExtra) {
                const int16_t exX = padX + saveW + 8;
                const int16_t exW = fullW - saveW - 8;
                canvas.fillRoundRect(exX, saveY, exW, saveH, 8, kCyanBg);
                canvas.drawRoundRect(exX, saveY, exW, saveH, 8, kCyan);
                canvas.setTextColor(kCyan);
                canvas.drawString(desc.extraLabel, exX + exW / 2, saveY + saveH / 2);
            }

            // 3. Row 2: Synced Master Volume Smooth Touch Slider
            canvas.fillRoundRect(padX, volY, fullW, volH, 8, kCardBg);
            canvas.drawRoundRect(padX, volY, fullW, volH, 8, draggingVol ? kCyan : kCardBorder);
            const uint8_t curVol = gaudio::volume();
            canvas.setTextDatum(ML_DATUM);
            canvas.setFont(&fonts::Font2);
            canvas.setTextColor(kTextBright);
            char vLbl[20];
            snprintf(vLbl, sizeof(vLbl), "VOL %u%%", static_cast<unsigned>(curVol));
            canvas.drawString(vLbl, padX + 10, volY + volH / 2);

            const int16_t trY = volY + (volH - 12) / 2;
            canvas.fillRoundRect(slTrackX, trY, slTrackW, 12, 6, 0x070B10UL);
            canvas.drawRoundRect(slTrackX, trY, slTrackW, 12, 6, kCardBorder);
            const int16_t fillW = static_cast<int16_t>((static_cast<int32_t>(curVol) * (slTrackW - 4)) / 100);
            if (fillW > 2) {
                canvas.fillRoundRect(slTrackX + 2, trY + 2, fillW, 8, 4, (curVol > 0U) ? kCyan : kTextMuted);
            }
            const int16_t knobX = slTrackX + 2 + fillW;
            canvas.fillCircle(knobX, volY + volH / 2, 8, 0xFFFFFFUL);
            canvas.drawCircle(knobX, volY + volH / 2, 8, kBgObsidian);

            // Mute pill on right of volume card
            const int16_t muteW = 46;
            const int16_t muteX = padX + fullW - muteW - 6;
            const bool isMuted  = (curVol == 0U);
            canvas.fillRoundRect(muteX, volY + 7, muteW, volH - 14, 6, isMuted ? kCrimsonBg : 0x1A2634UL);
            canvas.drawRoundRect(muteX, volY + 7, muteW, volH - 14, 6, isMuted ? kCrimson : kCardBorder);
            canvas.setTextDatum(MC_DATUM);
            canvas.setTextColor(isMuted ? 0xFF9898UL : kTextMuted);
            canvas.drawString(isMuted ? "MUTE" : "ON", muteX + muteW / 2, volY + volH / 2);

            // 4. Row 3: Built-In Non-Hex Cheat Toggles (or Speed / Controls Card)
            canvas.fillRoundRect(padX, chtY, fullW, chtH, 8, kCardBg);
            canvas.drawRoundRect(padX, chtY, fullW, chtH, 8, kCardBorder);

            if (desc.cheatCount > 0U) {
                canvas.setTextDatum(TL_DATUM);
                canvas.setFont(&fonts::Font0);
                canvas.setTextColor(kTextMuted);
                canvas.drawString("BUILT-IN CHEATS (TAP TO TOGGLE)", padX + 10, chtY + 6);

                const int cols = localPortrait ? 1 : 2;
                const int rows = (desc.cheatCount + cols - 1) / cols;
                const int16_t cellGapX = 8;
                const int16_t cellGapY = 5;
                const int16_t gridTop  = chtY + 18;
                const int16_t cellW    = (fullW - 16 - (cols - 1) * cellGapX) / cols;
                const int16_t cellH    = ((chtH - 24) - (rows - 1) * cellGapY) / max(1, rows);

                for (uint8_t ci = 0U; ci < desc.cheatCount && ci < 4U; ++ci) {
                    const int c = ci % cols;
                    const int r = ci / cols;
                    const int16_t cx = padX + 8 + c * (cellW + cellGapX);
                    const int16_t cy = gridTop + r * (cellH + cellGapY);
                    const bool on = (desc.cheatMask & (1U << ci)) != 0U;

                    canvas.fillRoundRect(cx, cy, cellW, cellH, 6, on ? kEmeraldBg : 0x0D131AUL);
                    canvas.drawRoundRect(cx, cy, cellW, cellH, 6, on ? kEmerald : 0x223040UL);
                    canvas.setFont(&fonts::Font2);
                    canvas.setTextDatum(ML_DATUM);
                    canvas.setTextColor(on ? kTextBright : kTextMuted);
                    canvas.drawString(desc.cheatNames[ci] ? desc.cheatNames[ci] : "Cheat", cx + 8, cy + cellH / 2);

                    // Sleek ON/OFF pill indicator
                    const int16_t swW = 36, swH = 18;
                    const int16_t swX = cx + cellW - swW - 6;
                    const int16_t swY = cy + (cellH - swH) / 2;
                    canvas.fillRoundRect(swX, swY, swW, swH, 9, on ? kEmerald : 0x1E2A36UL);
                    canvas.setTextDatum(MC_DATUM);
                    canvas.setTextColor(on ? 0x041208UL : kTextMuted);
                    canvas.drawString(on ? "ON" : "OFF", swX + swW / 2, swY + swH / 2);
                }
            } else {
                canvas.setTextDatum(MC_DATUM);
                canvas.setFont(&fonts::Font2);
                canvas.setTextColor(kTextMuted);
                canvas.drawString("CONTROLLER & DISPLAY OPTIONS", padX + fullW / 2, chtY + chtH / 2);
            }

            // 5. Row 4: Speed Multiplier Pills OR Opacity / Layout Quick Row
            if (optY + optH <= botY - 4) {
                if (desc.hasSpeedMult) {
                    static const char* const kSpdLbl[4] = { "1.0x", "1.25x", "1.5x", "2.0x" };
                    canvas.fillRoundRect(padX, optY, fullW, optH, 8, kCardBg);
                    canvas.drawRoundRect(padX, optY, fullW, optH, 8, kCardBorder);
                    canvas.setTextDatum(ML_DATUM);
                    canvas.setFont(&fonts::Font2);
                    canvas.setTextColor(kTextBright);
                    canvas.drawString("SPEED", padX + 10, optY + optH / 2);

                    const int16_t pStart = padX + (localPortrait ? 70 : 88);
                    const int16_t pSpan  = fullW - (localPortrait ? 78 : 96);
                    const int16_t pw     = (pSpan - 18) / 4;
                    for (uint8_t si = 0U; si < 4U; ++si) {
                        const int16_t px = pStart + si * (pw + 6);
                        const bool sel   = (desc.speedIdx == si);
                        canvas.fillRoundRect(px, optY + 6, pw, optH - 12, 6, sel ? kCyan : 0x0D141CUL);
                        canvas.drawRoundRect(px, optY + 6, pw, optH - 12, 6, sel ? kCyan : kCardBorder);
                        canvas.setTextDatum(MC_DATUM);
                        canvas.setTextColor(sel ? 0x041018UL : kTextMuted);
                        canvas.drawString(kSpdLbl[si], px + pw / 2, optY + optH / 2);
                    }
                } else if (desc.numLayouts > 0 || desc.allowPortrait) {
                    const int16_t halfW = (fullW - 8) / 2;
                    char layTxt[32];
                    const char* ln = (desc.layoutNames && desc.numLayouts > 0)
                                         ? desc.layoutNames[desc.layoutIdx % desc.numLayouts]
                                         : ctrlLayoutPresetName(s_ctrlCfg.preset);
                    snprintf(layTxt, sizeof(layTxt), "PAD: %.18s", ln);
                    canvas.fillRoundRect(padX, optY, halfW, optH, 8, kCardBg);
                    canvas.drawRoundRect(padX, optY, halfW, optH, 8, kCardBorder);
                    canvas.setTextDatum(MC_DATUM);
                    canvas.setFont(&fonts::Font2);
                    canvas.setTextColor(kCyan);
                    canvas.drawString(layTxt, padX + halfW / 2, optY + optH / 2);

                    const int16_t rX = padX + halfW + 8;
                    char orTxt[28];
                    if (desc.allowPortrait) {
                        snprintf(orTxt, sizeof(orTxt), localPortrait ? "VIEW: PORTRAIT" : "VIEW: WIDESCREEN");
                    } else {
                        snprintf(orTxt, sizeof(orTxt), "HUD OPACITY: %u%%", static_cast<unsigned>(opacityPct()));
                    }
                    canvas.fillRoundRect(rX, optY, fullW - halfW - 8, optH, 8, kCardBg);
                    canvas.drawRoundRect(rX, optY, fullW - halfW - 8, optH, 8, kCardBorder);
                    canvas.setTextColor(kTextBright);
                    canvas.drawString(orTxt, rX + (fullW - halfW - 8) / 2, optY + optH / 2);
                }
            }

            // 6. Bottom Bar: HUD Opacity Pill + [ SAVE & EXIT TO GUNKDIAG ]
            const int16_t opBtnW = localPortrait ? 104 : 138;
            char opTxt[24];
            snprintf(opTxt, sizeof(opTxt), "OPACITY %u%%", static_cast<unsigned>(opacityPct()));
            canvas.fillRoundRect(padX, botY, opBtnW, botH, 8, kCardBg);
            canvas.drawRoundRect(padX, botY, opBtnW, botH, 8, kCardBorder);
            canvas.setFont(&fonts::Font2);
            canvas.setTextDatum(MC_DATUM);
            canvas.setTextColor(kCyan);
            canvas.drawString(opTxt, padX + opBtnW / 2, botY + botH / 2);

            const int16_t exBtnX = padX + opBtnW + 8;
            const int16_t exBtnW = fullW - opBtnW - 8;
            canvas.fillRoundRect(exBtnX, botY, exBtnW, botH, 8, kCrimsonBg);
            canvas.drawRoundRect(exBtnX, botY, exBtnW, botH, 8, kCrimson);
            canvas.setTextColor(0xFFA0A4UL);
            canvas.drawString("SAVE & EXIT TO GUNKDIAG", exBtnX + exBtnW / 2, botY + botH / 2);

            // 7. Confirmed Exit Modal Overlay ("Save & Exit to GunkDiag?")
            if (confirmExit) {
                const int16_t mw = min<int16_t>(fullW - 8, 360);
                const int16_t mh = 152;
                const int16_t mx = (lw - mw) / 2;
                const int16_t my = (lh - mh) / 2;
                canvas.fillRoundRect(mx - 3, my - 3, mw + 6, mh + 6, 12, 0x04070AUL);
                canvas.fillRoundRect(mx, my, mw, mh, 10, 0x101822UL);
                canvas.drawRoundRect(mx, my, mw, mh, 10, kCyan);
                canvas.drawRoundRect(mx + 1, my + 1, mw - 2, mh - 2, 9, kCardBorder);

                canvas.setFont(&fonts::FreeSansBold9pt7b);
                canvas.setTextDatum(MC_DATUM);
                canvas.setTextColor(kTextBright);
                canvas.drawString("Save & Exit to GunkDiag?", mx + mw / 2, my + 34);

                canvas.setFont(&fonts::Font2);
                canvas.setTextColor(kTextMuted);
                canvas.drawString("Progress & settings auto-save before exit.", mx + mw / 2, my + 66);

                const int16_t bw = (mw - 28) / 2;
                const int16_t by = my + mh - 48;
                canvas.fillRoundRect(mx + 10, by, bw, 38, 7, 0x1C2733UL);
                canvas.drawRoundRect(mx + 10, by, bw, 38, 7, kCardBorder);
                canvas.setTextColor(kTextBright);
                canvas.drawString("CANCEL", mx + 10 + bw / 2, by + 19);

                const int16_t cfx = mx + 18 + bw;
                canvas.fillRoundRect(cfx, by, bw, 38, 7, kEmerald);
                canvas.setTextColor(0x041208UL);
                canvas.drawString("SAVE & EXIT", cfx + bw / 2, by + 19);
            }

            flushModal();
        }

        // Poll touch input (supports smooth live volume slider dragging + crisp tap release)
        lgfx::touch_point_t tp[1];
        const int n = sa::tft().getTouch(tp, 1);
        if (n > 0) {
            int16_t tx = tp[0].x, ty = tp[0].y;
            if (localPortrait) {
                const int16_t px = ty;
                const int16_t py = static_cast<int16_t>((kPhysW - 1) - tx);
                tx = px;
                ty = py;
            }
            lastX = tx;
            lastY = ty;
            if (!wasDown) {
                wasDown = true;
                downX   = tx;
                downY   = ty;
                if (!confirmExit && sa::hit(tx, ty, slTrackX - 10, volY, slTrackW + 20, volH)) {
                    draggingVol = true;
                }
            }
            if (draggingVol && !confirmExit) {
                const int rel = constrain(static_cast<int>(tx) - slTrackX, 0, static_cast<int>(slTrackW));
                const uint8_t newVol = static_cast<uint8_t>((rel * 100) / max<int>(1, slTrackW));
                if (newVol != gaudio::volume()) {
                    gaudio::setVolume(newVol);
                    redraw = true;
                }
            }
        } else if (wasDown) {
            wasDown = false;
            if (draggingVol) {
                draggingVol = false;
                redraw = true;
                continue;
            }

            if (confirmExit) {
                const int16_t mw = min<int16_t>(fullW - 8, 360);
                const int16_t mh = 152;
                const int16_t mx = (lw - mw) / 2;
                const int16_t my = (lh - mh) / 2;
                const int16_t bw = (mw - 28) / 2;
                const int16_t by = my + mh - 48;
                if (sa::hit(lastX, lastY, mx + 10, by, bw, 38)) {
                    confirmExit = false;
                    redraw = true;
                } else if (sa::hit(lastX, lastY, mx + 18 + bw, by, bw, 38)) {
                    // Auto-save game state/progress before smooth fade-out exit!
                    if (desc.onSave) {
                        char saveMsg[40] = "";
                        (void)desc.onSave(saveMsg, sizeof(saveMsg));
                    }
                    canvas.deleteSprite();
                    playExitFadeOutTransition();
                    return -1;
                }
                continue;
            }

            // Header [RESUME >]
            if (sa::hit(downX, downY, lw - padX - 96, 0, 96, hdrH + 2)) {
                result = 0;
                break;
            }

            // Row 1: Save & Extra
            const bool hasExtra = (desc.extraLabel && desc.extraLabel[0] != '\0');
            const int16_t saveW = hasExtra ? ((fullW - 8) / 2) : fullW;
            if (sa::hit(downX, downY, padX, saveY, saveW, saveH)) {
                char msg[40] = "";
                const bool ok = desc.onSave ? desc.onSave(msg, sizeof(msg)) : true;
                snprintf(statusPill, sizeof(statusPill), "%s",
                         msg[0] ? msg : (ok ? "SAVED!" : "SAVE UNAVAILABLE"));
                statusUntilMs = millis() + 1400UL;
                redraw = true;
                continue;
            }
            if (hasExtra && sa::hit(downX, downY, padX + saveW + 8, saveY, fullW - saveW - 8, saveH)) {
                result = 1;
                break;
            }

            // Row 2: Mute toggle pill
            const int16_t muteW = 46;
            const int16_t muteX = padX + fullW - muteW - 6;
            if (sa::hit(downX, downY, muteX - 4, volY, muteW + 10, volH)) {
                gaudio::setMute(!gaudio::muted());
                redraw = true;
                continue;
            }

            // Row 3: Non-Hex Cheat Toggles
            if (desc.cheatCount > 0U && sa::hit(downX, downY, padX, chtY + 14, fullW, chtH - 14)) {
                const int cols = localPortrait ? 1 : 2;
                const int rows = (desc.cheatCount + cols - 1) / cols;
                const int16_t cellGapX = 8;
                const int16_t cellGapY = 5;
                const int16_t gridTop  = chtY + 18;
                const int16_t cellW    = (fullW - 16 - (cols - 1) * cellGapX) / cols;
                const int16_t cellH    = ((chtH - 24) - (rows - 1) * cellGapY) / max(1, rows);
                for (uint8_t ci = 0U; ci < desc.cheatCount && ci < 4U; ++ci) {
                    const int c = ci % cols;
                    const int r = ci / cols;
                    const int16_t cx = padX + 8 + c * (cellW + cellGapX);
                    const int16_t cy = gridTop + r * (cellH + cellGapY);
                    if (sa::hit(downX, downY, cx, cy, cellW, cellH)) {
                        desc.cheatMask ^= static_cast<uint8_t>(1U << ci);
                        redraw = true;
                        break;
                    }
                }
                continue;
            }

            // Row 4: Speed Multiplier OR Layout/Orientation
            if (optY + optH <= botY - 4 && sa::hit(downX, downY, padX, optY, fullW, optH)) {
                if (desc.hasSpeedMult) {
                    const int16_t pStart = padX + (localPortrait ? 70 : 88);
                    const int16_t pSpan  = fullW - (localPortrait ? 78 : 96);
                    const int16_t pw     = (pSpan - 18) / 4;
                    for (uint8_t si = 0U; si < 4U; ++si) {
                        const int16_t px = pStart + si * (pw + 6);
                        if (sa::hit(downX, downY, px - 2, optY, pw + 4, optH)) {
                            desc.speedIdx = si;
                            redraw = true;
                            break;
                        }
                    }
                } else {
                    const int16_t halfW = (fullW - 8) / 2;
                    if (sa::hit(downX, downY, padX, optY, halfW, optH)) {
                        if (desc.numLayouts > 0) {
                            desc.layoutIdx = (desc.layoutIdx + 1) % desc.numLayouts;
                        } else {
                            ctrlLayoutApplyPreset(s_ctrlCfg, static_cast<uint8_t>((s_ctrlCfg.preset + 1U) % CTRL_PRESET_COUNT));
                            ctrlLayoutSave(s_ctrlCfg);
                            buildElements();
                            buildIntervals();
                        }
                        redraw = true;
                    } else if (desc.allowPortrait) {
                        localPortrait    = !localPortrait;
                        desc.portraitCCW = localPortrait;
                        redraw = true;
                    }
                }
                continue;
            }

            // Row 5: Bottom Opacity Pill + [SAVE & EXIT TO GUNKDIAG]
            const int16_t opBtnW = localPortrait ? 104 : 138;
            if (sa::hit(downX, downY, padX, botY, opBtnW, botH)) {
                static const uint8_t kOps[5] = { 15, 35, 55, 75, 100 };
                const uint8_t cur = opacityPct();
                int idx = 0;
                for (int i = 0; i < 5; ++i) if (cur >= kOps[i]) idx = i;
                setOpacityPct(kOps[(idx + 1) % 5]);
                redraw = true;
                continue;
            }
            if (sa::hit(downX, downY, padX + opBtnW + 8, botY, fullW - opBtnW - 8, botH)) {
                confirmExit = true;
                redraw = true;
                continue;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(12));
    }

    canvas.deleteSprite();
    if (result >= 0) {
        resume();
    }
    return result;
}

void setCustomPainter(CustomPaintFn fn, void* ctx) {
    s_customFn  = fn;
    s_customCtx = ctx;
    s_ovlDirty  = true;
    s_forceFull = true;
}

void requestOverlayRedraw() {
    s_ovlDirty  = true;
    s_forceFull = true;
}

uint8_t readTouches(RawTouch* out, uint8_t maxPts) {
    if (!out || maxPts == 0U) return 0U;
    portENTER_CRITICAL(&s_touchMux);
    const uint8_t n = (s_rawCount < maxPts) ? s_rawCount : maxPts;
    for (uint8_t i = 0; i < n; i++) out[i] = s_rawPts[i];
    portEXIT_CRITICAL(&s_touchMux);
    return n;
}

// Upright Gear ("⚙") Settings Modal rendered in logical space (Landscape 480x320 OR 90° CCW Portrait 320x480)
int gearModal(const char* title, const char* const* layoutNames, int numLayouts,
              int& ioLayoutIdx, bool& ioPortraitCCW, const char* extraActionLabel) {
    pause();
    sa::waitRelease();

    UiThemeConfig tcfg = makeStockSaabTheme();
    loadThemeNvs(tcfg);
    UiThemePalette pal{};
    computeThemePalette(tcfg, pal);

    LGFX_Sprite canvas(&sa::tft());
    canvas.setPsram(true);
    canvas.setColorDepth(16);

    bool localPortrait = ioPortraitCCW;
    bool redraw = true;
    bool down = false;
    int16_t downX = 0, downY = 0;

    auto flushModal = [&]() {
        const uint16_t* cbuf = static_cast<const uint16_t*>(canvas.getBuffer());
        if (!cbuf) return;
        if (!localPortrait) {
            Spi2Guard guard(false);
            canvas.pushSprite(&sa::tft(), 0, 0);
        } else {
            // Rotate logical 320x480 upright sprite -> physical 480x320 landscape via DisplayHw strips
            struct RotCtx { const uint16_t* src; };
            RotCtx rctx{ cbuf };
            auto rotCb = [](LGFX_Sprite& sp, int16_t stripY, int16_t stripH, void* p) {
                const uint16_t* src = static_cast<const RotCtx*>(p)->src;
                uint16_t* dst = static_cast<uint16_t*>(sp.getBuffer());
                for (int16_t r = 0; r < stripH; r++) {
                    const int16_t px = static_cast<int16_t>(stripY + r);
                    uint16_t* row = dst + r * kPhysW;
                    for (int16_t lx = 0; lx < kPhysW; lx++) {
                        const int16_t py = static_cast<int16_t>((kPhysW - 1) - lx);
                        // LGFX_Sprite 16-bit buffer already holds byte-swapped RGB565
                        row[lx] = src[static_cast<int32_t>(py) * kPhysH + px];
                    }
                }
            };
            FrameRenderTimings t{};
            g_displayHw.renderDirtyStrips(g_displayHw.allStripsMask(), rotCb, &rctx, t);
        }
    };

    int result = 0;
    for (;;) {
        const int16_t lw = localPortrait ? kPhysH : kPhysW;
        const int16_t lh = localPortrait ? kPhysW : kPhysH;

        if (redraw) {
            redraw = false;
            if (canvas.width() != lw || canvas.height() != lh) {
                canvas.deleteSprite();
                canvas.createSprite(lw, lh);
            }
            const uint32_t cardBg = uiBlendRgb(0x11171EUL, pal.panel, 116U);
            const uint32_t rowBg  = uiBlendRgb(0x161E27UL, pal.panel, 96U);
            canvas.fillScreen(pal.bg);

            // Header bar
            const int16_t hdrH = 38;
            canvas.fillRect(0, 0, lw, hdrH, uiBlendRgb(0x0B0F13UL, pal.panel, 132U));
            canvas.drawFastHLine(0, hdrH - 1, lw, pal.primary);
            canvas.setFont(&fonts::FreeSansBold9pt7b);
            canvas.setTextDatum(ML_DATUM);
            canvas.setTextColor(pal.primary);
            canvas.drawString(title ? title : "OVERLAY SETTINGS", 12, hdrH / 2);

            const int16_t padX = 10;
            const int16_t rowW = lw - 2 * padX;
            const int16_t rowH = localPortrait ? 48 : 38;
            const int16_t gapY = localPortrait ? 8  : 5;
            int16_t curY = hdrH + (localPortrait ? 12 : 6);

            auto drawRow = [&](const char* lbl, const char* val, uint32_t accent) {
                canvas.fillRoundRect(padX, curY, rowW, rowH, 6, rowBg);
                canvas.drawRoundRect(padX, curY, rowW, rowH, 6, uiBlendRgb(pal.line, accent, 80U));
                canvas.setFont(&fonts::FreeSans9pt7b);
                canvas.setTextDatum(ML_DATUM);
                canvas.setTextColor(pal.bright);
                canvas.drawString(lbl, padX + 10, curY + rowH / 2);
                canvas.setFont(&fonts::FreeSansBold9pt7b);
                canvas.setTextDatum(MR_DATUM);
                canvas.setTextColor(accent);
                canvas.drawString(val, padX + rowW - 10, curY + rowH / 2);
                curY += rowH + gapY;
            };

            char opBuf[24];
            snprintf(opBuf, sizeof(opBuf), "%u%%", static_cast<unsigned>(opacityPct()));
            drawRow("Opacity", opBuf, pal.primary);

            const char* layStr = (layoutNames && numLayouts > 0 && ioLayoutIdx >= 0 && ioLayoutIdx < numLayouts)
                                     ? layoutNames[ioLayoutIdx] : "Standard";
            drawRow("Controls", layStr, pal.primary);

            drawRow("Orientation", localPortrait ? "90 CCW Portrait" : "Landscape 480x320", pal.primary);

            char volBuf[32];
            if (gaudio::muted()) snprintf(volBuf, sizeof(volBuf), "MUTED (tap)");
            else                 snprintf(volBuf, sizeof(volBuf), "%u%% (tap)", static_cast<unsigned>(gaudio::volume()));
            drawRow("Audio Vol", volBuf, gaudio::muted() ? 0xE07040UL : pal.primary);

            if (extraActionLabel && extraActionLabel[0] != '\0') {
                canvas.fillRoundRect(padX, curY, rowW, rowH, 6, cardBg);
                canvas.drawRoundRect(padX, curY, rowW, rowH, 6, pal.primary);
                canvas.setFont(&fonts::FreeSansBold9pt7b);
                canvas.setTextDatum(MC_DATUM);
                canvas.setTextColor(pal.primary);
                canvas.drawString(extraActionLabel, padX + rowW / 2, curY + rowH / 2);
            }

            // Bottom [ RESUME ] and [ EXIT ] buttons
            const int16_t botH = localPortrait ? 48 : 40;
            const int16_t botY = lh - botH - 8;
            const int16_t btnW = (rowW - 10) / 2;

            canvas.fillRoundRect(padX, botY, btnW, botH, 6, pal.primary);
            canvas.setFont(&fonts::FreeSansBold9pt7b);
            canvas.setTextDatum(MC_DATUM);
            canvas.setTextColor(pal.onPrimary);
            canvas.drawString("RESUME", padX + btnW / 2, botY + botH / 2);

            const int16_t exX = padX + btnW + 10;
            canvas.fillRoundRect(exX, botY, btnW, botH, 6, 0x3A1216UL);
            canvas.drawRoundRect(exX, botY, btnW, botH, 6, 0xE04448UL);
            canvas.setTextColor(0xFF8888UL);
            canvas.drawString("EXIT", exX + btnW / 2, botY + botH / 2);

            flushModal();
        }

        lgfx::touch_point_t tp[1];
        const int n = sa::tft().getTouch(tp, 1);
        if (n > 0) {
            int16_t tx = tp[0].x, ty = tp[0].y;
            if (localPortrait) {
                int16_t px = ty;
                int16_t py = static_cast<int16_t>((kPhysW - 1) - tx);
                tx = px; ty = py;
            }
            if (!down) { down = true; downX = tx; downY = ty; }
        } else if (down) {
            down = false;
            const int16_t padX = 10;
            const int16_t rowW = lw - 2 * padX;
            const int16_t rowH = localPortrait ? 48 : 38;
            const int16_t gapY = localPortrait ? 8  : 5;
            const int16_t baseY = 38 + (localPortrait ? 12 : 6);
            const int16_t stepY = rowH + gapY;
            const int16_t botH  = localPortrait ? 48 : 40;
            const int16_t botY  = lh - botH - 8;
            const int16_t btnW  = (rowW - 10) / 2;

            if (sa::hit(downX, downY, padX, botY, btnW, botH)) {
                result = 0; // RESUME
                break;
            }
            if (sa::hit(downX, downY, padX + btnW + 10, botY, btnW, botH)) {
                result = -1; // EXIT TO GUNKDIAG
                break;
            }
            if (sa::hit(downX, downY, padX, baseY + 0 * stepY, rowW, rowH)) {
                static const uint8_t kOps[4] = { 25, 50, 75, 100 };
                uint8_t cur = opacityPct();
                int idx = 0;
                for (int i = 0; i < 4; i++) if (cur >= kOps[i]) idx = i;
                setOpacityPct(kOps[(idx + 1) & 3]);
                redraw = true;
            } else if (sa::hit(downX, downY, padX, baseY + 1 * stepY, rowW, rowH)) {
                if (numLayouts > 0) ioLayoutIdx = (ioLayoutIdx + 1) % numLayouts;
                redraw = true;
            } else if (sa::hit(downX, downY, padX, baseY + 2 * stepY, rowW, rowH)) {
                localPortrait = !localPortrait;
                ioPortraitCCW = localPortrait;
                redraw = true;
            } else if (sa::hit(downX, downY, padX, baseY + 3 * stepY, rowW, rowH)) {
                if (gaudio::muted()) {
                    gaudio::setMute(false);
                    gaudio::setVolume(25);
                } else {
                    const uint8_t v = gaudio::volume();
                    if (v >= 95) gaudio::setMute(true);
                    else         gaudio::setVolume(static_cast<uint8_t>(v + 25 > 100 ? 100 : v + 25));
                }
                redraw = true;
            } else if (extraActionLabel && extraActionLabel[0] != '\0' &&
                       sa::hit(downX, downY, padX, baseY + 4 * stepY, rowW, rowH)) {
                result = 1;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(12));
    }

    canvas.deleteSprite();
    if (result >= 0) {
        resume();
    }
    return result;
}

} // namespace ov
