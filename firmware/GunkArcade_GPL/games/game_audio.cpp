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
// games/game_audio.cpp - Shared standalone ES8311 + I2S0 audio driver (v2.3)
// -----------------------------------------------------------------------------
// Synced with global NVS Master Volume ("gd_sys" :: "sys_audio_vol", 0..100%)
// across GunkDiag main menu and all standalone apps & games!
// =============================================================================
#include "game_audio.h"

#include <Preferences.h>

#include "game_boot.h"

#if ICM_AUDIO_ENABLED
#include <driver/i2s_std.h>
#include <driver/gpio.h>
#endif

namespace gaudio {
namespace {

uint8_t s_volume   = 80;
bool    s_muted    = false;
bool    s_loaded   = false;
bool    s_running  = false;
bool    s_stereo   = true;

#if ICM_AUDIO_ENABLED
i2s_chan_handle_t s_tx = nullptr;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
uint8_t volumeToEs8311Reg32(uint8_t volPct, bool muted) {
    if (muted || volPct == 0U) return 0U;
    const uint32_t clamped = (volPct > 100U) ? 100U : volPct;
    const uint32_t reg     = 130UL + (clamped * 86UL) / 100UL; // 130..216 (~0xBF = 0 dB)
    return static_cast<uint8_t>(reg > 224UL ? 224UL : reg);
}

void syncP4Es8311VolumeHw() {
    if (!s_running) return;
    (void)boardHalI2cWriteReg8(ws_p4_35::kEs8311Addr, 0x31, (s_muted || s_volume == 0U) ? 0x40 : 0x00);
    (void)boardHalI2cWriteReg8(ws_p4_35::kEs8311Addr, 0x32, volumeToEs8311Reg32(s_volume, s_muted));
}

bool initP4Es8311ForGame(uint8_t volPct, bool muted) {
    if (!boardHalI2cProbe7(ws_p4_35::kEs8311Addr)) return false;
    auto wr = [](uint8_t r, uint8_t v) { return boardHalI2cWriteReg8(ws_p4_35::kEs8311Addr, r, v); };
    auto rd = [](uint8_t r, uint8_t& v) { return boardHalI2cReadReg8(ws_p4_35::kEs8311Addr, r, &v, 1U); };

    // 1. Soft reset & power-on CSM (keep bit7 0x80 = CSM_ON active!)
    if (!wr(0x00, 0x1F)) return false;
    delay(20);
    if (!wr(0x00, 0x00)) return false;
    if (!wr(0x00, 0x80)) return false;

    // 2. Clock config for MCLK = 256 * Fs (bclk_div=4, osr=0x10, lrck=0x00FF)
    (void)wr(0x01, 0x3F);
    uint8_t r02 = 0U;
    (void)rd(0x02, r02);
    (void)wr(0x02, static_cast<uint8_t>(r02 & 0x07U));
    (void)wr(0x03, 0x10);
    (void)wr(0x04, 0x10);
    (void)wr(0x05, 0x00);
    (void)wr(0x06, 0x03);
    uint8_t r07 = 0U;
    (void)rd(0x07, r07);
    (void)wr(0x07, static_cast<uint8_t>(r07 & 0xC0U));
    (void)wr(0x08, 0xFF);

    // 3. Slave I2S 16-bit Philips format — CRITICAL: keep bit7 (0x80 CSM_ON) SET!
    uint8_t r00 = 0x80U;
    (void)rd(0x00, r00);
    (void)wr(0x00, static_cast<uint8_t>((r00 | 0x80U) & 0xBFU));
    (void)wr(0x09, 0x0C);
    (void)wr(0x0A, 0x0C);

    // 4. Power up analog + DAC + HP driver, enable soft ramp & cancel DC offset
    (void)wr(0x0D, 0x01);
    (void)wr(0x0E, 0x02);
    (void)wr(0x12, 0x00);
    (void)wr(0x13, 0x10);
    (void)wr(0x1C, 0x6A);
    (void)wr(0x37, 0x28);
    (void)wr(0x17, 0x00);
    (void)wr(0x14, 0x00);

    // 5. Unmute DAC & apply persisted volume
    (void)wr(0x31, (muted || volPct == 0U) ? 0x40 : 0x00);
    (void)wr(0x32, volumeToEs8311Reg32(volPct, muted));
    return true;
}
#endif
#endif

void loadSettings() {
    if (s_loaded) return;
    s_loaded = true;

    bool gotSys = false;
    Preferences sysP;
    if (sysP.begin("gd_sys", true)) {
        if (sysP.isKey("sys_audio_vol")) {
            const uint8_t sv = sysP.getUChar("sys_audio_vol", 80U);
            if (sv == 0U) {
                s_muted  = true;
                s_volume = 0U;
            } else {
                s_muted  = false;
                s_volume = (sv > 100U) ? 100U : sv;
            }
            gotSys = true;
        }
        sysP.end();
    }
    if (!gotSys) {
        Preferences p;
        if (p.begin("gd_audio", true)) {
            const bool master = p.getBool("master", true);
            s_volume = p.getUChar("vol", 80U);
            s_muted  = !master || (s_volume == 0U);
            p.end();
        } else {
            Preferences gp;
            if (gp.begin("icm2_game", true)) {
                s_volume = gp.getUChar("vol", 80U);
                s_muted  = gp.getBool("mute", false);
                gp.end();
            }
        }
    }
    if (s_volume > 100U) s_volume = 100U;
}

void saveSettings() {
    const uint8_t effVol = s_muted ? 0U : s_volume;
    Preferences sysP;
    if (sysP.begin("gd_sys", false)) {
        sysP.putUChar("sys_audio_vol", effVol);
        sysP.end();
    }
    Preferences ap;
    if (ap.begin("gd_audio", false)) {
        ap.putBool("master", effVol > 0U);
        if (s_volume > 0U) ap.putUChar("vol", s_volume);
        ap.end();
    }
    Preferences gp;
    if (gp.begin("icm2_game", false)) {
        gp.putUChar("vol", s_volume);
        gp.putBool("mute", s_muted);
        gp.end();
    }
}

} // namespace

bool begin(uint32_t sampleRate, bool stereoSource) {
    loadSettings();
    s_stereo = stereoSource;
#if ICM_AUDIO_ENABLED
    if (ICM_AUDIO_PIN_BCLK < 0 || ICM_AUDIO_PIN_LRCK < 0 || ICM_AUDIO_PIN_DOUT < 0) return false;
    if (s_running) return true;

    if (ICM_AUDIO_PIN_AMP_EN >= 0) {
        gpio_reset_pin(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN));
        gpio_set_direction(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), GPIO_MODE_OUTPUT);
        gpio_set_level(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), 0);
    }
    if (ICM_AUDIO_PIN_DIN >= 0) {
        gpio_reset_pin(static_cast<gpio_num_t>(ICM_AUDIO_PIN_DIN));
        gpio_set_direction(static_cast<gpio_num_t>(ICM_AUDIO_PIN_DIN), GPIO_MODE_INPUT);
    }

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num  = 8;      // 8 x 256 frames (~85 ms @ 24 kHz) so 60 FPS game bursts never drop
    chan.dma_frame_num = 256;
    chan.auto_clear    = true;   // underrun -> exact 0 silence
    if (i2s_new_channel(&chan, &s_tx, nullptr) != ESP_OK || !s_tx) {
        s_tx = nullptr;
        return false;
    }

    i2s_std_config_t std = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = (ICM_AUDIO_PIN_MCLK >= 0) ? static_cast<gpio_num_t>(ICM_AUDIO_PIN_MCLK) : I2S_GPIO_UNUSED,
            .bclk = static_cast<gpio_num_t>(ICM_AUDIO_PIN_BCLK),
            .ws   = static_cast<gpio_num_t>(ICM_AUDIO_PIN_LRCK),
            .dout = static_cast<gpio_num_t>(ICM_AUDIO_PIN_DOUT),
            .din  = (ICM_AUDIO_PIN_DIN >= 0) ? static_cast<gpio_num_t>(ICM_AUDIO_PIN_DIN) : I2S_GPIO_UNUSED,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
