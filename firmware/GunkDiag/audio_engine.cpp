/*
 * GunkDiag(TM) - Non-Blocking ES8311 Audio Synthesizer & Sound Theme Engine
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "audio_engine.h"
#include "board_hal.h"

#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <math.h>
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32P4)
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#endif

namespace {

constexpr uint32_t kAudioSampleRate = 24000UL;
constexpr size_t   kMixChunkFrames  = 96U; // 4.0 ms @ 24 kHz
constexpr float    kTwoPi           = 6.283185307f;

enum WaveShape : uint8_t {
    WAVE_SINE        = 0,
    WAVE_WARM_THOCK  = 1, // Fundamental + soft 2nd harmonic + fast pitch drop
    WAVE_SOFT_PIEZO  = 2, // Band-limited odd harmonics (1x + 0.28*3x + 0.10*5x) - zero harsh square aliasing
    WAVE_GLASS_BELL  = 3, // Pure sine + 2.0x & 3.01x airy bell shimmer
    WAVE_RELAY_CLICK = 4  // Damped metallic transient + body resonance
};

struct ToneNoteCmd {
    float     freqStartHz;
    float     freqEndHz;
    uint16_t  delayMs;
    uint16_t  attackMs;
    uint16_t  decayTauMs;
    uint16_t  totalMs;
    float     amp;       // 0..1.0
    WaveShape shape;
};

enum AudioCmdType : uint8_t {
    ACMD_NOTE      = 0,
    ACMD_BEEPER    = 1,
    ACMD_SET_VOL   = 2,
    ACMD_STOP_ALL  = 3
};

struct AudioCmd {
    AudioCmdType type;
    ToneNoteCmd  note;
    bool         beeperOn;
    uint16_t     beeperHz;
    uint8_t      volRegPct;
};

struct SynthVoice {
    bool      active       = false;
    uint32_t  delaySamples = 0;
    uint32_t  ageSamples   = 0;
    uint32_t  attSamples   = 1;
    uint32_t  maxSamples   = 1;
    float     phase        = 0.0f;
    float     freqHz       = 440.0f;
    float     freqDelta    = 0.0f;
    float     env          = 0.0f;
    float     attStep      = 0.05f;
    float     decayMul     = 0.999f;
    float     amp          = 0.5f;
    uint32_t  lfsr         = 0xACE1U;
    WaveShape shape        = WAVE_SINE;
};

AudioEngineSettings s_cfg{};
bool                s_cfgLoaded       = false;
volatile bool       s_hwReady         = false;
volatile uint32_t   s_last68kTpuMs    = 0;
volatile uint32_t   s_lastCandiTickMs = 0;
volatile uint32_t   s_lastRelayMs     = 0;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
QueueHandle_t       s_cmdQ            = nullptr;
TaskHandle_t        s_audioTask       = nullptr;
i2s_chan_handle_t   s_i2sTx           = nullptr;
volatile bool       s_paActive        = false;
#endif

void loadAudioPrefs() {
    if (s_cfgLoaded) return;
    s_cfgLoaded = true;
    s_cfg = AudioEngineSettings{};
    Preferences p;
    if (p.begin("gd_audio", true)) {
        s_cfg.masterEnabled = p.getBool("master", true);
        s_cfg.volumePct     = p.getUChar("vol", 80U);
        // Default touchSounds strictly ON; use "touch2" key so pre-fix silent sessions wake ON cleanly
        s_cfg.touchSounds   = p.isKey("touch2") ? p.getBool("touch2", true) : true;
        s_cfg.vm68kAudio    = p.getBool("vm68k", true);
        const uint8_t th    = p.getUChar("theme", static_cast<uint8_t>(AUDIO_THEME_MATTE_SOFT));
        s_cfg.theme         = (th < AUDIO_THEME_COUNT) ? static_cast<AudioSoundTheme>(th)
                                                       : AUDIO_THEME_MATTE_SOFT;
        p.end();
    }
    // Global shared NVS Master Volume (gd_sys :: sys_audio_vol, 0..100%) synced across main menu & all games!
    Preferences sysP;
    if (sysP.begin("gd_sys", true)) {
        if (sysP.isKey("sys_audio_vol")) {
            const uint8_t sysVol = sysP.getUChar("sys_audio_vol", s_cfg.volumePct);
            if (sysVol == 0U) {
                s_cfg.masterEnabled = false;
                s_cfg.volumePct     = 0U;
            } else {
                s_cfg.masterEnabled = true;
                s_cfg.volumePct     = (sysVol > 100U) ? 100U : sysVol;
            }
        }
        sysP.end();
    }
    if (s_cfg.volumePct > 100U) s_cfg.volumePct = 100U;
}

void saveAudioPrefs() {
    Preferences p;
    if (p.begin("gd_audio", false)) {
        p.putBool("master", s_cfg.masterEnabled);
        p.putUChar("vol",   s_cfg.volumePct);
        p.putBool("touch",  s_cfg.touchSounds);
        p.putBool("touch2", s_cfg.touchSounds);
        p.putBool("vm68k",  s_cfg.vm68kAudio);
        p.putUChar("theme", static_cast<uint8_t>(s_cfg.theme));
        p.end();
    }
    Preferences sysP;
    if (sysP.begin("gd_sys", false)) {
        const uint8_t effVol = s_cfg.masterEnabled ? s_cfg.volumePct : 0U;
        sysP.putUChar("sys_audio_vol", effVol);
        sysP.end();
    }
}

#if defined(CONFIG_IDF_TARGET_ESP32P4)

// ES8311 Register Addresses (Everest Semiconductor ES8311 @ 7-bit I2C 0x18)
constexpr uint8_t kEsRegReset00  = 0x00;
constexpr uint8_t kEsRegClk01    = 0x01;
constexpr uint8_t kEsRegClk02    = 0x02;
constexpr uint8_t kEsRegClk03    = 0x03;
constexpr uint8_t kEsRegClk04    = 0x04;
constexpr uint8_t kEsRegClk05    = 0x05;
constexpr uint8_t kEsRegClk06    = 0x06;
constexpr uint8_t kEsRegClk07    = 0x07;
constexpr uint8_t kEsRegClk08    = 0x08;
constexpr uint8_t kEsRegSdpIn09  = 0x09;
constexpr uint8_t kEsRegSdpOut0A = 0x0A;
constexpr uint8_t kEsRegSys0D    = 0x0D;
constexpr uint8_t kEsRegSys0E    = 0x0E;
constexpr uint8_t kEsRegSys12    = 0x12;
constexpr uint8_t kEsRegSys13    = 0x13;
constexpr uint8_t kEsRegSys14    = 0x14;
constexpr uint8_t kEsRegAdc17    = 0x17;
constexpr uint8_t kEsRegAdc1C    = 0x1C;
constexpr uint8_t kEsRegDac31    = 0x31;
constexpr uint8_t kEsRegDac32    = 0x32;
constexpr uint8_t kEsRegDac37    = 0x37;

inline bool esWrite(uint8_t reg, uint8_t val) {
    return boardHalI2cWriteReg8(ws_p4_35::kEs8311Addr, reg, val);
}

inline bool esRead(uint8_t reg, uint8_t& outVal) {
    return boardHalI2cReadReg8(ws_p4_35::kEs8311Addr, reg, &outVal, 1U);
}

uint8_t volumePctToEs8311Reg32(uint8_t pct, bool masterOn) {
    if (!masterOn || pct == 0U) return 0U;
    // Map 10..100% smoothly across ES8311 DAC digital volume (132..216; 0xBF=0dB)
    const uint32_t clamped = (pct < 10U) ? 10U : ((pct > 100U) ? 100U : pct);
    const uint32_t reg = 124UL + (clamped * 88UL) / 100UL;
    return static_cast<uint8_t>((reg > 224UL) ? 224UL : reg);
}

bool initEs8311Codec24k() {
    if (!boardHalI2cProbe7(ws_p4_35::kEs8311Addr)) {
        return false;
    }
    // 1. Soft reset & power-on CSM (matching Waveshare ws_p4_35_ref es8311_init)
    if (!esWrite(kEsRegReset00, 0x1F)) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!esWrite(kEsRegReset00, 0x00)) return false;
    if (!esWrite(kEsRegReset00, 0x80)) return false;

    // 2. Clock config for MCLK = 24000 * 256 = 6,144,000 Hz, Fs = 24,000 Hz:
    //    coeff_div: pre_div=1, mult=0(1x), adc_div=1, dac_div=1, fs_mode=0, lrck=0x00FF, bclk_div=4, osr=0x10
    if (!esWrite(kEsRegClk01, 0x3F)) return false; // MCLK from MCLK pin, enable clocks
    uint8_t r02 = 0;
    (void)esRead(kEsRegClk02, r02);
    r02 = static_cast<uint8_t>((r02 & 0x07U) | ((1U - 1U) << 5) | (0U << 3));
    if (!esWrite(kEsRegClk02, r02))  return false;
    if (!esWrite(kEsRegClk03, 0x10)) return false;
    if (!esWrite(kEsRegClk04, 0x10)) return false;
    if (!esWrite(kEsRegClk05, 0x00)) return false;
    if (!esWrite(kEsRegClk06, 0x03)) return false; // bclk_div = 4 -> (4 - 1) = 3, non-inverted
    uint8_t r07 = 0;
    (void)esRead(kEsRegClk07, r07);
    if (!esWrite(kEsRegClk07, static_cast<uint8_t>(r07 & 0xC0U))) return false;
    if (!esWrite(kEsRegClk08, 0xFF)) return false;

    // 3. Slave I2S 16-bit Philips format (SDP In & SDP Out = 16-bit -> 3 << 2 = 0x0C)
    uint8_t r00 = 0x80;
    (void)esRead(kEsRegReset00, r00);
    if (!esWrite(kEsRegReset00, static_cast<uint8_t>(r00 & 0xBFU))) return false;
    if (!esWrite(kEsRegSdpIn09,  0x0C)) return false;
    if (!esWrite(kEsRegSdpOut0A, 0x0C)) return false;

    // 4. Power up analog + DAC + HP driver, enable soft ramp & cancel DC offset
    if (!esWrite(kEsRegSys0D, 0x01)) return false;
    if (!esWrite(kEsRegSys0E, 0x02)) return false;
    if (!esWrite(kEsRegSys12, 0x00)) return false;
    if (!esWrite(kEsRegSys13, 0x10)) return false;
    if (!esWrite(kEsRegAdc1C, 0x6A)) return false;
    if (!esWrite(kEsRegDac37, 0x28)) return false; // DAC soft ramp + EQ bypass
    (void)esWrite(kEsRegAdc17, 0x00);
    (void)esWrite(kEsRegSys14, 0x00);              // Mic PGA muted during speaker playback

    // 5. Unmute DAC & apply initial persisted volume
    (void)esWrite(kEsRegDac31, 0x00);
    (void)esWrite(kEsRegDac32, volumePctToEs8311Reg32(s_cfg.volumePct, s_cfg.masterEnabled));
    return true;
}

bool initP4I2sTx24k() {
    if (s_i2sTx != nullptr) return true;
    // Configure ASDOUT (GPIO11) cleanly as non-conflicting input pin
    gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinI2sAsdout));
    gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinI2sAsdout), GPIO_MODE_INPUT);

    i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chanCfg.dma_desc_num  = 6;
    chanCfg.dma_frame_num = 128;
    chanCfg.auto_clear    = true; // Underrun always outputs exact 0 silence
    if (i2s_new_channel(&chanCfg, &s_i2sTx, nullptr) != ESP_OK || s_i2sTx == nullptr) {
        s_i2sTx = nullptr;
        return false;
    }

    i2s_std_config_t stdCfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(kAudioSampleRate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = static_cast<gpio_num_t>(ws_p4_35::kPinI2sMclk),
            .bclk = static_cast<gpio_num_t>(ws_p4_35::kPinI2sSclk),
            .ws   = static_cast<gpio_num_t>(ws_p4_35::kPinI2sLrck),
            .dout = static_cast<gpio_num_t>(ws_p4_35::kPinI2sDsdin),
            .din  = static_cast<gpio_num_t>(ws_p4_35::kPinI2sAsdout),
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    stdCfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;

    if (i2s_channel_init_std_mode(s_i2sTx, &stdCfg) != ESP_OK ||
        i2s_channel_enable(s_i2sTx) != ESP_OK) {
        i2s_del_channel(s_i2sTx);
        s_i2sTx = nullptr;
        return false;
    }
    int16_t zero[128 * 2] = {};
    size_t written = 0;
    (void)i2s_channel_write(s_i2sTx, zero, sizeof(zero), &written, pdMS_TO_TICKS(20));
    return true;
}

constexpr uint32_t kPaIdleHoldMs = 3000UL; // Keep NS4150B GPIO53 HIGH for 3,000 ms after last sound

inline void setPaPower(bool enable) {
    if (s_paActive == enable) return;
    if (enable) {
        // NS4150B requires ~22-25 ms after GPIO53 LOW->HIGH before audio passes through.
        // Drive GPIO53 HIGH first, then stream ~22.5 ms (540 stereo frames @ 24 kHz) of zeroed
        // I2S DMA silence so the PA unmutes cleanly without swallowing short 8-24 ms UI clicks!
        gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 1);
        s_paActive = true;
        if (s_i2sTx) {
            int16_t zero[90 * 2] = {};
            size_t w = 0;
            for (int k = 0; k < 6; ++k) { // 6 * 90 = 540 frames = 22.5 ms @ 24,000 Hz
                (void)i2s_channel_write(s_i2sTx, zero, sizeof(zero), &w, pdMS_TO_TICKS(15));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(22)); // Wait for NS4150B analog unmute ramp so 1st click is never clipped!
    } else {
        // Flush DMA ring with zeros before dropping PA_CTRL LOW for zero turn-off pop/hiss
        if (s_i2sTx) {
            int16_t zero[128 * 2] = {};
            size_t w = 0;
            for (int k = 0; k < 2; ++k) {
                (void)i2s_channel_write(s_i2sTx, zero, sizeof(zero), &w, pdMS_TO_TICKS(15));
            }
        }
        gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 0);
        s_paActive = false;
    }
}

inline float evalWaveSample(SynthVoice& v) {
    const float p = v.phase;
    switch (v.shape) {
        case WAVE_WARM_THOCK:
            return 0.84f * sinf(p) + 0.16f * sinf(2.0f * p);
        case WAVE_SOFT_PIEZO: {
            // Band-limited odd-harmonic Tech 2 piezo timbre (avoiding Nyquist aliasing)
            float s = 0.76f * sinf(p);
            if (v.freqHz * 3.0f < 10500.0f) s += 0.18f * sinf(3.0f * p);
            if (v.freqHz * 5.0f < 10500.0f) s += 0.06f * sinf(5.0f * p);
            return s;
        }
        case WAVE_GLASS_BELL: {
            float s = 0.74f * sinf(p);
            if (v.freqHz * 2.0f < 11000.0f)  s += 0.19f * sinf(2.0f * p);
            if (v.freqHz * 3.01f < 11000.0f) s += 0.07f * sinf(3.01f * p);
            return s;
        }
        case WAVE_RELAY_CLICK: {
            // Brief mechanical armature transient in first 2.5 ms + damped metallic body
            v.lfsr = (v.lfsr >> 1) ^ (-(v.lfsr & 1U) & 0xB400U);
            const float noise = (static_cast<float>(static_cast<int32_t>(v.lfsr & 0xFFFFU) - 32768) / 32768.0f);
            const float transient = (v.ageSamples < 65U) ? (0.42f * noise) : 0.0f;
            return 0.58f * sinf(p) + transient;
        }
        case WAVE_SINE:
        default:
            return sinf(p);
    }
}

// Smooth cubic soft-clipper: zero harsh digital clipping on polyphonic chords
inline int16_t softClipToInt16(float x) {
    if (x > 1.25f)  x = 1.25f;
    if (x < -1.25f) x = -1.25f;
    const float shaped = x - (0.19f * x * x * x);
    int32_t pcm = static_cast<int32_t>(shaped * 24500.0f);
    if (pcm >  32000) pcm =  32000;
    if (pcm < -32000) pcm = -32000;
    return static_cast<int16_t>(pcm);
}

void spawnVoice(SynthVoice voices[4], const ToneNoteCmd& n) {
    int slot = 0;
    float lowestEnv = 99.0f;
    for (int i = 0; i < 4; ++i) {
        if (!voices[i].active) {
            slot = i;
            break;
        }
        if (voices[i].env < lowestEnv) {
            lowestEnv = voices[i].env;
            slot = i;
        }
    }
    SynthVoice& v  = voices[slot];
    v.active       = true;
    v.delaySamples = (static_cast<uint32_t>(n.delayMs) * kAudioSampleRate) / 1000UL;
    v.ageSamples   = 0U;
    v.attSamples   = max<uint32_t>(12U, (static_cast<uint32_t>(n.attackMs) * kAudioSampleRate) / 1000UL);
    v.maxSamples   = max<uint32_t>(v.attSamples + 24U, (static_cast<uint32_t>(n.totalMs) * kAudioSampleRate) / 1000UL);
    v.phase        = 0.0f;
    v.freqHz       = (n.freqStartHz < 40.0f) ? 40.0f : n.freqStartHz;
    const float endHz = (n.freqEndHz > 30.0f) ? n.freqEndHz : v.freqHz;
    v.freqDelta    = (endHz - v.freqHz) / static_cast<float>(v.maxSamples);
    v.env          = 0.0f;
    v.attStep      = 1.0f / static_cast<float>(v.attSamples);
    const float tauSamples = max<float>(32.0f, (static_cast<float>(n.decayTauMs) * static_cast<float>(kAudioSampleRate)) / 1000.0f);
    v.decayMul     = expf(-1.0f / tauSamples);
    v.amp          = constrain(n.amp, 0.0f, 1.0f);
    v.lfsr         = 0xACE1U ^ (static_cast<uint32_t>(n.freqStartHz) * 17U);
    v.shape        = n.shape;
}

void audioSynthTask(void*) {
    SynthVoice voices[4] = {};
    bool       beepTargetOn      = false;
    float      beepFreqHz        = 2400.0f;
    float      beepPhase         = 0.0f;
    float      beepEnv           = 0.0f;
    uint32_t   beepAgeSamp       = 0U;
    uint32_t   lastActiveSoundMs = (millis() != 0U) ? millis() : 1U;
    int16_t    pcmStereo[kMixChunkFrames * 2];

    for (;;) {
        bool anyActive = (beepTargetOn || beepEnv > 0.0015f);
        for (int i = 0; i < 4 && !anyActive; ++i) {
            if (voices[i].active) anyActive = true;
        }

        const uint32_t nowMs = millis();
        const bool holdExpired = (!s_paActive) ||
                                 (lastActiveSoundMs == 0U) ||
                                 ((nowMs - lastActiveSoundMs) >= kPaIdleHoldMs);

        AudioCmd cmd{};
        if (!anyActive && holdExpired) {
            // 3,000 ms idle elapsed -> pull NS4150B GPIO53 LOW & sleep task until next audio event
            setPaPower(false);
            if (xQueueReceive(s_cmdQ, &cmd, portMAX_DELAY) != pdTRUE) {
                continue;
            }
            lastActiveSoundMs = millis();
            if (lastActiveSoundMs == 0U) lastActiveSoundMs = 1U;
        } else {
            if (xQueueReceive(s_cmdQ, &cmd, anyActive ? 0 : pdMS_TO_TICKS(50)) != pdTRUE) {
                cmd.type = static_cast<AudioCmdType>(0xFFU);
            }
        }

        while (cmd.type != static_cast<AudioCmdType>(0xFFU)) {
            switch (cmd.type) {
                case ACMD_NOTE:
                    if (s_cfg.masterEnabled) {
                        spawnVoice(voices, cmd.note);
                        lastActiveSoundMs = millis();
                        if (lastActiveSoundMs == 0U) lastActiveSoundMs = 1U;
                    }
                    break;
                case ACMD_BEEPER:
                    beepTargetOn = cmd.beeperOn && s_cfg.masterEnabled && s_cfg.vm68kAudio;
                    if (cmd.beeperHz >= 80U && cmd.beeperHz <= 8000U) {
                        beepFreqHz = static_cast<float>(cmd.beeperHz);
                    }
                    if (beepTargetOn) {
                        beepAgeSamp       = 0U;
                        lastActiveSoundMs = millis();
                        if (lastActiveSoundMs == 0U) lastActiveSoundMs = 1U;
                    }
                    break;
                case ACMD_SET_VOL:
                    (void)esWrite(kEsRegDac32, volumePctToEs8311Reg32(cmd.volRegPct, s_cfg.masterEnabled));
                    break;
                case ACMD_STOP_ALL:
                    for (auto& v : voices) v.active = false;
                    beepTargetOn      = false;
                    beepEnv           = 0.0f;
                    lastActiveSoundMs = 0U;
                    setPaPower(false);
                    break;
                default:
                    break;
            }
            if (xQueueReceive(s_cmdQ, &cmd, anyActive ? 0 : pdMS_TO_TICKS(50)) != pdTRUE) {
                cmd.type = static_cast<AudioCmdType>(0xFFU);
            }
        }

        anyActive = (beepTargetOn || beepEnv > 0.0015f);
        for (int i = 0; i < 4 && !anyActive; ++i) {
            if (voices[i].active) anyActive = true;
        }

        if (!anyActive) {
            continue;
        }

        if (!s_cfg.masterEnabled) {
            for (auto& v : voices) v.active = false;
            beepTargetOn      = false;
            beepEnv           = 0.0f;
            lastActiveSoundMs = 0U;
            setPaPower(false);
            continue;
        }

        setPaPower(true);
        lastActiveSoundMs = millis();
        if (lastActiveSoundMs == 0U) lastActiveSoundMs = 1U;

        // Perceptual curve on software mixer scale (paired with ES8311 DAC_REG32)
        const float masterGain = 0.28f + 0.72f * (static_cast<float>(s_cfg.volumePct) / 100.0f);

        for (size_t f = 0; f < kMixChunkFrames; ++f) {
            float mix = 0.0f;

            for (int i = 0; i < 4; ++i) {
                SynthVoice& v = voices[i];
                if (!v.active) continue;
                if (v.delaySamples > 0U) {
                    v.delaySamples--;
                    continue;
                }
                if (v.ageSamples < v.attSamples) {
                    v.env += v.attStep;
                    if (v.env > 1.0f) v.env = 1.0f;
                } else {
                    v.env *= v.decayMul;
                }

                // Smooth 2 ms release fade near maxSamples so cutoff never clicks
                float tailGain = 1.0f;
                if (v.ageSamples + 48U >= v.maxSamples) {
                    const int32_t rem = static_cast<int32_t>(v.maxSamples) - static_cast<int32_t>(v.ageSamples);
                    tailGain = (rem > 0) ? (static_cast<float>(rem) / 48.0f) : 0.0f;
                }

                mix += evalWaveSample(v) * (v.env * v.amp * tailGain);

                v.phase += (kTwoPi * v.freqHz) / static_cast<float>(kAudioSampleRate);
                if (v.phase >= kTwoPi) v.phase -= kTwoPi;
                v.freqHz += v.freqDelta;
                v.ageSamples++;

                if (v.ageSamples >= v.maxSamples || (v.ageSamples > v.attSamples && v.env < 0.0012f)) {
                    v.active = false;
                }
            }

            // Continuous Gunk68K TPU PWM beeper voice (with 3 s watchdog safety cap)
            if (beepTargetOn) {
                beepAgeSamp++;
                if (beepAgeSamp > (kAudioSampleRate * 3UL)) {
                    beepTargetOn = false;
                } else if (beepEnv < 1.0f) {
                    beepEnv += (1.0f / 64.0f);
                    if (beepEnv > 1.0f) beepEnv = 1.0f;
                }
            } else if (beepEnv > 0.0f) {
                beepEnv *= 0.94f;
                if (beepEnv < 0.0012f) beepEnv = 0.0f;
            }

            if (beepEnv > 0.0f) {
                float bs = 0.75f * sinf(beepPhase);
                if (beepFreqHz * 3.0f < 10500.0f) bs += 0.19f * sinf(3.0f * beepPhase);
                mix += bs * (beepEnv * 0.52f);
                beepPhase += (kTwoPi * beepFreqHz) / static_cast<float>(kAudioSampleRate);
                if (beepPhase >= kTwoPi) beepPhase -= kTwoPi;
            }

            const int16_t s16 = softClipToInt16(mix * masterGain);
            pcmStereo[f * 2U]     = s16;
            pcmStereo[f * 2U + 1] = s16;
        }

        size_t written = 0;
        (void)i2s_channel_write(s_i2sTx, pcmStereo, sizeof(pcmStereo), &written, pdMS_TO_TICKS(15));
    }
}

void pushNote(float fStart, float fEnd, uint16_t delayMs, uint16_t attMs,
              uint16_t tauMs, uint16_t totalMs, float amp, WaveShape shape) {
    if (!s_hwReady || !s_cmdQ || !s_cfg.masterEnabled) return;
    AudioCmd c{};
    c.type             = ACMD_NOTE;
    c.note.freqStartHz = fStart;
    c.note.freqEndHz   = fEnd;
    c.note.delayMs     = delayMs;
    c.note.attackMs    = attMs;
    c.note.decayTauMs  = tauMs;
    c.note.totalMs     = totalMs;
    c.note.amp         = amp;
    c.note.shape       = shape;
    (void)xQueueSend(s_cmdQ, &c, 0);
}

#else

void pushNote(float, float, uint16_t, uint16_t, uint16_t, uint16_t, float, WaveShape) {}

#endif // CONFIG_IDF_TARGET_ESP32P4

} // namespace

bool audioEngineInit() {
    loadAudioPrefs();
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (s_hwReady) return true;

    // Ensure NS4150B PA starts muted (LOW) before I2S/ES8311 bring-up
    gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl));
    gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), GPIO_MODE_OUTPUT);
    gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 0);
    s_paActive = false;

    if (!initP4I2sTx24k()) {
        Serial.println("[AUDIO] P4 I2S0 TX init failed");
        return false;
    }
    if (!initEs8311Codec24k()) {
        Serial.println("[AUDIO] ES8311 (0x18) init failed");
        return false;
    }

    // Prime NS4150B (GPIO53 HIGH) + stream >=20 ms silent PCM on ES8311 at boot so 1st touch/back-swipe is crisp
    setPaPower(true);

    if (!s_cmdQ) {
        s_cmdQ = xQueueCreate(24, sizeof(AudioCmd));
    }
    if (!s_cmdQ) return false;

    if (!s_audioTask) {
        if (xTaskCreatePinnedToCore(audioSynthTask, "Task_AudioSynth", 8192, nullptr, 6, &s_audioTask, 0) != pdPASS) {
            s_audioTask = nullptr;
            return false;
        }
    }
    s_hwReady = true;
    Serial.printf("[AUDIO] ES8311 + NS4150B ready (theme=%s vol=%u%% master=%s)\n",
                  audioEngineThemeName(s_cfg.theme),
                  static_cast<unsigned>(s_cfg.volumePct),
                  s_cfg.masterEnabled ? "ON" : "MUTE");
    return true;
#else
    s_hwReady = false;
    return false;
#endif
}

void audioEngineShutdown() {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (s_cmdQ && s_hwReady) {
        AudioCmd c{};
        c.type = ACMD_STOP_ALL;
        (void)xQueueSend(s_cmdQ, &c, 0);
        vTaskDelay(pdMS_TO_TICKS(16));
    }
    gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 0);
    s_paActive = false;
#endif
}

bool audioEngineHwReady() {
    return s_hwReady;
}

AudioEngineSettings audioEngineGetSettings() {
    loadAudioPrefs();
    return s_cfg;
}

const char* audioEngineThemeName(AudioSoundTheme theme) {
    switch (theme) {
        case AUDIO_THEME_ORIG_TECH2:    return "Techy";
        case AUDIO_THEME_MATTE_SOFT:    return "MATTE SOFT";
        case AUDIO_THEME_CANDI_RELAY:   return "CANDI RELAY";
        case AUDIO_THEME_NORDIC_GLASS:  return "NORDIC GLASS";
        case AUDIO_THEME_GUNK_TACTICAL: return "GUNK TACTICAL";
        default:                        return "MATTE SOFT";
    }
}

void audioEngineSetMasterSound(bool enabled, bool preview) {
    loadAudioPrefs();
    s_cfg.masterEnabled = enabled;
    saveAudioPrefs();
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (s_cmdQ && s_hwReady) {
        AudioCmd c{};
        c.type      = enabled ? ACMD_SET_VOL : ACMD_STOP_ALL;
        c.volRegPct = s_cfg.volumePct;
        (void)xQueueSend(s_cmdQ, &c, 0);
        if (enabled) {
            AudioCmd v{};
            v.type      = ACMD_SET_VOL;
            v.volRegPct = s_cfg.volumePct;
            (void)xQueueSend(s_cmdQ, &v, 0);
        }
    }
#endif
    if (enabled && preview) {
        audioEnginePlayTouch(false);
    }
}

void audioEngineSetVolumePct(uint8_t pct0to100, bool preview) {
    loadAudioPrefs();
    if (pct0to100 > 100U) pct0to100 = 100U;
    s_cfg.volumePct = pct0to100;
    if (pct0to100 == 0U) {
        s_cfg.masterEnabled = false;
    } else if (!s_cfg.masterEnabled) {
        s_cfg.masterEnabled = true;
    }
    saveAudioPrefs();
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (s_cmdQ && s_hwReady) {
        AudioCmd c{};
        c.type      = ACMD_SET_VOL;
        c.volRegPct = s_cfg.volumePct;
        (void)xQueueSend(s_cmdQ, &c, 0);
    }
#endif
    if (preview && s_cfg.masterEnabled) {
        audioEnginePlayTouch(true);
    }
}

void audioEngineStepVolume(int8_t deltaPct, bool preview) {
    loadAudioPrefs();
    int next = static_cast<int>(s_cfg.volumePct) + static_cast<int>(deltaPct);
    if (next < 10)  next = 10;
    if (next > 100) next = 100;
    // Snap to clean 10% steps
    next = ((next + 5) / 10) * 10;
    if (next < 10)  next = 10;
    if (next > 100) next = 100;
    audioEngineSetVolumePct(static_cast<uint8_t>(next), preview);
}

void audioEngineSetTouchSounds(bool enabled, bool preview) {
    loadAudioPrefs();
    s_cfg.touchSounds = enabled;
    saveAudioPrefs();
    if (enabled && preview) {
        audioEnginePlayTouch(false);
    }
}

void audioEngineSet68kCandiAudio(bool enabled, bool preview) {
    loadAudioPrefs();
    s_cfg.vm68kAudio = enabled;
    saveAudioPrefs();
    if (!enabled) {
        audioEngineSet68kBeeper(false, 0U);
    } else if (preview) {
        audioEnginePlayCandiRelay(true);
    }
}

void audioEngineSetTheme(AudioSoundTheme theme, bool preview) {
    loadAudioPrefs();
    if (static_cast<uint8_t>(theme) >= AUDIO_THEME_COUNT) {
        theme = AUDIO_THEME_MATTE_SOFT;
    }
    s_cfg.theme = theme;
    saveAudioPrefs();
    if (preview && s_cfg.masterEnabled) {
        audioEnginePreviewCurrentTheme();
    }
}

void audioEngineCycleTheme(int8_t dir, bool preview) {
    loadAudioPrefs();
    int idx = static_cast<int>(s_cfg.theme) + ((dir >= 0) ? 1 : -1);
    if (idx >= static_cast<int>(AUDIO_THEME_COUNT)) idx = 0;
    if (idx < 0) idx = static_cast<int>(AUDIO_THEME_COUNT) - 1;
    audioEngineSetTheme(static_cast<AudioSoundTheme>(idx), preview);
}

void audioEnginePreviewCurrentTheme() {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled) return;
    switch (s_cfg.theme) {
        case AUDIO_THEME_ORIG_TECH2:
            // Classic Vetronix Tech 2 POST + keypad double-chirp
            pushNote(2400.0f, 2400.0f,   0, 2, 75, 110, 0.58f, WAVE_SOFT_PIEZO);
            pushNote(2050.0f, 2050.0f, 135, 2, 35,  45, 0.45f, WAVE_SOFT_PIEZO);
            break;
        case AUDIO_THEME_MATTE_SOFT:
            // Warm tactile thock + soft emerald fifth bloom
            pushNote(430.0f, 300.0f,  0, 2, 16,  32, 0.62f, WAVE_WARM_THOCK);
            pushNote(523.25f, 523.25f, 55, 5, 65, 120, 0.42f, WAVE_SINE);
            pushNote(783.99f, 783.99f, 115, 6, 95, 170, 0.44f, WAVE_SINE);
            break;
        case AUDIO_THEME_CANDI_RELAY:
            // Electromechanical relay pull-in click-clack + diagnostic bus ready pip
            pushNote(1520.0f, 480.0f,  0, 1,  8,  18, 0.68f, WAVE_RELAY_CLICK);
            pushNote(1180.0f, 390.0f, 42, 1, 10,  20, 0.56f, WAVE_RELAY_CLICK);
            pushNote(1320.0f, 1320.0f, 95, 3, 45,  85, 0.40f, WAVE_SOFT_PIEZO);
            break;
        case AUDIO_THEME_NORDIC_GLASS:
            // Airy crystalline Scandinavian triad (D5 -> F#5 -> A5)
            pushNote(587.33f, 587.33f,   0, 4,  85, 160, 0.42f, WAVE_GLASS_BELL);
            pushNote(739.99f, 739.99f,  65, 4,  95, 175, 0.40f, WAVE_GLASS_BELL);
            pushNote(880.00f, 880.00f, 130, 5, 130, 230, 0.46f, WAVE_GLASS_BELL);
            break;
        case AUDIO_THEME_GUNK_TACTICAL:
        default:
            // Crisp avionics lock-on dual pip
            pushNote(1046.5f, 1046.5f,  0, 2, 24,  42, 0.50f, WAVE_SOFT_PIEZO);
            pushNote(1568.0f, 1568.0f, 52, 2, 42,  78, 0.54f, WAVE_SOFT_PIEZO);
            break;
    }
}

void audioEnginePlayTouch(bool holdComplete) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.touchSounds) return;

    switch (s_cfg.theme) {
        case AUDIO_THEME_ORIG_TECH2:
            if (!holdComplete) {
                pushNote(2150.0f, 2150.0f, 0, 1, 16, 22, 0.44f, WAVE_SOFT_PIEZO);
            } else {
                pushNote(2150.0f, 2150.0f,  0, 2, 24, 34, 0.48f, WAVE_SOFT_PIEZO);
                pushNote(2680.0f, 2680.0f, 42, 2, 36, 52, 0.50f, WAVE_SOFT_PIEZO);
            }
            break;

        case AUDIO_THEME_CANDI_RELAY:
            if (!holdComplete) {
                pushNote(1480.0f, 440.0f, 0, 1, 7, 16, 0.58f, WAVE_RELAY_CLICK);
            } else {
                pushNote(1420.0f, 420.0f,  0, 1,  8, 18, 0.62f, WAVE_RELAY_CLICK);
                pushNote(1760.0f, 580.0f, 32, 1, 11, 22, 0.60f, WAVE_RELAY_CLICK);
            }
            break;

        case AUDIO_THEME_NORDIC_GLASS:
            if (!holdComplete) {
                pushNote(880.0f, 872.0f, 0, 3, 22, 44, 0.36f, WAVE_GLASS_BELL);
            } else {
                pushNote(659.25f, 659.25f,  0, 3, 45,  85, 0.40f, WAVE_GLASS_BELL);
                pushNote(987.77f, 987.77f, 48, 4, 75, 140, 0.44f, WAVE_GLASS_BELL);
            }
            break;

        case AUDIO_THEME_GUNK_TACTICAL:
            if (!holdComplete) {
                pushNote(1240.0f, 1120.0f, 0, 1, 10, 18, 0.45f, WAVE_SOFT_PIEZO);
            } else {
                pushNote(1020.0f, 1020.0f,  0, 1, 18, 30, 0.48f, WAVE_SOFT_PIEZO);
                pushNote(1530.0f, 1530.0f, 36, 2, 34, 62, 0.52f, WAVE_SOFT_PIEZO);
            }
            break;

        case AUDIO_THEME_MATTE_SOFT:
        default:
            if (!holdComplete) {
                pushNote(460.0f, 320.0f, 0, 2, 16, 30, 0.62f, WAVE_WARM_THOCK);
            } else {
                pushNote(480.0f, 480.0f,  0, 3, 28, 52, 0.50f, WAVE_WARM_THOCK);
                pushNote(720.0f, 720.0f, 38, 4, 48, 92, 0.52f, WAVE_SINE);
            }
            break;
    }
}

void audioEnginePlayUiEvent(UiAudioEvent ev) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.touchSounds) return;

    switch (ev) {
        case UI_AUDIO_CONFIRM:
        case UI_AUDIO_TOAST:
            audioEnginePlayTouch(true);
            break;
        case UI_AUDIO_BACK:
            switch (s_cfg.theme) {
                case AUDIO_THEME_ORIG_TECH2:
                    pushNote(1820.0f, 1740.0f, 0, 1, 16, 24, 0.44f, WAVE_SOFT_PIEZO);
                    break;
                case AUDIO_THEME_CANDI_RELAY:
                    pushNote(1220.0f, 380.0f, 0, 1, 8, 18, 0.56f, WAVE_RELAY_CLICK);
                    break;
                case AUDIO_THEME_NORDIC_GLASS:
                    pushNote(739.99f, 659.25f, 0, 3, 24, 46, 0.38f, WAVE_GLASS_BELL);
                    break;
                case AUDIO_THEME_GUNK_TACTICAL:
                    pushNote(1080.0f, 920.0f, 0, 1, 11, 20, 0.45f, WAVE_SOFT_PIEZO);
                    break;
                case AUDIO_THEME_MATTE_SOFT:
                default:
                    pushNote(390.0f, 260.0f, 0, 2, 15, 28, 0.58f, WAVE_WARM_THOCK);
                    break;
            }
            break;
        case UI_AUDIO_STEP:
        case UI_AUDIO_TOGGLE:
        case UI_AUDIO_TAP:
        default:
            audioEnginePlayTouch(false);
            break;
    }
}

void audioEnginePlayAlert(AudioAlertKind kind) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled) return;
    const WaveShape w = (s_cfg.theme == AUDIO_THEME_ORIG_TECH2)   ? WAVE_SOFT_PIEZO
                      : (s_cfg.theme == AUDIO_THEME_NORDIC_GLASS) ? WAVE_GLASS_BELL
                                                                  : WAVE_SINE;
    switch (kind) {
        case AUDIO_ALERT_OK:
            pushNote(587.33f, 587.33f,  0, 3, 55, 100, 0.46f, w);
            pushNote(880.00f, 880.00f, 70, 4, 90, 165, 0.50f, w);
            break;
        case AUDIO_ALERT_WARN:
            pushNote(740.0f, 740.0f,   0, 3, 60, 105, 0.50f, WAVE_SOFT_PIEZO);
            pushNote(740.0f, 740.0f, 130, 3, 70, 115, 0.50f, WAVE_SOFT_PIEZO);
            break;
        case AUDIO_ALERT_ERROR:
            pushNote(440.0f, 415.0f,   0, 3, 75, 125, 0.56f, WAVE_SOFT_PIEZO);
            pushNote(330.0f, 310.0f, 135, 3, 95, 175, 0.58f, WAVE_SOFT_PIEZO);
            break;
        case AUDIO_ALERT_CHIME:
        default:
            audioEnginePreviewCurrentTheme();
            break;
    }
}

void audioEngineSet68kBeeper(bool active, uint16_t freqHz) {
    loadAudioPrefs();
    if (!s_hwReady) return;
    if (active) {
        s_last68kTpuMs = millis();
    }
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (s_cmdQ) {
        AudioCmd c{};
        c.type     = ACMD_BEEPER;
        c.beeperOn = active && s_cfg.masterEnabled && s_cfg.vm68kAudio;
        c.beeperHz = (freqHz >= 80U) ? freqHz : 2400U;
        (void)xQueueSend(s_cmdQ, &c, 0);
    }
#else
    (void)freqHz;
#endif
}

void audioEnginePlay68kPostBeep() {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.vm68kAudio) return;
    if ((millis() - s_last68kTpuMs) < 400UL) return; // Hardware TPU PWM already sounded
    if (s_cfg.theme == AUDIO_THEME_NORDIC_GLASS) {
        pushNote(783.99f, 783.99f,  0, 4, 80, 140, 0.45f, WAVE_GLASS_BELL);
        pushNote(1174.66f, 1174.66f, 75, 4, 110, 190, 0.48f, WAVE_GLASS_BELL);
    } else {
        // Authentic Vetronix Tech 2 2.4 kHz power-on self-test beep
        pushNote(2400.0f, 2400.0f, 0, 2, 85, 130, 0.56f, WAVE_SOFT_PIEZO);
    }
}

void audioEnginePlay68kKeyClick(uint8_t keyCode) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.vm68kAudio) return;
    if ((millis() - s_last68kTpuMs) < 60UL) return; // Avoid doubling if guest TPU already pulsed
    const bool isEnterOrExit = (keyCode == 0x01U || keyCode == 0x0EU || keyCode == 0x0FU);
    if (s_cfg.theme == AUDIO_THEME_ORIG_TECH2) {
        const float hz = isEnterOrExit ? 2350.0f : 2050.0f;
        pushNote(hz, hz, 0, 1, 18, 26, 0.46f, WAVE_SOFT_PIEZO);
    } else if (s_cfg.theme == AUDIO_THEME_CANDI_RELAY) {
        pushNote(isEnterOrExit ? 1620.0f : 1420.0f, 440.0f, 0, 1, 8, 17, 0.56f, WAVE_RELAY_CLICK);
    } else {
        audioEnginePlayTouch(isEnterOrExit);
    }
}

void audioEnginePlay68kAlert(bool isError) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.vm68kAudio) return;
    audioEnginePlayAlert(isError ? AUDIO_ALERT_ERROR : AUDIO_ALERT_WARN);
}

void audioEnginePlayCandiRelay(bool energized) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.vm68kAudio) return;
    const uint32_t now = millis();
    if ((now - s_lastRelayMs) < 120UL) return;
    s_lastRelayMs = now;

    if (energized) {
        pushNote(1540.0f, 460.0f,  0, 1, 8, 17, 0.60f, WAVE_RELAY_CLICK);
        pushNote(1820.0f, 610.0f, 26, 1, 9, 18, 0.48f, WAVE_RELAY_CLICK);
    } else {
        pushNote(1180.0f, 360.0f,  0, 1, 8, 16, 0.50f, WAVE_RELAY_CLICK);
    }
}

void audioEnginePlayCandiActivityTick(uint8_t busIdx) {
    loadAudioPrefs();
    if (!s_cfg.masterEnabled || !s_cfg.vm68kAudio) return;
    const uint32_t now = millis();
    // Rate-limit CANdi diagnostic activity ticks so heavy USDT bursts sound crisp, never buzzy
    const uint32_t minGapMs = (s_cfg.theme == AUDIO_THEME_CANDI_RELAY) ? 140UL : 260UL;
    if ((now - s_lastCandiTickMs) < minGapMs) return;
    s_lastCandiTickMs = now;

    if (s_cfg.theme == AUDIO_THEME_CANDI_RELAY) {
        const float f = (busIdx == 2U) ? 1360.0f : 1620.0f;
        pushNote(f, 490.0f, 0, 1, 5, 11, 0.34f, WAVE_RELAY_CLICK);
    } else if (s_cfg.theme == AUDIO_THEME_ORIG_TECH2 || s_cfg.theme == AUDIO_THEME_GUNK_TACTICAL) {
        const float f = (busIdx == 2U) ? 1480.0f : 1760.0f;
        pushNote(f, f, 0, 1, 6, 11, 0.20f, WAVE_SOFT_PIEZO);
    }
}
