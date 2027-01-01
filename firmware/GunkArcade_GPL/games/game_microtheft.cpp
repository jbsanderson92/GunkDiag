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
// games/game_microtheft.cpp - Micro Theft 3D (P4 Native HD 60 FPS) on GunkDiag
// -----------------------------------------------------------------------------
// Single-TU port wrapped in `namespace gunk_micro_theft`:
//   * Zero external Arduino_GFX dependency (inline RGB565 & 8bpp Canvas shim).
//   * Dynamically allocates framebuffers on entry and frees all buffers on exit.
//   * Persists settings, chosen ride, layout, and orientation in NVS `"mtheft"`.
//   * `screen::isRound = false` (`Shape::BIG`): Free-Roam 3D Island, 3D Chase,
//     and 2D Top-Down all render with unclipped corners, minimap, and HUD at:
//       - `480x320` Widescreen (Landscape)
//       - `320x320` Native Square + bottom `320x160` Touch Deck (`90° CCW Portrait`)
//   * +40% extended 3D building/traffic draw distance, 60 FPS (`16667 us`) pacing
//     with `0.5x` per-tick deltas, procedural `game_audio` SFX (coin/crash/siren),
//     and `game_overlay` (`⚙` Opacity, 3 Steering Layouts, Landscape/CCW Portrait, Exit).
// =============================================================================
#include "game_boot.h"

#if defined(CONFIG_IDF_TARGET_ESP32P4) && ICM_ENABLE_MICROTHEFT

#include <Arduino.h>
#include <Preferences.h>
#include <algorithm>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>

#include "../user_config.h"
#include "../shared_state.h"
#include "../display_hw.h"
#include "../boot_handoff.h"
#include "game_overlay.h"
#include "game_audio.h"

namespace gunk_micro_theft {

// ---- Procedural 22050 Hz Audio Synthesizer State (Coin / Crash / Police Siren) --------------
struct SfxSynth {
    // Coin / star pickup chime
    float    coinT     = 0.0f;
    float    coinDur   = 0.0f;
    float    coinPhase = 0.0f;
    uint8_t  coinKind  = 0;    // 0=coin, 1=star, 2=super-star

    // Crash noise + bass thud
    float    crashT    = 0.0f;
    float    crashDur  = 0.0f;
    float    crashAmp  = 0.0f;
    float    crashPh   = 0.0f;
    uint32_t lfsr      = 0xACE1u;
    uint32_t lastCrashMs = 0;

