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
#include <stdint.h>
enum UiAudioEventId : uint8_t {
    UI_AUDIO_TAP     = 0,
    UI_AUDIO_CONFIRM = 1,
    UI_AUDIO_BACK    = 2,
    UI_AUDIO_STEP    = 3,
    UI_AUDIO_WARN    = 4,
    UI_AUDIO_ERROR   = 5
};
inline void audioEnginePlayUiEvent(UiAudioEventId) {}