#endif

    if (i2s_channel_init_std_mode(s_tx, &std) != ESP_OK || i2s_channel_enable(s_tx) != ESP_OK) {
        i2s_del_channel(s_tx);
        s_tx = nullptr;
        return false;
    }

    // Prime I2S clock with clean zero frames before enabling ES8311 + NS4150B PA
    int16_t zero[128 * 2] = {};
    size_t written = 0;
    (void)i2s_channel_write(s_tx, zero, sizeof(zero), &written, pdMS_TO_TICKS(20));

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    (void)initP4Es8311ForGame(s_volume, s_muted);
#endif
    if (ICM_AUDIO_PIN_AMP_EN >= 0) {
        const bool paOn = !s_muted && (s_volume > 0U);
        gpio_set_level(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), paOn ? 1 : 0);
        if (paOn) {
            for (int k = 0; k < 4; ++k) {
                (void)i2s_channel_write(s_tx, zero, sizeof(zero), &written, pdMS_TO_TICKS(15));
            }
        }
    }
    s_running = true;
    return true;
#else
    (void)sampleRate;
    return false;
#endif
}

bool available() { return s_running; }

void write(const int16_t* samples, size_t frames) {
#if ICM_AUDIO_ENABLED
    if (!s_running || !samples || frames == 0) return;
    int16_t buf[256 * 2];
    const int32_t gain = (s_muted || s_volume == 0U)
                             ? 0
                             : (static_cast<int32_t>(s_volume) * 256) / 100;
    while (frames > 0) {
        const size_t n = frames > 256 ? 256 : frames;
        for (size_t i = 0; i < n; i++) {
            const int32_t l = s_stereo ? samples[i * 2] : samples[i];
            const int32_t r = s_stereo ? samples[i * 2 + 1] : samples[i];
            buf[i * 2]     = static_cast<int16_t>((l * gain) >> 8);
            buf[i * 2 + 1] = static_cast<int16_t>((r * gain) >> 8);
        }
        size_t written = 0;
        i2s_channel_write(s_tx, buf, n * 4, &written, pdMS_TO_TICKS(12));
        samples += s_stereo ? n * 2 : n;
        frames  -= n;
    }
#else
    (void)samples;
    (void)frames;
#endif
}

