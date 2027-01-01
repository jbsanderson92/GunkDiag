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
// games/game_overlay.h - Unified transparent touch controller + dual-core DMA presenter
// -----------------------------------------------------------------------------
//  * Orientation: DisplayHw always drives physical landscape 480x320 DMA strips.
//    Standard Landscape mode presents logical 480x320; 90° CCW Portrait mode
//    rotates logical 320x480 (top game viewport + bottom touch deck) into the
//    480x320 DMA strips on core 0 and maps touch coordinates automatically.
//  * Presenter: the game (core 1) renders its native RGB565 frame into back();
//    submit() swaps it to the front buffer. Core 0 scales/rotates into DisplayHw
//    ping-pong DMA strips and alpha-blends the 8-bit controller overlay with
//    configurable opacity (25% / 50% / 75% / 100%).
// =============================================================================
#ifndef S3_MASTER_GAMES_GAME_OVERLAY_H
#define S3_MASTER_GAMES_GAME_OVERLAY_H

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include "../ctrl_layout_cfg.h"

namespace ov {

enum Btn : uint8_t {
    B_UP = 0, B_DOWN, B_LEFT, B_RIGHT,   // 8-way D-pad (diagonals = two bits)
    B_A, B_B,                            // primary circles
    B_X1, B_X2, B_X3,                    // compact secondary circles (game specific)
    B_P1, B_P2, B_P3,                    // top-right pills (P1 = rightmost)
    B_MENU,                              // top-left pill
    B_COUNT
};

inline uint32_t btnMask(Btn b) { return 1UL << static_cast<uint8_t>(b); }

// 8-bit paint codes for custom overlay painters (alpha-blended on core 0)
enum Paint : uint8_t {
    P_NONE = 0,
    P_BASE = 1,       // subtle translucent base disc/zone
    P_FILL = 2,       // idle button fill
    P_FILL_ON = 3,    // pressed cyan/accent button fill
    P_LINE = 4,       // idle outline
    P_LINE_ON = 5,    // pressed bright outline
    P_LABEL = 6,      // crisp white text label
    P_ARROW = 7,      // idle arrow / icon
    P_ARROW_ON = 8,   // active arrow / thumb dot
    P_DECK_BG = 9,    // dark matte deck card fill
    P_ACCENT = 10,    // amber/pink highlight outline
    P_RED = 11,       // fire / danger red highlight
    P_GEAR = 12,      // gear pill (minimum visibility floor even at 25% opacity)
    P_COUNT
};

struct Layout {
    const char* a;          // label of A (nullptr = hidden)
    const char* b;
    const char* x[3];       // secondary circles X1..X3
    const char* pill[3];    // top-right pills P1..P3
};

struct Video {
    int16_t  srcW, srcH;    // native game frame
    int16_t  dstX, dstY;    // placement inside logical screen (480x320 or 320x480 CCW Portrait)
    int16_t  dstW, dstH;    // scaled size (nearest-neighbour LUT)
    uint16_t bg565;         // border / deck background colour (native RGB565)
};

struct RawTouch {
    int16_t x;              // logical X (0..479 Landscape, 0..319 90° CCW Portrait)
    int16_t y;              // logical Y (0..319 Landscape, 0..479 90° CCW Portrait)
    uint8_t id;             // hardware touch track ID (0..4)
};

using CustomPaintFn = void (*)(LGFX_Sprite& ovl, int16_t logW, int16_t logH, void* ctx);

// Starts the core-0 presenter. preferInternal: put the two frame buffers in internal SRAM
// when enough remains (fast scaling reads), otherwise OPI PSRAM.
bool      begin(const Layout& layout, const Video& video, bool preferInternal,
                bool portraitCCW = false, int16_t maxSrcW = 0, int16_t maxSrcH = 0);
uint16_t* back();                 // native RGB565 frame the game renders into (srcW * srcH)
bool      canSubmit();            // true when the front buffer is free (non-blocking frame skip)
void      submit(bool wait);      // publish back() as the next front frame
uint32_t  held();                 // bitmask of held controls (ov::btnMask(B_x))
bool      takeMenuTap();          // MENU press edge (cleared on read)
void      pause();                // stop presenting (game draws a menu with sa:: helpers)
void      resume();               // restart presenting with a full redraw
void      end();                  // stop the presenter task and free buffers
uint32_t  presentedFps();
// Unified in-game menu: pauses, sa::pickFromList(title, items, n, "RESUME"), resumes unless
// keepPaused. Returns the selected index or -1 for RESUME.
int       menu(const char* title, const char* const* items, int n, bool keepPaused = false);

// ---- Extended capabilities (90° CCW Portrait, Opacity, Custom Touch/Overlay, Gear Modal) ----
bool      setVideoAndOrientation(const Video& video, bool portraitCCW);
bool      isPortraitCCW();
int16_t   logicalW();
int16_t   logicalH();

void      setOpacityPct(uint8_t pct);   // 15..100 (persisted in NVS "gd_ctrl")
uint8_t   opacityPct();
const CtrlLayoutConfig& ctrlConfig();
void      reloadCtrlConfig();

void      setCustomPainter(CustomPaintFn fn, void* ctx);
void      requestOverlayRedraw();

// Thread-safe snapshot of active multi-touch points in current logical space (Landscape or 90° CCW Portrait)
uint8_t   readTouches(RawTouch* out, uint8_t maxPts);

// ---- Unified Modern GUNK SETTINGS In-Game Overlay (v2.3) ------------------------------------
//   * Smooth modern Gunk UI theme (rounded dark matte cards, emerald/cyan pills, smooth slider)
//   * Save Game / Save State callback + optional Secondary Action button
//   * Toggleable Non-Hex Built-In Cheats (up to 4 switches)
//   * Synced Global Master Volume Slider (0..100% -> NVS "gd_sys" :: "sys_audio_vol")
//   * Optional Game Speed Multiplier pills (1.0x / 1.25x / 1.5x / 2.0x) or Control Layout / Orientation
//   * Confirmed Exit ("Save & Exit to GunkDiag?") that auto-saves progress & fades out cleanly!
// Return codes:
//   0 = Resume game
//   1 = Secondary action button tapped (e.g. Load Save / ROM List / Game Menu)
//  -1 = Confirmed Save & Exit to GunkDiag (already saved & faded out; caller exits immediately)
struct GunkSettingsDesc {
    const char*        gameTitle        = "GUNK SETTINGS";
    const char*        saveLabel        = "SAVE GAME";
    bool             (*onSave)(char* msgOut, size_t msgCap) = nullptr;
    const char*        extraLabel       = nullptr;

    uint8_t            cheatCount       = 0U;
    const char*        cheatNames[4]    = { nullptr, nullptr, nullptr, nullptr };
    uint8_t            cheatMask        = 0U; // inout bitmask (bit0..bit3)

    bool               hasSpeedMult     = false;
    uint8_t            speedIdx         = 0U; // inout 0=1.0x, 1=1.25x, 2=1.5x, 3=2.0x

    const char* const* layoutNames      = nullptr;
    int                numLayouts       = 0;
    int                layoutIdx        = 0;  // inout
    bool               allowPortrait    = false;
    bool               portraitCCW      = false; // inout
};

int       gunkSettingsModal(GunkSettingsDesc& desc);
void      playExitFadeOutTransition();

// Upright in-game Gear ("⚙") modal that works in BOTH Landscape (480x320) and 90° CCW Portrait (320x480)!
int       gearModal(const char* title, const char* const* layoutNames, int numLayouts,
                    int& ioLayoutIdx, bool& ioPortraitCCW, const char* extraActionLabel = nullptr);

} // namespace ov

#endif // S3_MASTER_GAMES_GAME_OVERLAY_H
