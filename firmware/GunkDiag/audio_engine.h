/*
 * GunkDiag(TM) - Non-Blocking ES8311 Audio Synthesizer & Sound Theme Engine
 * Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5:
 *   - ES8311 @ 0x18 on shared I2C0 (SDA=GPIO7, SCL=GPIO8 via thread-safe boardHalI2c*)
 *   - I2S0: MCLK=GPIO13, SCLK=GPIO12, ASDOUT=GPIO11, LRCK=GPIO10, DSDIN=GPIO9
 *   - NS4150B PA: GPIO53 (active-HIGH during playback, driven LOW when idle)
 *
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_AUDIO_ENGINE_H_
#define GUNKDIAG_AUDIO_ENGINE_H_

#include <Arduino.h>
#include <stdint.h>

enum AudioSoundTheme : uint8_t {
    AUDIO_THEME_ORIG_TECH2    = 0,
    AUDIO_THEME_MATTE_SOFT    = 1, // Default
    AUDIO_THEME_CANDI_RELAY   = 2,
    AUDIO_THEME_NORDIC_GLASS  = 3,
    AUDIO_THEME_GUNK_TACTICAL = 4,
    AUDIO_THEME_COUNT         = 5
};

enum AudioAlertKind : uint8_t {
    AUDIO_ALERT_OK    = 0,
    AUDIO_ALERT_WARN  = 1,
    AUDIO_ALERT_ERROR = 2,
    AUDIO_ALERT_CHIME = 3
};

enum UiAudioEvent : uint8_t {
    UI_AUDIO_TAP     = 0,
    UI_AUDIO_BACK    = 1,
    UI_AUDIO_CONFIRM = 2,
    UI_AUDIO_TOGGLE  = 3,
    UI_AUDIO_STEP    = 4,
    UI_AUDIO_TOAST   = 5
};

struct AudioEngineSettings {
    bool            masterEnabled = true;  // ON / MUTE
    uint8_t         volumePct     = 80;    // 10..100
    bool            touchSounds   = true;  // ON / OFF (defaults ON)
    bool            vm68kAudio    = true;  // Gunk68K & CANdi Audio ON / OFF
    AudioSoundTheme theme         = AUDIO_THEME_MATTE_SOFT;
};

bool                audioEngineInit();
void                audioEngineShutdown();
bool                audioEngineHwReady();

AudioEngineSettings audioEngineGetSettings();
void                audioEngineSetMasterSound(bool enabled, bool preview = true);
void                audioEngineSetVolumePct(uint8_t pct10to100, bool preview = false);
void                audioEngineStepVolume(int8_t deltaPct, bool preview = true);
void                audioEngineSetTouchSounds(bool enabled, bool preview = true);
void                audioEngineSet68kCandiAudio(bool enabled, bool preview = false);
void                audioEngineSetTheme(AudioSoundTheme theme, bool preview = true);
void                audioEngineCycleTheme(int8_t dir = 1, bool preview = true);
const char*         audioEngineThemeName(AudioSoundTheme theme);
void                audioEnginePreviewCurrentTheme();

// UI touch & diagnostic alerts
void                audioEnginePlayTouch(bool holdComplete = false);
void                audioEnginePlayUiEvent(UiAudioEvent ev);
void                audioEnginePlayAlert(AudioAlertKind kind);

// Gunk68K VM & CANdi Emulator real-time audio hooks
void                audioEngineSet68kBeeper(bool active, uint16_t freqHz);
void                audioEnginePlay68kPostBeep();
void                audioEnginePlay68kKeyClick(uint8_t keyCode);
void                audioEnginePlay68kAlert(bool isError);
void                audioEnginePlayCandiRelay(bool energized = true);
void                audioEnginePlayCandiActivityTick(uint8_t busIdx = 0);

#endif // GUNKDIAG_AUDIO_ENGINE_H_