void setVolume(uint8_t pct) {
    loadSettings();
    s_volume = (pct > 100U) ? 100U : pct;
    if (s_volume == 0U) {
        s_muted = true;
    } else if (s_muted) {
        s_muted = false;
    }
    saveSettings();
#if ICM_AUDIO_ENABLED
    if (s_running && ICM_AUDIO_PIN_AMP_EN >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), (!s_muted && s_volume > 0U) ? 1 : 0);
    }
  #if defined(CONFIG_IDF_TARGET_ESP32P4)
    syncP4Es8311VolumeHw();
  #endif
#endif
}

uint8_t volume() {
    loadSettings();
    return s_muted ? 0U : s_volume;
}

void setMute(bool m) {
    loadSettings();
    s_muted = m;
    if (!m && s_volume == 0U) s_volume = 50U;
    saveSettings();
#if ICM_AUDIO_ENABLED
    if (s_running && ICM_AUDIO_PIN_AMP_EN >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), (!s_muted && s_volume > 0U) ? 1 : 0);
    }
  #if defined(CONFIG_IDF_TARGET_ESP32P4)
    syncP4Es8311VolumeHw();
  #endif
#endif
}

bool muted() {
    loadSettings();
    return s_muted || (s_volume == 0U);
}

void end() {
#if ICM_AUDIO_ENABLED
    if (!s_running) return;
    if (ICM_AUDIO_PIN_AMP_EN >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(ICM_AUDIO_PIN_AMP_EN), 0); // amp off first: no pop
    }
    int16_t zero[256 * 2] = {};
    size_t w = 0;
    i2s_channel_write(s_tx, zero, sizeof(zero), &w, pdMS_TO_TICKS(20));
    i2s_channel_disable(s_tx);
    i2s_del_channel(s_tx);
    s_tx = nullptr;
    const int pins[3] = { ICM_AUDIO_PIN_BCLK, ICM_AUDIO_PIN_LRCK, ICM_AUDIO_PIN_DOUT };
    for (int p : pins) {
        if (p >= 0) { pinMode(p, OUTPUT); digitalWrite(p, LOW); }
    }
    s_running = false;
#endif
}

void runMenu() {
    loadSettings();
    char l0[40], l1[40], l2[40];
    for (;;) {
        if (!ICM_AUDIO_ENABLED || !s_running) {
            snprintf(l0, sizeof(l0), "AUDIO: NOT FITTED");
        } else {
            snprintf(l0, sizeof(l0), "AUDIO: %s", muted() ? "MUTED (tap = ON)" : "ON (tap = MUTE)");
        }
        snprintf(l1, sizeof(l1), "VOLUME +   (%u%%)", static_cast<unsigned>(volume()));
        snprintf(l2, sizeof(l2), "VOLUME -   (%u%%)", static_cast<unsigned>(volume()));
        const char* const items[3] = { l0, l1, l2 };
        const int sel = sa::pickFromList("AUDIO / VOL", items, 3, "BACK");
        if (sel < 0) return;
        if (sel == 0) setMute(!muted());
        else if (sel == 1) setVolume(static_cast<uint8_t>(volume() >= 90U ? 100U : volume() + 10U));
        else if (sel == 2) setVolume(static_cast<uint8_t>(volume() <= 10U ? 0U : volume() - 10U));
    }
}

} // namespace gaudio
