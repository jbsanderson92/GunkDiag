/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#pragma once
// =============================================================================
// ctrl_layout_cfg.h - Shared Visual On-Screen Controller Customizer (NVS gd_ctrl)
// -----------------------------------------------------------------------------
// Shared across THEME -> Controller Layout (full-screen live interactive editor)
//   * Transparency / Opacity: 15% .. 100%
//   * Button Size Scale:      70% .. 140%
//   * Layout Presets:         Standard, Ergonomic Arc, Compact Low, Wide Split
//   * Drag-to-Move Clusters:  D-Pad, Primary A/B, Secondary X1..X3, Top Pills
// =============================================================================

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <stdint.h>

struct UiThemePalette;

enum CtrlLayoutPreset : uint8_t {
    CTRL_PRESET_STANDARD      = 0,
    CTRL_PRESET_ERGONOMIC_ARC = 1,
    CTRL_PRESET_COMPACT_LOW   = 2,
    CTRL_PRESET_WIDE_SPLIT    = 3,
    CTRL_PRESET_COUNT         = 4
};

struct CtrlLayoutConfig {
    uint8_t opacityPct = 75U;  // 15..100
    uint8_t sizePct    = 100U; // 70..140
    uint8_t preset     = CTRL_PRESET_STANDARD;
    uint8_t reserved   = 0U;
    int16_t dpadDx     = 0;
    int16_t dpadDy     = 0;
    int16_t actDx      = 0;
    int16_t actDy      = 0;
    int16_t auxDx      = 0;
    int16_t auxDy      = 0;
    int16_t pillDx     = 0;
    int16_t pillDy     = 0;
};

struct CtrlComputedGeom {
    int16_t padCx, padCy, padR;
    int16_t aCx, aCy, bCx, bCy, abR;
    int16_t xCx[3], xCy[3], xR;
    int16_t barY, barH, pillW;
    int16_t menuX;
    int16_t pillX[3];
};

void        ctrlLayoutSetDefaults(CtrlLayoutConfig& cfg);
void        ctrlLayoutSanitize(CtrlLayoutConfig& cfg);
void        ctrlLayoutLoad(CtrlLayoutConfig& out);
void        ctrlLayoutSave(const CtrlLayoutConfig& cfg);
void        ctrlLayoutApplyPreset(CtrlLayoutConfig& cfg, uint8_t preset);
const char* ctrlLayoutPresetName(uint8_t preset);

void        ctrlLayoutComputeGeom(const CtrlLayoutConfig& cfg,
                                  CtrlComputedGeom& out,
                                  int16_t logW = 480,
                                  int16_t logH = 320);

// ---- Full-Screen Live Visual Editor for THEME -> Controller Layout ----------
void        ctrlLayoutEditorEnter();
const CtrlLayoutConfig& ctrlLayoutEditorLiveCfg();
void        ctrlLayoutEditorDrawStrip(LGFX_Sprite& sp,
                                      int16_t stripY,
                                      int16_t stripH,
                                      const UiThemePalette& pal);
// Handles touch down / drag / release in 480x320 coordinates.
// Sets outExitRequested = true when user taps [< DONE]; returns true if dirty.
bool        ctrlLayoutEditorHandleTouch(int16_t x,
                                        int16_t y,
                                        bool isDown,
                                        bool isEdgeDown,
                                        bool isEdgeUp,
                                        bool& outExitRequested);
// Button-mode support (cycle preset / opacity / size / reset / exit)
bool        ctrlLayoutEditorHandleKeyStep(int8_t dir, bool activate, bool& outExitRequested);