    // Police siren wail
    float    sirenHold = 0.0f;
    float    sirenAmp  = 0.0f;
    float    sirenLfo  = 0.0f;
    float    sirenPh   = 0.0f;
};

static SfxSynth s_sfx{};

void mtSfxCoin(bool isStar = false, bool isSuper = false) {
    s_sfx.coinT   = 0.001f;
    s_sfx.coinKind = isSuper ? 2 : (isStar ? 1 : 0);
    s_sfx.coinDur = isSuper ? 0.28f : (isStar ? 0.22f : 0.14f);
}

void mtSfxCrash(float strength = 1.0f) {
    const uint32_t now = millis();
    if (now - s_sfx.lastCrashMs < 120UL) return;
    s_sfx.lastCrashMs = now;
    s_sfx.crashT   = 0.001f;
    s_sfx.crashDur = 0.20f;
    s_sfx.crashAmp = constrain(strength, 0.35f, 1.0f);
}

void mtSfxSirenPing(float closeness) {
    s_sfx.sirenHold = 0.10f;
    const float target = constrain(closeness, 0.2f, 1.0f);
    if (target > s_sfx.sirenAmp) s_sfx.sirenAmp = target;
}

static void pumpProceduralAudio(float dt) {
    if (!gaudio::available()) return;
    constexpr int kRate = 22050;
    constexpr float kInvRate = 1.0f / 22050.0f;
    int nFrames = static_cast<int>(lroundf(dt * kRate));
    if (nFrames < 180) nFrames = 180;
    if (nFrames > 512) nFrames = 512;

    const bool active = (s_sfx.coinT > 0.0f) || (s_sfx.crashT > 0.0f) || (s_sfx.sirenAmp > 0.005f);
    int16_t pcm[512];
    if (!active) {
        memset(pcm, 0, static_cast<size_t>(nFrames) * sizeof(int16_t));
        gaudio::write(pcm, static_cast<size_t>(nFrames));
        return;
    }

    for (int i = 0; i < nFrames; i++) {
        float mix = 0.0f;

        // 1. Coin / Star Chime
        if (s_sfx.coinT > 0.0f) {
            float freq = 987.77f; // B5
            if (s_sfx.coinKind == 0) {
                if (s_sfx.coinT > 0.045f) freq = 1318.51f; // E6
            } else if (s_sfx.coinKind == 1) {
                freq = (s_sfx.coinT < 0.06f) ? 783.99f : (s_sfx.coinT < 0.12f ? 987.77f : 1318.51f);
            } else {
                freq = (s_sfx.coinT < 0.06f) ? 783.99f : (s_sfx.coinT < 0.12f ? 987.77f : (s_sfx.coinT < 0.18f ? 1318.51f : 1567.98f));
            }
            s_sfx.coinPhase += freq * kInvRate;
            if (s_sfx.coinPhase >= 1.0f) s_sfx.coinPhase -= 1.0f;
            const float env = max(0.0f, 1.0f - (s_sfx.coinT / s_sfx.coinDur));
            // Rich triangle-ish chime harmonic
            const float tri = 4.0f * fabsf(s_sfx.coinPhase - 0.5f) - 1.0f;
            mix += tri * env * 0.34f;
            s_sfx.coinT += kInvRate;
            if (s_sfx.coinT >= s_sfx.coinDur) s_sfx.coinT = 0.0f;
        }

        // 2. Crash Noise + Pitch-Drop Thump
        if (s_sfx.crashT > 0.0f) {
            const float p = s_sfx.crashT / s_sfx.crashDur;
            const float env = (1.0f - p) * (1.0f - p) * s_sfx.crashAmp;
            if ((i & 3) == 0) {
                uint32_t b = ((s_sfx.lfsr >> 0) ^ (s_sfx.lfsr >> 2) ^ (s_sfx.lfsr >> 3) ^ (s_sfx.lfsr >> 5)) & 1u;
                s_sfx.lfsr = (s_sfx.lfsr >> 1) | (b << 15);
            }
            const float noise = ((static_cast<int>(s_sfx.lfsr & 0xFFu) - 128) / 128.0f);
            const float thudFreq = 185.0f - 135.0f * p;
            s_sfx.crashPh += thudFreq * kInvRate;
            if (s_sfx.crashPh >= 1.0f) s_sfx.crashPh -= 1.0f;
            const float thud = (s_sfx.crashPh < 0.5f) ? 1.0f : -1.0f;
            mix += (noise * 0.55f + thud * 0.45f) * env * 0.52f;
            s_sfx.crashT += kInvRate;
            if (s_sfx.crashT >= s_sfx.crashDur) s_sfx.crashT = 0.0f;
        }

        // 3. Police Siren Wail
        if (s_sfx.sirenAmp > 0.005f) {
            s_sfx.sirenLfo += 2.4f * kInvRate;
            if (s_sfx.sirenLfo >= 1.0f) s_sfx.sirenLfo -= 1.0f;
            const float wail = 1.0f - 2.0f * fabsf(s_sfx.sirenLfo - 0.5f); // 0..1..0
            const float sFreq = 650.0f + 320.0f * wail;
            s_sfx.sirenPh += sFreq * kInvRate;
            if (s_sfx.sirenPh >= 1.0f) s_sfx.sirenPh -= 1.0f;
            const float wave = 4.0f * fabsf(s_sfx.sirenPh - 0.5f) - 1.0f;
            mix += wave * s_sfx.sirenAmp * 0.18f;
            if (s_sfx.sirenHold > 0.0f) {
                s_sfx.sirenHold -= kInvRate;
            } else {
                s_sfx.sirenAmp = max(0.0f, s_sfx.sirenAmp - 2.2f * kInvRate);
            }
        }

        int32_t sv = static_cast<int32_t>(mix * 28000.0f);
        if (sv > 32767) sv = 32767;
        else if (sv < -32768) sv = -32768;
        pcm[i] = static_cast<int16_t>(sv);
    }
    gaudio::write(pcm, static_cast<size_t>(nFrames));
}

// ---- Core Micro Theft Headers Wrapped Inside `namespace gunk_micro_theft` -------------------
#define MT_PSRAM_BSS __attribute__((section(".ext_ram.bss")))
#include "micro_theft/src/config.h"
#include "micro_theft/src/board.h"
#include "micro_theft/src/gfxutil.h"

static P4Rgb565Canvas s_rgbCanvas;
Arduino_GFX *gfx = &s_rgbCanvas;

#include "micro_theft/src/sprite.h"
#include "micro_theft/src/sprites.h"
#include "micro_theft/src/intro.h"
#include "micro_theft/src/game.h"
#include "micro_theft/src/loading.h"
#include "micro_theft/src/view3d.h"
#include "micro_theft/src/menu.h"
#include "micro_theft/src/mode.h"
#include "micro_theft/src/world/world.h"
#include "micro_theft/src/world/settings.h"

// ---- Dynamically Allocated Buffers & Game State ---------------------------------------------
static uint8_t*    s_worldFb8 = nullptr; // 480x320 8bpp Free-City framebuffer (allocated on entry)
static Preferences prefs;

static Mode        mode         = Mode::Menu;
static float       modeT        = 0.0f;
static bool        paused       = false;
static Mode        afterSiren   = Mode::Wanted;
static const Ride  FIRST_RIDE   = FREE_CITY;
static int         ride         = FIRST_RIDE;
static Mode        settingsFrom = Mode::Menu;
static bool        howCity      = true;
static bool        inCity       = false;
static const Sprite* onTop      = nullptr;

// ---- Overlay & 3 Steering Layouts -----------------------------------------------------------
enum SteerLayout : int {
    LAY_WHEEL  = 0, // 1: Analog Drag Wheel
    LAY_PEDALS = 1, // 2: Split Left-Right Pedals
    LAY_LANES  = 2  // 3: 3-Lane Tap
};
static const char* const kSteerLayoutNames[3] = {
    "1: Analog Drag Wheel",
    "2: Split L/R Pedals",
    "3: 3-Lane Tap"
};

static int     s_steerLayout = LAY_WHEEL;
static bool    s_portraitCCW = false;
static bool    s_exitGame    = false;
static uint8_t s_speedIdx    = 1U; // 0=1.0x, 1=1.25x (snappy default), 2=1.5x, 3=2.0x
static uint8_t s_mtCheats    = 0U; // bit0=No Arrest/God, bit1=Turbo Nitro, bit2=Freeze Police Radar

// Live visual state read by Core-0 overlay painter
static volatile float    s_visWheelNorm = 0.0f;  // -1..+1
static volatile bool     s_visWheelDown = false;
static volatile uint32_t s_visHeldMask  = 0;     // bit0=L, bit1=M/BRK, bit2=R, bit3=PAUSE

struct UiBox { int16_t x, y, w, h; };
struct SteerGeom {
    UiBox   gear, pauseBtn, brakeBtn;
    UiBox   pedalL, pedalR;
    UiBox   lane[3];
    int16_t wheelCx, wheelCy, wheelR;
};

static SteerGeom computeSteerGeom(int lay, bool portrait) {
    SteerGeom g{};
    const CtrlLayoutConfig& cc = ov::ctrlConfig();
    const int sc = static_cast<int>(cc.sizePct);
    if (!portrait) {
        // Landscape 480x320 Widescreen — Prominent Top-Left [GUNK / EXIT] pill!
        const int16_t topY = static_cast<int16_t>(constrain(TOP_CROP_PIXELS + 4 + cc.pillDy, 2, 120));
        g.gear     = { static_cast<int16_t>(constrain(6 + cc.pillDx, 4, 220)), topY, 108, 28 };
        g.pauseBtn = { static_cast<int16_t>(constrain(122 + cc.pillDx, 116, 360)), topY, 64, 28 };
        if (lay == LAY_WHEEL) {
            g.wheelR   = static_cast<int16_t>((56 * sc) / 100);
            g.wheelCx  = static_cast<int16_t>(constrain(86 + cc.dpadDx, g.wheelR + 4, 240));
            g.wheelCy  = static_cast<int16_t>(constrain(236 + cc.dpadDy, 120, 316 - g.wheelR));
            g.brakeBtn = { static_cast<int16_t>(constrain(386 + cc.actDx, 250, 396)),
                           static_cast<int16_t>(constrain(224 + cc.actDy, 120, 246)), 82, 72 };
        } else if (lay == LAY_PEDALS) {
            g.pedalL   = { 12,  214, 110, 92 };
            g.pedalR   = { 358, 214, 110, 92 };
            g.brakeBtn = { 196, 256, 88,  50 };
        } else {
            g.lane[0]  = { 10,  234, 144, 74 };
            g.lane[1]  = { 168, 234, 144, 74 };
            g.lane[2]  = { 326, 234, 144, 74 };
        }
    } else {
        // 90° CCW Portrait: top 320x320 square game view + bottom 320x160 touch steering deck
        g.pauseBtn = { 10,  326, 74,  28 };
        g.gear     = { 206, 326, 104, 28 };
        if (lay == LAY_WHEEL) {
            g.wheelCx  = 104; g.wheelCy = 414; g.wheelR = static_cast<int16_t>((54 * sc) / 100);
            g.brakeBtn = { 212, 376, 96, 84 };
        } else if (lay == LAY_PEDALS) {
            g.pedalL   = { 10,  364, 102, 104 };
            g.brakeBtn = { 120, 384, 80,  84  };
            g.pedalR   = { 208, 364, 102, 104 };
        } else {
            g.lane[0]  = { 8,   366, 98, 102 };
            g.lane[1]  = { 111, 366, 98, 102 };
            g.lane[2]  = { 214, 366, 98, 102 };
        }
    }
    return g;
}

static inline bool inBox(int16_t x, int16_t y, const UiBox& b, int16_t pad = 4) {
    return b.w > 0 && b.h > 0 && x >= (b.x - pad) && x < (b.x + b.w + pad) && y >= (b.y - pad) && y < (b.y + b.h + pad);
}

static bool isDrivingMode() {
    return (mode == Mode::Play && !paused) || (mode == Mode::City);
}

static void paintMicroTheftOverlay(LGFX_Sprite& g, int16_t lw, int16_t lh, void* ctx) {
    (void)ctx;
    g.fillScreen(static_cast<uint8_t>(ov::P_NONE));
    const SteerGeom gm = computeSteerGeom(s_steerLayout, s_portraitCCW);
    const uint32_t hm  = s_visHeldMask;

    if (s_portraitCCW) {
        // Dedicated 320x160 bottom steering deck beneath the 320x320 square viewport
        g.fillRect(0, 320, lw, lh - 320, static_cast<uint8_t>(ov::P_DECK_BG));
        g.drawFastHLine(0, 320, lw, static_cast<uint8_t>(ov::P_ACCENT));
    }

    auto drawPill = [&](const UiBox& b, const char* lbl, bool on, uint8_t fillIdle = ov::P_FILL, uint8_t lineIdle = ov::P_LINE) {
        if (b.w <= 0 || b.h <= 0) return;
        const int16_t r = (b.h < 34) ? (b.h / 2) : 10;
        g.fillRoundRect(b.x, b.y, b.w, b.h, r, static_cast<uint8_t>(on ? ov::P_FILL_ON : fillIdle));
        g.drawRoundRect(b.x, b.y, b.w, b.h, r, static_cast<uint8_t>(on ? ov::P_LINE_ON : lineIdle));
        if (b.h >= 54) g.setFont(&fonts::FreeSansBold9pt7b);
        else           g.setFont(&fonts::Font2);
        g.setTextDatum(MC_DATUM);
        g.setTextColor(static_cast<uint8_t>(ov::P_LABEL));
        g.drawString(lbl, b.x + b.w / 2, b.y + b.h / 2);
    };

    // Prominent "[GUNK / EXIT]" button (always visible on every screen!)
    g.fillRoundRect(gm.gear.x, gm.gear.y, gm.gear.w, gm.gear.h, gm.gear.h / 2, static_cast<uint8_t>(ov::P_GEAR));
    g.drawRoundRect(gm.gear.x, gm.gear.y, gm.gear.w, gm.gear.h, gm.gear.h / 2, static_cast<uint8_t>(ov::P_ACCENT));
    g.setFont(&fonts::Font2);
    g.setTextDatum(MC_DATUM);
    g.setTextColor(static_cast<uint8_t>(ov::P_LABEL));
    g.drawString("GUNK / EXIT", gm.gear.x + gm.gear.w / 2, gm.gear.y + gm.gear.h / 2);

    // Pause / Back pill
    if (isDrivingMode() || mode == Mode::CityMap || s_portraitCCW) {
        drawPill(gm.pauseBtn, (mode == Mode::CityMap) ? "BACK" : "PAUSE", (hm & (1u << 3)) != 0);
    }

    // Show steering controls during active driving (or always on the bottom deck in 90° CCW Portrait)
    if (!isDrivingMode() && !s_portraitCCW) return;

    if (s_steerLayout == LAY_WHEEL) {
        const int16_t cx = gm.wheelCx, cy = gm.wheelCy, r = gm.wheelR;
        g.fillCircle(cx, cy, r, static_cast<uint8_t>(ov::P_BASE));
        g.drawCircle(cx, cy, r, static_cast<uint8_t>(s_visWheelDown ? ov::P_LINE_ON : ov::P_LINE));
        g.drawCircle(cx, cy, r - 2, static_cast<uint8_t>(ov::P_LINE));
        g.drawCircle(cx, cy, 12, static_cast<uint8_t>(ov::P_LINE));
        const float ang = s_visWheelNorm * 1.15f; // +/- ~66 deg visual spoke rotation
        const int16_t dx = static_cast<int16_t>(cosf(ang) * (r - 6));
        const int16_t dy = static_cast<int16_t>(sinf(ang) * (r - 6));
        g.drawLine(cx - dx, cy - dy, cx + dx, cy + dy, static_cast<uint8_t>(ov::P_ARROW_ON));
        g.drawLine(cx, cy, cx - static_cast<int16_t>(sinf(ang) * (r - 8)),
                   cy + static_cast<int16_t>(cosf(ang) * (r - 8)), static_cast<uint8_t>(ov::P_ARROW));
        const int16_t kx = static_cast<int16_t>(cx + s_visWheelNorm * (r - 12));
        g.fillCircle(kx, cy - 10, 9, static_cast<uint8_t>(s_visWheelDown ? ov::P_ARROW_ON : ov::P_ARROW));
        drawPill(gm.brakeBtn, "BRAKE", (hm & (1u << 1)) != 0, ov::P_RED, ov::P_ACCENT);
    } else if (s_steerLayout == LAY_PEDALS) {
        drawPill(gm.pedalL,   "< LEFT",  (hm & (1u << 0)) != 0);
        drawPill(gm.brakeBtn, "BRAKE",   (hm & (1u << 1)) != 0, ov::P_RED, ov::P_ACCENT);
        drawPill(gm.pedalR,   "RIGHT >", (hm & (1u << 2)) != 0);
    } else {
        const bool isCity = (mode == Mode::City || (mode != Mode::Play && ride == FREE_CITY));
        drawPill(gm.lane[0], isCity ? "< TURN L" : "LANE 1", (hm & (1u << 0)) != 0);
        drawPill(gm.lane[1], isCity ? "CRUISE"   : "LANE 2", (hm & (1u << 1)) != 0);
        drawPill(gm.lane[2], isCity ? "TURN R >" : "LANE 3", (hm & (1u << 2)) != 0);
    }
}

static ov::Video makeViewportVideo(bool portrait) {
    if (!portrait) {
        return ov::Video{ 480, 320, 0, 0, 480, 320, 0x0000 };
    }
    return ov::Video{ 320, 320, 0, 0, 320, 320, 0x0821 };
}

static void applyViewportGeometry(bool portrait) {
    const int16_t vw = portrait ? 320 : 480;
    const int16_t vh = 320;
    screen::setSize(vw, vh);
    s_rgbCanvas.setDimensions(vw, vh);
    intro::layout();
    view3d::layout();
    world::setViewport(vw, vh);
}

// ---- Frame Presentation Helpers -------------------------------------------------------------
static void fullFrame() {
    inCity = false;
    onTop  = nullptr;
    s_rgbCanvas.setBuffer(ov::back(), static_cast<int16_t>(screen::w), static_cast<int16_t>(screen::h));
    gfx = &s_rgbCanvas;
}

static uint8_t* cityFrame() {
    inCity = true;
    onTop  = nullptr;
    return s_worldFb8;
}

static void presentCurrentFrame() {
    uint16_t* dst = ov::back();
    if (!dst) return;
    if (inCity && s_worldFb8) {
        uint16_t pal565[256];
        for (int i = 0; i < 256; i++) pal565[i] = C(world::rgb[i]);
        const int total = world::W * world::H;
        int idx = 0;
        for (; idx + 3 < total; idx += 4) {
            dst[idx]     = pal565[s_worldFb8[idx]];
            dst[idx + 1] = pal565[s_worldFb8[idx + 1]];
            dst[idx + 2] = pal565[s_worldFb8[idx + 2]];
            dst[idx + 3] = pal565[s_worldFb8[idx + 3]];
        }
        for (; idx < total; idx++) dst[idx] = pal565[s_worldFb8[idx]];

        if (onTop) {
            s_rgbCanvas.setBuffer(dst, static_cast<int16_t>(screen::w), static_cast<int16_t>(screen::h));
            const menu::Layout& L = menu::LAYOUTS[screen::shape()];
            gfx = &s_rgbCanvas;
            drawSprite(*onTop, static_cast<int16_t>(screen::cy + L.logoY), L.logoX);
        }
    }
    ov::submit(true);
}

// ---- Game Helper Functions (from staged game.ino) -------------------------------------------
static void beginCity() { world::init(); }
static void drawCity(bool hud) { world::render(cityFrame(), hud); }
static void updateCity(float dt, int clicks) { world::update(dt, clicks); }
static void cruiseCity(float dt) {
    world::byItself = true;
    world::update(dt);
}
static void startCity() {
    world::reset();
    world::byItself = false;
}
static void leaveCity() { world::reset(); }
static void openCityMap() { world::openMap(); }
static void drawCityMap(float dt, int clicks) {
    world::zoomMap(clicks, dt);
    world::renderMap(cityFrame());
}
static void wakeCity() { world::startSky(); }

static void drawStart(float dt) {
    if (world::stillStart) {
        fullFrame();
        intro::renderScene(dt);
        return;
    }
    cruiseCity(dt);
    world::sunsetSky();
    drawCity(false);
    onTop = menu::LAYOUTS[screen::shape()].logo;
}

static void drawGame(uint32_t ms, bool hud) {
    fullFrame();
    if (game::view3d) view3d::render(ms, hud);
    else              game::render(ms, hud);
}

static void pickRide(int r) {
    ride = r;
    game::setView3d(ride != ROAD_2D);
}

static void drawRide(float dt, uint32_t ms) {
    if (ride == FREE_CITY) {
        cruiseCity(dt);
        drawCity(false);
    } else {
        game::cruise(dt);
        drawGame(ms, false);
    }
}

static const Sprite& rideName() {
    if (ride == FREE_CITY) return SPR_FREE_CITY;
    return ride == ROAD_3D ? SPR_DRIVE_3D : SPR_DRIVE_2D;
}

static const Sprite& rideHint() {
    return SPR_TURN_CHANGE;
}

static void keepBool(const char* key, bool val) {
    if (!prefs.isKey(key) || prefs.getBool(key) != val) prefs.putBool(key, val);
}

static void keepRide() {
    keepBool("free", ride == FREE_CITY);
    if (ride != FREE_CITY) keepBool("view3d", ride == ROAD_3D);
}

static int keptRide() {
    if (prefs.getBool("free", WORLD_DEFAULT != 0)) return FREE_CITY;
    return prefs.getBool("view3d", VIEW_3D_DEFAULT != 0) ? ROAD_3D : ROAD_2D;
}

static void setMode(Mode m) {
    const bool wasDriving = isDrivingMode();
    mode  = m;
    modeT = 0.0f;
    paused = false;
    game::endChoice = 0;
    if (m == Mode::Intro) intro::reset();
    if (m == Mode::View || (m == Mode::Settings && settingsFrom == Mode::Menu)) wakeCity();
    if (m == Mode::HowTo) howCity = true;
    if (m == Mode::Loading) loading::next();
    if (m == Mode::Play || m == Mode::View || m == Mode::Settings) game::reset();
    if (wasDriving != isDrivingMode()) ov::requestOverlayRedraw();
}

static void startRide() {
    if (ride == FREE_CITY) startCity();
    setMode(ride == FREE_CITY ? Mode::City : Mode::Play);
}

static const Sprite* const ROAD_PAUSE[] = { &SPR_PAUSE_RESUME, &SPR_PAUSE_RESTART, &SPR_PAUSE_EXIT };
enum { ROAD_RESUME, ROAD_RESTART, ROAD_EXIT, ROAD_CHOICES };
static const Sprite* const CITY_PAUSE[] = { &SPR_PAUSE_RESUME, &SPR_PAUSE_MAP, &SPR_PAUSE_SETTINGS, &SPR_PAUSE_EXIT };
enum { CITY_RESUME, CITY_MAP, CITY_SETTINGS, CITY_EXIT, CITY_CHOICES };

static void openSettings(Mode from) {
    settingsFrom = from;
    if (from == Mode::Menu) menu::openSettings(world::SETTINGS);
    else                    menu::openSettings(world::PAUSE_SETTINGS);
    setMode(Mode::Settings);
}

static void loadSettings() {
    uint8_t stored[world::KEPT_COUNT]{};
    const size_t got = prefs.getBytes("city", stored, sizeof(stored));
    world::loadSettings(stored, static_cast<int>(got));
}

static void applySettings() {
    world::applySettings();
    uint8_t stored[world::KEPT_COUNT]{};
    world::storeSettings(stored);
    prefs.putBytes("city", stored, sizeof(stored));
}

static void drawSettings(float dt, uint32_t ms) {
    if (menu::lines[menu::setting].value != &city::place) {
        const bool waiting = (settingsFrom == Mode::CityPaused);
        if (!waiting) cruiseCity(dt);
        drawCity(waiting || world::showClock != 0);
    } else {
        fullFrame();
        game::cruise(dt);
        view3d::render(ms, false);
    }
    menu::renderSettings();
}

// ---- Multi-Touch Input & 3 Steering Layouts Processor ---------------------------------------
struct TouchInputOut {
    int   clicks      = 0;
    bool  press       = false;
    int   directLane  = -1;    // 0..2 when 3-Lane Tap or Analog Wheel selects a lane
    float analogSteer = 0.0f;  // -1..+1 continuous steering for Free City
    bool  analogOn    = false;
    bool  brakeHeld   = false;
    bool  openGear    = false;
};

static bool    s_wasTouching   = false;
static int16_t s_downX         = 0, s_downY = 0;
static int16_t s_lastX         = 0, s_lastY = 0;
static uint32_t s_downMs       = 0;
static int32_t s_maxMove2      = 0;
static int     s_dragStepsSent = 0;
static bool    s_downInWheel   = false;
static int16_t s_wheelAnchorX  = 0;
static uint32_t s_pedalRepeatMs = 0;

static void pollTouchControls(float dt, TouchInputOut& out) {
    out = {};
    ov::RawTouch pts[5];
    const uint8_t n = ov::readTouches(pts, 5);
    const SteerGeom gm = computeSteerGeom(s_steerLayout, s_portraitCCW);
    const uint32_t now = millis();
    const bool driving = isDrivingMode();

    uint32_t visMask = 0;
    float wheelNorm  = 0.0f;
    bool  wheelDown  = false;

    if (n > 0) {
        if (!s_wasTouching) {
            s_wasTouching   = true;
            s_downX         = s_lastX = pts[0].x;
            s_downY         = s_lastY = pts[0].y;
            s_downMs        = now;
            s_maxMove2      = 0;
            s_dragStepsSent = 0;
            s_pedalRepeatMs = now;
            s_downInWheel   = false;

            if (s_steerLayout == LAY_WHEEL && (driving || s_portraitCCW)) {
                const int dx = pts[0].x - gm.wheelCx;
                const int dy = pts[0].y - gm.wheelCy;
                if (dx * dx + dy * dy <= (gm.wheelR + 28) * (gm.wheelR + 28)) {
                    s_downInWheel  = true;
                    s_wheelAnchorX = pts[0].x;
                }
            }

            // Immediate edge response on driving pedals / 3-lane tap
            if (driving) {
                for (uint8_t i = 0; i < n; i++) {
                    const int16_t x = pts[i].x, y = pts[i].y;
                    if (inBox(x, y, gm.gear, 6) || inBox(x, y, gm.pauseBtn, 4)) continue;
                    if (s_steerLayout == LAY_PEDALS) {
                        if (inBox(x, y, gm.pedalL, 6)) out.clicks = -1;
                        else if (inBox(x, y, gm.pedalR, 6)) out.clicks = +1;
                    } else if (s_steerLayout == LAY_LANES) {
                        for (int l = 0; l < 3; l++) {
                            if (inBox(x, y, gm.lane[l], 4)) out.directLane = l;
                        }
                    }
                }
            }
        } else {
            const int dx = pts[0].x - s_downX;
            const int dy = pts[0].y - s_downY;
            const int32_t m2 = dx * dx + dy * dy;
            if (m2 > s_maxMove2) s_maxMove2 = m2;
            s_lastX = pts[0].x;
            s_lastY = pts[0].y;

            // Drag navigation in menus / map
            if (!driving && !inBox(s_downX, s_downY, gm.gear, 6)) {
                const int primaryDelta = (mode == Mode::View || mode == Mode::HowTo || mode == Mode::Caught || mode == Mode::Wanted)
                                             ? dx : dy;
                const int steps = primaryDelta / 34;
                if (steps != s_dragStepsSent) {
                    out.clicks += (steps - s_dragStepsSent);
                    s_dragStepsSent = steps;
                }
            }
        }

        // Continuous multi-touch evaluation for active steering + brake
        for (uint8_t i = 0; i < n; i++) {
            const int16_t x = pts[i].x, y = pts[i].y;
            if (inBox(x, y, gm.pauseBtn, 4)) { visMask |= (1u << 3); continue; }
            if (inBox(x, y, gm.gear, 6))     { continue; }

            if (s_steerLayout == LAY_WHEEL) {
                if (inBox(x, y, gm.brakeBtn, 6)) {
                    visMask |= (1u << 1);
                    out.brakeHeld = true;
                } else if (s_downInWheel || (abs(x - gm.wheelCx) <= gm.wheelR + 40 && abs(y - gm.wheelCy) <= gm.wheelR + 40)) {
                    wheelDown = true;
                    const float refX = s_downInWheel ? static_cast<float>(s_wheelAnchorX) : static_cast<float>(gm.wheelCx);
                    wheelNorm = constrain((x - refX) / static_cast<float>(gm.wheelR), -1.0f, 1.0f);
                    out.analogOn    = true;
                    out.analogSteer = wheelNorm;
                    if (driving && mode == Mode::Play) {
                        // Map wheel deflection cleanly across the 3 lanes
                        if (wheelNorm < -0.36f)      out.directLane = 0;
                        else if (wheelNorm >  0.36f) out.directLane = 2;
                        else                         out.directLane = 1;
                    }
                }
            } else if (s_steerLayout == LAY_PEDALS) {
                if (inBox(x, y, gm.pedalL, 6)) {
                    visMask |= (1u << 0);
                    out.analogOn    = true;
                    out.analogSteer = -0.82f;
                    if (driving && mode == Mode::Play && (now - s_pedalRepeatMs) >= 240UL) {
                        out.clicks = -1;
                        s_pedalRepeatMs = now;
                    }
                } else if (inBox(x, y, gm.pedalR, 6)) {
                    visMask |= (1u << 2);
                    out.analogOn    = true;
                    out.analogSteer = +0.82f;
                    if (driving && mode == Mode::Play && (now - s_pedalRepeatMs) >= 240UL) {
                        out.clicks = +1;
                        s_pedalRepeatMs = now;
                    }
                } else if (inBox(x, y, gm.brakeBtn, 6)) {
                    visMask |= (1u << 1);
                    out.brakeHeld = true;
                }
            } else {
                for (int l = 0; l < 3; l++) {
                    if (inBox(x, y, gm.lane[l], 4)) {
                        visMask |= (1u << l);
                        out.directLane = l;
                        if (l == 0)      { out.analogOn = true; out.analogSteer = -0.80f; }
                        else if (l == 2) { out.analogOn = true; out.analogSteer = +0.80f; }
                        else             { out.analogOn = true; out.analogSteer =  0.0f;  }
                    }
                }
            }
        }
    } else if (s_wasTouching) {
        s_wasTouching = false;
        const bool isTap = ((now - s_downMs) < 350UL) && (s_maxMove2 <= (22 * 22));
        if (isTap) {
            if (inBox(s_downX, s_downY, gm.gear, 8)) {
                out.openGear = true;
            } else if (inBox(s_downX, s_downY, gm.pauseBtn, 6)) {
                out.press = true;
            } else if (!driving) {
                // Direct hit-testing on in-game menus, view picker, settings, pause rows, and end buttons!
                const int cx = screen::cx, cy = screen::cy;
                if (s_portraitCCW && s_downY >= 320) {
                    // Bottom deck taps in menus act as Left / Confirm / Right
                    if (s_downX < 106)      out.clicks = -1;
                    else if (s_downX > 214) out.clicks = +1;
                    else                    out.press  = true;
                } else if (mode == Mode::Menu) {
                    const menu::Layout& L = menu::LAYOUTS[screen::shape()];
                    bool hitItem = false;
                    for (int i = 0; i < menu::COUNT; i++) {
                        const int iy = cy + L.listY + i * L.gap;
                        if (abs(s_downX - (cx + L.listX)) <= L.pillW / 2 + 12 && abs(s_downY - iy) <= L.pillH / 2 + 4) {
                            menu::selected = i;
                            out.press = true;
                            hitItem = true;
                            break;
                        }
                    }
                    if (!hitItem) out.press = true;
                } else if (mode == Mode::View) {
                    if (s_downY < 115 && s_downX < cx - 35)      out.clicks = -1;
                    else if (s_downY < 115 && s_downX > cx + 35) out.clicks = +1;
                    else                                         out.press  = true;
                } else if (mode == Mode::Settings) {
                    const menu::SettingsLayout& L = (menu::lineCount > menu::LONG) ? menu::LONG_LIST : menu::SETTINGS_LAYOUTS[screen::shape()];
                    for (int i = 0; i < menu::lineCount; i++) {
                        const int iy = screen::h - L.up - (menu::lineCount - 1 - i) * L.gap;
                        if (abs(s_downX - cx) <= L.pillW / 2 + 16 && abs(s_downY - iy) <= L.pillH / 2 + 3) {
                            menu::setting = i;
                            out.press = true;
                            break;
                        }
                    }
                } else if ((mode == Mode::Play && paused) || mode == Mode::CityPaused) {
                    const int count = (mode == Mode::CityPaused) ? CITY_CHOICES : ROAD_CHOICES;
                    const menu::PauseLayout& L = menu::PAUSES[screen::shape()];
                    const int bh = menu::PAUSE_H + count * menu::PAUSE_GAP;
                    const int y0 = cy - bh / 2;
                    for (int i = 0; i < count; i++) {
                        const int iy = y0 + L.firstY + i * menu::PAUSE_GAP;
                        if (abs(s_downY - iy) <= 13) {
                            menu::choice = i;
                            out.press = true;
                            break;
                        }
                    }
                } else if (mode == Mode::Caught || mode == Mode::Wanted) {
                    const game::EndLayout& L = game::ENDS[screen::shape()];
                    if (abs(s_downY - (cy + L.buttonY)) <= 24) {
                        game::endChoice = (s_downX < cx) ? 0 : 1;
                    }
                    out.press = true;
                } else {
                    out.press = true;
                }
            }
        }
    }

    (void)dt;
    if (visMask != s_visHeldMask || wheelDown != s_visWheelDown || fabsf(wheelNorm - s_visWheelNorm) > 0.03f) {
        s_visHeldMask  = visMask;
        s_visWheelDown = wheelDown;
        s_visWheelNorm = wheelNorm;
        ov::requestOverlayRedraw();
    }
}

static void saveControlPrefs() {
    prefs.putUChar("st_lay", static_cast<uint8_t>(s_steerLayout));
    prefs.putBool("port_ccw", s_portraitCCW);
    prefs.putUChar("spd_idx", s_speedIdx);
    prefs.putUChar("cheats",  s_mtCheats);
}

static bool mtSaveProgressCb(char* msgOut, size_t msgCap) {
    keepRide();
    applySettings();
    prefs.putUChar("place", static_cast<uint8_t>(city::place));
    saveControlPrefs();
    if (sa::sdReady()) {
        icm_game_io_lock();
        FILE* fp = ::fopen("/sdcard/GUNKYstuff/MICROTHEFT/state.bin", "wb");
        if (fp) {
            const uint8_t blob[8] = {
                0x4D, 0x54, 0x32, 0x33,
                static_cast<uint8_t>(ride),
                static_cast<uint8_t>(city::place),
                s_speedIdx,
                s_mtCheats
            };
            (void)::fwrite(blob, 1, sizeof(blob), fp);
            ::fclose(fp);
        }
        icm_game_io_unlock();
    }
    if (msgOut && msgCap) snprintf(msgOut, msgCap, "PROGRESS SAVED!");
    return true;
}

static void microTheftTask(void* arg) {
    (void)arg;
    if (esp_task_wdt_status(nullptr) == ESP_OK) {
        (void)esp_task_wdt_delete(nullptr);
    }

    // Dynamically allocate 480x320 8bpp Free-City framebuffer unconditionally in PSRAM
    constexpr size_t kWorldFbBytes = 480U * 320U;
    s_worldFb8 = static_cast<uint8_t*>(heap_caps_calloc(1, kWorldFbBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_worldFb8) {
        sa::fatalMessage("MICRO THEFT 3D", "Out of PSRAM allocating framebuffer");
    }
    world::fb = s_worldFb8;

    prefs.begin("mtheft", false);
    s_steerLayout = prefs.getUChar("st_lay", 0) % 3;
    s_portraitCCW = prefs.getBool("port_ccw", false);
    s_speedIdx    = prefs.getUChar("spd_idx", 1U) & 3U;
    s_mtCheats    = prefs.getUChar("cheats", 0U);

    // Allocate double RGB565 presentation framebuffers (2 x 307 KB) in PSRAM (preferInternal = false)
    ov::Layout dummyLay{};
    if (!ov::begin(dummyLay, makeViewportVideo(s_portraitCCW), false, s_portraitCCW, 480, 320)) {
        heap_caps_free(s_worldFb8);
        s_worldFb8 = nullptr;
        world::fb  = nullptr;
        prefs.end();
        sa::fatalMessage("MICRO THEFT 3D", "Display pipeline unavailable");
    }
    ov::setCustomPainter(paintMicroTheftOverlay, nullptr);
    (void)gaudio::begin(22050, false);

    const int16_t initVw = s_portraitCCW ? 320 : 480;
    screen::setSize(initVw, 320);
    s_rgbCanvas.setBuffer(ov::back(), initVw, 320);
    gfx = &s_rgbCanvas;

    city::place = min<int>(prefs.getUChar("place", PLACE_DEFAULT), city::PLACES - 1);
    loadSettings();
    intro::init();
    view3d::init();
    beginCity();
    applyViewportGeometry(s_portraitCCW);
    pickRide(keptRide());
    menu::reset();
    setMode(Mode::Menu);

    // Decoupled fixed-timestep simulation + Game Speed / Frame-Skip Multiplier (1.0x, 1.25x, 1.5x, 2.0x)
    static const float kSpeedMults[4] = { 1.00f, 1.25f, 1.50f, 2.00f };
    constexpr int64_t kFrameStepUs = 16667LL;
    constexpr float   kFixed60Dt   = 1.0f / 60.0f;
    int64_t nextFrameUs = esp_timer_get_time();
    int64_t lastFrameUs = nextFrameUs - kFrameStepUs;
    int64_t lastYieldUs = nextFrameUs;
    float   simAccumSec = 0.0f;

    s_exitGame = false;
    while (!s_exitGame) {
        const int64_t nowUs = esp_timer_get_time();
        float rawElapsed = static_cast<float>(nowUs - lastFrameUs) * 1e-6f;
        lastFrameUs = nowUs;
        if (rawElapsed <= 0.0f) rawElapsed = kFixed60Dt;
        if (rawElapsed > 0.12f) rawElapsed = 0.12f; // cap stall burst to ~7 ticks

        const float speedMult = kSpeedMults[s_speedIdx & 3U];
        simAccumSec += rawElapsed * speedMult;
        int simSteps = static_cast<int>(simAccumSec / kFixed60Dt);
        if (simSteps < 1) simSteps = 1;
        else {
            simAccumSec -= static_cast<float>(simSteps) * kFixed60Dt;
            if (simSteps > 5) { simSteps = 5; simAccumSec = 0.0f; }
        }
        const float dt = static_cast<float>(simSteps) * kFixed60Dt;
        const float tickScale30 = dt * 30.0f;
        modeT += dt;

        TouchInputOut tin{};
        pollTouchControls(dt, tin);

        if (tin.openGear) {
            ov::GunkSettingsDesc desc{};
            desc.gameTitle     = "GUNK SETTINGS - GUNK CITY 3D";
            desc.saveLabel     = "SAVE PROGRESS";
            desc.onSave        = mtSaveProgressCb;
            desc.extraLabel    = isDrivingMode() ? "PAUSE GAME" : "MAIN MENU";
            desc.cheatCount    = 3U;
            desc.cheatNames[0] = "No Arrest / Invincible";
            desc.cheatNames[1] = "Turbo Nitro Boost";
            desc.cheatNames[2] = "Steering Layout Cycle";
            desc.cheatMask     = static_cast<uint8_t>(s_mtCheats & 0x03U);
            desc.hasSpeedMult  = true;
            desc.speedIdx      = s_speedIdx;
            desc.allowPortrait = true;
            desc.portraitCCW   = s_portraitCCW;

            const int act = ov::gunkSettingsModal(desc);
            if (desc.cheatMask & 0x04U) {
                s_steerLayout = (s_steerLayout + 1) % 3;
                desc.cheatMask &= ~0x04U;
            }
            s_mtCheats  = desc.cheatMask;
            s_speedIdx  = desc.speedIdx & 3U;
            const bool orientChanged = (desc.portraitCCW != s_portraitCCW);
            s_portraitCCW = desc.portraitCCW;
            saveControlPrefs();
            if (act < 0) {
                s_exitGame = true;
                break;
            }
            if (orientChanged) {
                applyViewportGeometry(s_portraitCCW);
                ov::setVideoAndOrientation(makeViewportVideo(s_portraitCCW), s_portraitCCW);
            }
            ov::requestOverlayRedraw();
            if (act == 1) {
                if (mode == Mode::Play && !paused) {
                    paused = true;
                    menu::choice = ROAD_RESUME;
                    ov::requestOverlayRedraw();
                } else if (mode == Mode::City) {
                    menu::choice = CITY_RESUME;
                    setMode(Mode::CityPaused);
                } else if (mode != Mode::Menu) {
                    menu::reset();
                    setMode(Mode::Menu);
                }
            }
            nextFrameUs = esp_timer_get_time();
            lastFrameUs = nextFrameUs - kFrameStepUs;
            simAccumSec = 0.0f;
            continue;
        }

        int clicks = tin.clicks;
        const bool press = tin.press;
        const uint32_t ms = millis();

        switch (mode) {
            case Mode::Intro:
                fullFrame();
                intro::render(dt);
                if (press) { menu::reset(); setMode(Mode::Menu); }
                break;

            case Mode::Menu:
                drawStart(dt);
                menu::render(-1, !inCity);
                switch (menu::update(clicks, press)) {
                    case menu::START:         setMode(Mode::View); break;
                    case menu::SHOW_HOW_TO:   setMode(Mode::HowTo); break;
                    case menu::SHOW_SETTINGS: openSettings(Mode::Menu); break;
                    default: break;
                }
                break;

            case Mode::HowTo:
                fullFrame();
                if (clicks % 2 != 0) howCity = !howCity;
                menu::renderHowTo(howCity);
                if (press) setMode(Mode::Menu);
                break;

            case Mode::Settings: {
                const menu::Change change = menu::updateSettings(clicks, press);
                if (change == menu::DONE) { setMode(settingsFrom); break; }
                if (change == menu::CHANGED) {
                    applySettings();
                    prefs.putUChar("place", city::place);
                    view3d::layout();
                }
                drawSettings(dt, ms);
                break;
            }

            case Mode::View:
                if (clicks != 0) {
                    pickRide(FIRST_RIDE + wrapIndex(ride - FIRST_RIDE + clicks, RIDES - FIRST_RIDE));
                }
                drawRide(dt, ms);
                menu::renderView(rideName(), rideHint(), modeT);
                if (press) {
                    keepRide();
                    setMode(Mode::Loading);
                }
                break;

            case Mode::Loading:
                fullFrame();
                loading::render(modeT);
                if (press || modeT > LOADING_SECONDS) startRide();
                break;

            case Mode::Play:
                if (paused) {
                    menu::choice = wrapIndex(menu::choice + clicks, ROAD_CHOICES);
                    if (press && menu::choice == ROAD_EXIT) { menu::reset(); setMode(Mode::Menu); break; }
                    if (press && menu::choice == ROAD_RESTART) { setMode(Mode::Play); break; }
                    if (press) { paused = false; ov::requestOverlayRedraw(); }
                    if (paused) {
                        drawGame(ms, true);
                        menu::renderPause(ROAD_PAUSE, ROAD_CHOICES);
                        break;
                    }
                    clicks = 0;
                } else if (press) {
                    paused = true;
                    menu::choice = ROAD_RESUME;
                    ov::requestOverlayRedraw();
                    drawGame(ms, true);
                    menu::renderPause(ROAD_PAUSE, ROAD_CHOICES);
                    break;
                }
                if (tin.directLane >= 0) {
                    clicks = tin.directLane - game::lane;
                }
                {
                    const float stepDt = dt / static_cast<float>(simSteps);
                    int stepRes = 0;
                    for (int s = 0; s < simSteps; ++s) {
                        stepRes = game::update(stepDt, (s == 0) ? clicks : 0);
                        if ((s_mtCheats & 0x01U) && stepRes == game::CAUGHT) {
                            stepRes = 0;
                        }
                        if (stepRes != 0) break;
                    }
                    switch (stepRes) {
                        case game::CAUGHT: afterSiren = Mode::Caught; setMode(Mode::Siren); break;
                        case game::WANTED: afterSiren = Mode::Wanted; setMode(Mode::Siren); break;
                        default: break;
                    }
                }
                drawGame(ms, true);
                break;

            case Mode::Siren:
                mtSfxSirenPing(1.0f);
                drawGame(ms, true);
                game::drawSirenRing(ms);
                if (modeT > (afterSiren == Mode::Caught ? CAUGHT_SECONDS : SIREN_SECONDS)) setMode(afterSiren);
                break;

            case Mode::Caught:
            case Mode::Wanted:
                fullFrame();
                game::endChoice = wrapIndex(game::endChoice + clicks, 2);
                if (mode == Mode::Caught) game::renderCaught(modeT);
                else                      game::renderWanted(modeT);
                if (press && modeT > 0.45f) {
                    if (game::endChoice == 0) setMode(Mode::Play);
                    else { menu::reset(); setMode(Mode::Menu); }
                }
                break;

            case Mode::City:
                if (press) {
                    menu::choice = CITY_RESUME;
                    setMode(Mode::CityPaused);
                    clicks = 0;
                    drawCity(true);
                    menu::renderPause(CITY_PAUSE, CITY_CHOICES);
                    break;
                }
                // Apply smooth 0.5x per-tick scaled continuous steering & brake in Free City
                if (tin.analogOn) {
                    const float targetTurn = tin.analogSteer * 1.45f;
                    world::toTurn = constrain(world::toTurn + (targetTurn - world::toTurn) * (0.28f * tickScale30), -3.6f, 3.6f);
                }
                {
                    const float stepDt = dt / static_cast<float>(simSteps);
                    for (int s = 0; s < simSteps; ++s) {
                        if (s_mtCheats & 0x01U) world::caughtFor = 0.0f;
                        if ((s_mtCheats & 0x02U) && !tin.brakeHeld && world::me.v > 0.05f && world::me.v < 1.35f) {
                            world::me.v = min(1.35f, world::me.v + 0.9f * stepDt);
                        }
                        updateCity(stepDt, 0);
                    }
                }
                if (tin.brakeHeld && world::caughtFor <= 0.0f) {
                    world::braking = true;
                    world::me.v = max(-0.20f, world::me.v - 2.2f * dt);
                }
                drawCity(true);
                break;

            case Mode::CityPaused:
                menu::choice = wrapIndex(menu::choice + clicks, CITY_CHOICES);
                drawCity(true);
                menu::renderPause(CITY_PAUSE, CITY_CHOICES);
                if (!press) break;
                switch (menu::choice) {
                    case CITY_RESUME:   setMode(Mode::City); break;
                    case CITY_MAP:      openCityMap(); setMode(Mode::CityMap); break;
                    case CITY_SETTINGS: openSettings(Mode::CityPaused); break;
                    case CITY_EXIT:     leaveCity(); menu::reset(); setMode(Mode::Menu); break;
                }
                break;

            case Mode::CityMap:
                drawCityMap(dt, clicks);
                if (press) setMode(Mode::CityPaused);
                break;
        }

        pumpProceduralAudio(dt);
        presentCurrentFrame();

        // 60 FPS (16667 us) frame pacing with guaranteed periodic IDLE1 yield
        nextFrameUs += kFrameStepUs;
        int64_t nowWaitUs = esp_timer_get_time();
        int64_t remUs = nextFrameUs - nowWaitUs;
        if (remUs > 2000LL) {
            const TickType_t ticks = pdMS_TO_TICKS(static_cast<uint32_t>((remUs - 800LL) / 1000LL));
            vTaskDelay(ticks > 0 ? ticks : 1);
            lastYieldUs = esp_timer_get_time();
        } else if ((nowWaitUs - lastYieldUs) >= 40000LL) {
            vTaskDelay(1);
            lastYieldUs = esp_timer_get_time();
        }
        while ((nextFrameUs - esp_timer_get_time()) > 0LL) {}
        if ((esp_timer_get_time() - nextFrameUs) > kFrameStepUs * 2LL) {
            nextFrameUs = esp_timer_get_time();
        }
    }

    // Cleanly free all dynamically allocated resources & close NVS before returning to GunkDiag
    prefs.end();
    gaudio::end();
    ov::end();
    if (s_worldFb8) {
        heap_caps_free(s_worldFb8);
        s_worldFb8 = nullptr;
        world::fb  = nullptr;
    }
    sa::exitToIcm67();
}

} // namespace gunk_micro_theft

void gameMicroTheftRun() {
    sa::initHardware(true, "/sdcard", 16);
    // Dedicated 32 KB internal-SRAM stack (allowPsramStack = false so NVS flash writes never assert)
    sa::runInTask(gunk_micro_theft::microTheftTask, "SA_MTheft", 32768, nullptr, false);
}

#else

void gameMicroTheftRun() {
    sa::initHardware(false);
    sa::exitToIcm67();
}

#endif // CONFIG_IDF_TARGET_ESP32P4 && ICM_ENABLE_MICROTHEFT
