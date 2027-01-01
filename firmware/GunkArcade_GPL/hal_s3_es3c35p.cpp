/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#include "board_hal.h"

#if defined(CONFIG_IDF_TARGET_ESP32S3)

#include <Preferences.h>
#include <Wire.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include <string.h>

namespace {

constexpr uint16_t  kNativePortW         = 320U;
constexpr uint16_t  kNativePortH         = 480U;

constexpr uint8_t   kMaxHwTouchSlots     = 10U;  // ST7123 0x0009 supports up to 10 slots
constexpr uint8_t   kMaxCachedTouchPts   = 5U;
constexpr uint32_t  kTouchPollIntervalMs = 15UL; // Match ST7123 ~60-70 Hz scan period
constexpr uint32_t  kExplicitLiftHoldMs  = 35UL; // Bridge 1-frame dropout during fast swipes
constexpr uint32_t  kIdleWatchdogLiftMs  = 75UL; // Clean release after ~5 silent scan frames
constexpr uint32_t  kRepressCooldownMs   = 55UL; // Block lift-off capacitance bounce

spi_device_handle_t s_qspiDev            = nullptr;
uint16_t*           s_dmaChunk           = nullptr;
constexpr size_t    kDmaChunkPx          = 480U * 20U; // 19,200 B internal DMA bounce

bool                s_blAttached         = false;
uint8_t             s_bl255              = 0;
bool                s_sdMounted          = false;
bool                s_flip180            = false;

SemaphoreHandle_t   s_touchMutex         = nullptr;
bool                s_touchReady         = false;
uint8_t             s_touchMaxPts        = 5;
uint16_t            s_rawMaxX            = 320;
uint16_t            s_rawMaxY            = 480;

uint32_t            s_lastPollMs         = 0;
uint32_t            s_lastActiveMs       = 0;
uint32_t            s_lastReleaseMs      = 0;
uint8_t             s_emptyCoordStreak   = 0;
uint8_t             s_latchedPts         = 0;
int16_t             s_latchedX[kMaxCachedTouchPts] = {};
int16_t             s_latchedY[kMaxCachedTouchPts] = {};

bool st7123Read16(uint16_t reg, uint8_t* dst, size_t len) {
  for (uint8_t attempt = 0; attempt < 2; ++attempt) {
    Wire.beginTransmission(es3c35p::kTouchAddr);
    Wire.write(static_cast<uint8_t>(reg >> 8));
    Wire.write(static_cast<uint8_t>(reg & 0xFF));
    const bool sendStop = (attempt == 1);
    if (Wire.endTransmission(sendStop) != 0) continue;
    if (Wire.requestFrom(es3c35p::kTouchAddr, len) == len) {
      for (size_t i = 0; i < len; ++i) {
        dst[i] = static_cast<uint8_t>(Wire.read());
      }
      return true;
    }
  }
  return false;
}

bool initSt7123Touch() {
  if (!s_touchMutex) {
    s_touchMutex = xSemaphoreCreateMutex();
  }

  pinMode(es3c35p::kPinTouchRst, OUTPUT);
  pinMode(es3c35p::kPinTouchInt, INPUT_PULLUP); // Polled level input; no ISR flash contention
  digitalWrite(es3c35p::kPinTouchRst, LOW);
  delay(20);
  digitalWrite(es3c35p::kPinTouchRst, HIGH);
  delay(100);

  Wire.begin(es3c35p::kPinI2cSda, es3c35p::kPinI2cScl, 400000UL);

  s_touchReady       = false;
  s_latchedPts       = 0;
  s_emptyCoordStreak = 0;
  s_lastPollMs       = 0;

  for (uint8_t tries = 0; tries < 5; ++tries) {
    Wire.beginTransmission(es3c35p::kTouchAddr);
    if (Wire.endTransmission() == 0) {
      uint8_t status = 0;
      uint8_t caps[5] = {};
      (void)st7123Read16(0x0001, &status, 1);
      if (st7123Read16(0x0005, caps, sizeof(caps))) {
        const uint16_t mx = static_cast<uint16_t>(((caps[0] & 0x3FU) << 8) | caps[1]);
        const uint16_t my = static_cast<uint16_t>(((caps[2] & 0x3FU) << 8) | caps[3]);
        if (mx >= 160U && mx <= 4096U) s_rawMaxX = mx;
        if (my >= 160U && my <= 4096U) s_rawMaxY = my;
        if (caps[4] >= 1U && caps[4] <= kMaxHwTouchSlots) s_touchMaxPts = caps[4];
      }
      s_touchReady = true;
      return true;
    }
    delay(40);
  }
  return false;
}

// Send 1-wire ST77922 QSPI register command: [0x02, 0x00, reg, 0x00] + args[0..len-1]
void st77922Cmd(uint8_t reg, const uint8_t* args = nullptr, uint8_t len = 0) {
  if (!s_qspiDev) return;
  spi_transaction_ext_t ext = {};
  ext.base.flags     = SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
  ext.command_bits   = 8;
  ext.address_bits   = 24;
  ext.base.cmd       = 0x02;
  ext.base.addr      = (static_cast<uint64_t>(reg) << 8);
  ext.base.length    = static_cast<size_t>(len) * 8U;
  ext.base.tx_buffer = (len > 0) ? args : nullptr;
  spi_device_polling_transmit(s_qspiDev, &ext.base);
}

// Send 4-wire ST77922 QSPI pixel continuation burst: [0x32, 0x00, 0x3C, 0x00] + QIO pixels
void st77922WritePixelsQio(const uint16_t* dmaPixels, size_t pixelCount) {
  if (!s_qspiDev || !dmaPixels || pixelCount == 0U) return;
  spi_transaction_ext_t ext = {};
  ext.base.flags     = SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
  ext.command_bits   = 8;
  ext.address_bits   = 24;
  ext.base.cmd       = 0x32;
  ext.base.addr      = 0x003C00ULL;
  ext.base.length    = pixelCount * 16U;
  ext.base.tx_buffer = dmaPixels;
  spi_device_polling_transmit(s_qspiDev, &ext.base);
}

// Latch native 320x480 portrait GRAM window and reset GRAM write cursor with 0x2C (RAMWR)
void st77922SetPortraitWindowLocked(uint16_t px0, uint16_t py0, uint16_t px1, uint16_t py1) {
  const uint8_t ca[4] = {
    static_cast<uint8_t>(px0 >> 8), static_cast<uint8_t>(px0 & 0xFF),
    static_cast<uint8_t>(px1 >> 8), static_cast<uint8_t>(px1 & 0xFF)
  };
  const uint8_t ra[4] = {
    static_cast<uint8_t>(py0 >> 8), static_cast<uint8_t>(py0 & 0xFF),
    static_cast<uint8_t>(py1 >> 8), static_cast<uint8_t>(py1 & 0xFF)
  };
  st77922Cmd(0x2A, ca, 4);
  st77922Cmd(0x2B, ra, 4);
  st77922Cmd(0x2C);
}

bool initSt77922Qspi() {
  spi_bus_config_t buscfg = {};
  buscfg.sclk_io_num     = es3c35p::kPinLcdSck;
  buscfg.data0_io_num    = es3c35p::kPinLcdD0;
  buscfg.data1_io_num    = es3c35p::kPinLcdD1;
  buscfg.data2_io_num    = es3c35p::kPinLcdD2;
  buscfg.data3_io_num    = es3c35p::kPinLcdD3;
  buscfg.max_transfer_sz = static_cast<int>(kDmaChunkPx * sizeof(uint16_t) + 64U);
  buscfg.flags           = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;

  if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
    return false;
  }

  spi_device_interface_config_t devcfg = {};
  devcfg.clock_speed_hz = static_cast<int>(es3c35p::kQspiHz);
  devcfg.mode           = 0;
  devcfg.spics_io_num   = es3c35p::kPinLcdCs;
  devcfg.queue_size     = 4;
  devcfg.flags          = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY;

  if (spi_bus_add_device(SPI2_HOST, &devcfg, &s_qspiDev) != ESP_OK) {
    s_qspiDev = nullptr;
    return false;
  }

  if (!s_dmaChunk) {
    s_dmaChunk = static_cast<uint16_t*>(
        heap_caps_malloc(kDmaChunkPx * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  }

  struct InitCmd { uint8_t reg, len, delayMs, data[16]; };
  static const InitCmd kSt77922Init[] = {
    {0x01,  0, 120, {}},
    {0xF1,  1,   0, {0x00}},
    {0x60,  3,   0, {0x00, 0x00, 0x00}},
    {0x65,  1,   0, {0x80}},
    {0x79,  1,   0, {0x06}},
    {0x7B,  3,   0, {0x00, 0x08, 0x08}},
    {0x80, 11,   0, {0x55, 0x62, 0x2F, 0x17, 0xF0, 0x52, 0x70, 0xD2, 0x52, 0x62, 0xEA}},
    {0x81,  4,   0, {0x26, 0x52, 0x72, 0x27}},
    {0x84,  2,   0, {0x92, 0x25}},
    {0x87,  6,   0, {0x10, 0x10, 0x58, 0x00, 0x02, 0x3A}},
    {0x88, 15,   0, {0x00, 0x00, 0x2C, 0x10, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x06}},
    {0x89,  3,   0, {0x00, 0x00, 0x00}},
    {0x8A, 11,   0, {0x13, 0x00, 0x2C, 0x00, 0x00, 0x2C, 0x10, 0x10, 0x00, 0x3E, 0x19}},
    {0x8B,  9,   0, {0x15, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x97, 0x8E}},
    {0x8C, 13,   0, {0x1D, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x50, 0x0F, 0x01, 0xC5, 0x12, 0x09}},
    {0x8D,  1,   0, {0x0C}},
    {0x8E,  6,   0, {0x33, 0x01, 0x0C, 0x13, 0x01, 0x01}},
    {0xB3,  2,   0, {0x00, 0x30}},
    {0xF1,  1,   0, {0x00}},
    {0x71,  1,   0, {0xD0}},
    {0x66,  2,   0, {0x02, 0x3F}},
    {0xBE,  3,   0, {0x26, 0x00, 0x9D}},
    {0x70, 12,   0, {0x01, 0xA0, 0x11, 0x40, 0xE0, 0x00, 0x11, 0x69, 0x11, 0x00, 0x00, 0x1A}},
    {0x90,  9,   0, {0x04, 0x04, 0x55, 0x74, 0x00, 0x40, 0x43, 0x27, 0x27}},
    {0x91,  9,   0, {0x04, 0x04, 0x55, 0x75, 0x00, 0x40, 0x42, 0x27, 0x27}},
    {0x92, 10,   0, {0x04, 0x44, 0x55, 0xC0, 0x06, 0x00, 0x07, 0x05, 0x90, 0x27}},
    {0x93, 10,   0, {0x04, 0x43, 0x11, 0x00, 0x00, 0x00, 0x00, 0x05, 0x90, 0x27}},
    {0x94,  6,   0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x95,  5,   0, {0x96, 0x16, 0x00, 0x00, 0xFF}},
    {0x96, 12,   0, {0x44, 0x53, 0x03, 0x12, 0x23, 0x24, 0x06, 0x05, 0x94, 0x27, 0x00, 0x44}},
    {0x97, 12,   0, {0x44, 0x53, 0x47, 0x56, 0x20, 0x20, 0x02, 0x01, 0x94, 0x27, 0x00, 0x44}},
    {0xBA,  5,   0, {0x55, 0x94, 0x2D, 0x94, 0x27}},
    {0x9A,  7,   0, {0x40, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00}},
    {0x9B,  7,   0, {0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00}},
    {0x9C, 13,   0, {0x5C, 0x12, 0x00, 0x00, 0x10, 0x12, 0x00, 0x00, 0x10, 0x02, 0x00, 0x00, 0x00}},
    {0x9D,  8,   0, {0x8A, 0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01}},
    {0x9E,  7,   0, {0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01}},
    {0xB4, 12,   0, {0x1D, 0x1C, 0x1E, 0x0B, 0x14, 0x02, 0x13, 0x09, 0x1E, 0x00, 0x1E, 0x10}},
    {0xB5, 12,   0, {0x1D, 0x1C, 0x1E, 0x0A, 0x15, 0x03, 0x11, 0x08, 0x1E, 0x01, 0x1E, 0x12}},
    {0xB6,  7,   0, {0x77, 0x77, 0x00, 0x0A, 0xFF, 0x0A, 0xFF}},
    {0x86, 14,   0, {0xCD, 0x04, 0xB1, 0x02, 0x58, 0x12, 0x58, 0x0C, 0x13, 0x01, 0xA5, 0x00, 0xA5, 0xA5}},
    {0xB7, 16,   0, {0x07, 0x0A, 0x0E, 0x06, 0x05, 0x03, 0x2B, 0x03, 0x03, 0x42, 0x07, 0x10, 0x10, 0x2E, 0x3F, 0x0D}},
    {0xB8, 16,   0, {0x07, 0x0A, 0x0D, 0x05, 0x05, 0x02, 0x2B, 0x02, 0x03, 0x42, 0x06, 0x10, 0x0F, 0x2E, 0x3F, 0x0D}},
    {0xB9,  2,   0, {0x23, 0x23}},
    {0xBF,  6,   0, {0x10, 0x14, 0x14, 0x0B, 0x0B, 0x0B}},
    {0xF2,  1,   0, {0x00}},
    {0x73,  5,   0, {0x04, 0xDA, 0x12, 0x54, 0x47}},
    {0x77,  5,   0, {0x6B, 0x5B, 0xFD, 0xC3, 0xC5}},
    {0x7A,  2,   0, {0x15, 0x27}},
    {0x7B,  2,   0, {0x04, 0x57}},
    {0x7E,  2,   0, {0x01, 0x0E}},
    {0xBF,  1,   0, {0x36}},
    {0xE3,  2,   0, {0x40, 0x40}},
    {0xF0,  1,   0, {0x00}},
    {0xD0,  1,   0, {0x00}},
    {0x2A,  4,   0, {0x00, 0x00, 0x01, 0x3F}},
    {0x2B,  4,   0, {0x00, 0x00, 0x01, 0xDF}},
    {0x3A,  1,   0, {0x01}},
    {0x36,  1,   0, {0x00}},
    {0x35,  1,   0, {0x01}},
    {0x21,  0,   0, {}},
    {0x11,  0, 120, {}},
    {0x29,  0,  20, {}},
  };

  spi_device_acquire_bus(s_qspiDev, portMAX_DELAY);
  for (size_t i = 0; i < sizeof(kSt77922Init) / sizeof(kSt77922Init[0]); ++i) {
    st77922Cmd(kSt77922Init[i].reg, kSt77922Init[i].data, kSt77922Init[i].len);
    if (kSt77922Init[i].delayMs > 0) delay(kSt77922Init[i].delayMs);
  }
  spi_device_release_bus(s_qspiDev);
  return (s_dmaChunk != nullptr);
}

} // namespace

bool boardHalInit() {
  static bool s_halInited = false;
  static bool s_halLcdOk  = false;
  if (s_halInited) return s_halLcdOk;
  s_halInited = true;

  gpio_hold_dis(static_cast<gpio_num_t>(es3c35p::kPinLcdBl));

  {
    Preferences p;
    if (p.begin("gd_hal", true)) {
      s_flip180 = p.getBool("flip180", false);
      p.end();
    }
  }

  pinMode(es3c35p::kPinAudioEn, OUTPUT);
  digitalWrite(es3c35p::kPinAudioEn, HIGH);

  boardHalSetBacklight255(0);
  const bool lcdOk = initSt77922Qspi();
  boardHalFillRect565(0, 0, GD_LCD_W, GD_LCD_H, 0x0000U);
  (void)initSt7123Touch();
  (void)boardHalEnsureSd();
  s_halLcdOk = lcdOk;
  return lcdOk;
}

bool boardHalEnsureSd() {
  if (s_sdMounted) return true;
  if (!SD_MMC.setPins(es3c35p::kPinSdClk, es3c35p::kPinSdCmd,
                      es3c35p::kPinSdD0, es3c35p::kPinSdD1,
                      es3c35p::kPinSdD2, es3c35p::kPinSdD3)) {
    return false;
  }
  if (!SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_HIGHSPEED, 12)) {
    return false;
  }
  s_sdMounted = (SD_MMC.cardType() != CARD_NONE);
  return s_sdMounted;
}

void boardHalUnmountSd() {
  if (s_sdMounted) {
    SD_MMC.end();
    s_sdMounted = false;
  }
}

bool boardHalSdMounted() {
  return s_sdMounted;
}

fs::FS& boardHalSdFs() {
  return SD_MMC;
}

void boardHalPushRect565(int16_t x, int16_t y, int16_t w, int16_t h, const uint16_t* be565) {
  if (!s_qspiDev || !s_dmaChunk || !be565 || w <= 0 || h <= 0) return;

  const int16_t srcStride = w;
  int16_t srcOffX = 0;
  int16_t srcOffY = 0;
  if (x < 0) { srcOffX = -x; w += x; x = 0; }
  if (y < 0) { srcOffY = -y; h += y; y = 0; }
  if ((x + w) > GD_LCD_W) w = GD_LCD_W - x;
  if ((y + h) > GD_LCD_H) h = GD_LCD_H - y;
  if (w <= 0 || h <= 0) return;

  const uint16_t* srcBase = be565 +
      static_cast<size_t>(srcOffY) * static_cast<size_t>(srcStride) +
      static_cast<size_t>(srcOffX);

  const uint16_t pw  = static_cast<uint16_t>(h);
  const uint16_t ph  = static_cast<uint16_t>(w);
  const uint16_t px0 = s_flip180 ? static_cast<uint16_t>((kNativePortW - 1U) - (y + h - 1))
                                 : static_cast<uint16_t>(y);
  const uint16_t px1 = static_cast<uint16_t>(px0 + pw - 1U);
  const uint16_t py0 = s_flip180 ? static_cast<uint16_t>(x)
                                 : static_cast<uint16_t>((kNativePortH - 1U) - (x + w - 1));
  const uint16_t py1 = static_cast<uint16_t>(py0 + ph - 1U);

  const uint16_t maxBatchRows = static_cast<uint16_t>(kDmaChunkPx / pw);

  spi_device_acquire_bus(s_qspiDev, portMAX_DELAY);
  st77922SetPortraitWindowLocked(px0, py0, px1, py1);

  uint16_t r0 = 0;
  while (r0 < ph) {
    const uint16_t batchRows = ((ph - r0) > maxBatchRows) ? maxBatchRows : static_cast<uint16_t>(ph - r0);
    uint16_t* dst = s_dmaChunk;

    if (!s_flip180) {
      for (uint16_t r = 0; r < batchRows; ++r) {
        const uint16_t sx = static_cast<uint16_t>((w - 1) - (r0 + r));
        const uint16_t* colPtr = srcBase + sx;
        for (uint16_t c = 0; c < pw; ++c) {
          dst[c] = *colPtr;
          colPtr += srcStride;
        }
        dst += pw;
      }
    } else {
      const size_t lastRowOff = static_cast<size_t>(h - 1) * static_cast<size_t>(srcStride);
      for (uint16_t r = 0; r < batchRows; ++r) {
        const uint16_t sx = static_cast<uint16_t>(r0 + r);
        const uint16_t* colPtr = srcBase + lastRowOff + sx;
        for (uint16_t c = 0; c < pw; ++c) {
          dst[c] = *colPtr;
          colPtr -= srcStride;
        }
        dst += pw;
      }
    }

    st77922WritePixelsQio(s_dmaChunk, static_cast<size_t>(batchRows) * static_cast<size_t>(pw));
    r0 = static_cast<uint16_t>(r0 + batchRows);
  }
  spi_device_release_bus(s_qspiDev);
}

void boardHalFillRect565(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t be565Color) {
  if (!s_qspiDev || !s_dmaChunk || w <= 0 || h <= 0) return;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if ((x + w) > GD_LCD_W) w = GD_LCD_W - x;
  if ((y + h) > GD_LCD_H) h = GD_LCD_H - y;
  if (w <= 0 || h <= 0) return;

  const uint16_t pw  = static_cast<uint16_t>(h);
  const uint16_t ph  = static_cast<uint16_t>(w);
  const uint16_t px0 = s_flip180 ? static_cast<uint16_t>((kNativePortW - 1U) - (y + h - 1))
                                 : static_cast<uint16_t>(y);
  const uint16_t px1 = static_cast<uint16_t>(px0 + pw - 1U);
  const uint16_t py0 = s_flip180 ? static_cast<uint16_t>(x)
                                 : static_cast<uint16_t>((kNativePortH - 1U) - (x + w - 1));
  const uint16_t py1 = static_cast<uint16_t>(py0 + ph - 1U);

  const size_t totalPx = static_cast<size_t>(pw) * static_cast<size_t>(ph);
  const size_t fillPx  = (totalPx < kDmaChunkPx) ? totalPx : kDmaChunkPx;
  for (size_t i = 0; i < fillPx; ++i) {
    s_dmaChunk[i] = be565Color;
  }

  spi_device_acquire_bus(s_qspiDev, portMAX_DELAY);
  st77922SetPortraitWindowLocked(px0, py0, px1, py1);

  size_t rem = totalPx;
  while (rem > 0U) {
    const size_t chunkPx = (rem > fillPx) ? fillPx : rem;
    st77922WritePixelsQio(s_dmaChunk, chunkPx);
    rem -= chunkPx;
  }
  spi_device_release_bus(s_qspiDev);
}

void boardHalSetBacklight255(uint8_t level0to255) {
  if (!s_blAttached) {
    s_blAttached = ledcAttach(es3c35p::kPinLcdBl, 20000, 10);
  }
  if (s_blAttached) {
    const uint32_t duty = (1023UL * level0to255 + 127UL) / 255UL;
    ledcWrite(es3c35p::kPinLcdBl, duty);
  }
  s_bl255 = level0to255;
}

uint8_t boardHalGetBacklight255() {
  return s_bl255;
}

void boardHalSetBacklight(uint8_t pct0to100) {
  if (pct0to100 > 100U) pct0to100 = 100U;
  boardHalSetBacklight255(static_cast<uint8_t>((255UL * pct0to100 + 50UL) / 100UL));
}

uint8_t boardHalGetBacklight() {
  return static_cast<uint8_t>((100UL * s_bl255 + 127UL) / 255UL);
}

void boardHalSetPanelSleep(bool sleep) {
  if (!s_qspiDev) return;
  spi_device_acquire_bus(s_qspiDev, portMAX_DELAY);
  if (sleep) {
    st77922Cmd(0x28);
    delay(20);
    st77922Cmd(0x10);
  } else {
    st77922Cmd(0x11);
    delay(120);
    st77922Cmd(0x29);
  }
  spi_device_release_bus(s_qspiDev);
}

void boardHalSetLandscapeFlip(bool flip180) {
  if (s_flip180 == flip180) return;
  s_flip180 = flip180;
  Preferences p;
  if (p.begin("gd_hal", false)) {
    p.putBool("flip180", s_flip180);
    p.end();
  }
}

bool boardHalGetLandscapeFlip() {
  return s_flip180;
}

uint8_t boardHalReadTouchPoints(int16_t* outX, int16_t* outY, uint8_t maxPts) {
  if (!s_touchReady || !outX || !outY || maxPts == 0U) return 0U;

  bool locked = false;
  if (s_touchMutex) {
    locked = (xSemaphoreTake(s_touchMutex, pdMS_TO_TICKS(25)) == pdTRUE);
    if (!locked) {
      const uint8_t fallbackPts = (s_latchedPts < maxPts) ? s_latchedPts : maxPts;
      for (uint8_t i = 0; i < fallbackPts; ++i) {
        outX[i] = s_latchedX[i];
        outY[i] = s_latchedY[i];
      }
      return fallbackPts;
    }
  }

  const uint32_t now         = millis();
  const uint32_t elapsedPoll = now - s_lastPollMs;
  const bool     intLow      = (digitalRead(es3c35p::kPinTouchInt) == LOW);
  const bool     shouldPoll  = (s_lastPollMs == 0U) ||
                               (elapsedPoll >= kTouchPollIntervalMs) ||
                               (intLow && elapsedPoll >= 6UL);

  if (shouldPoll) {
    s_lastPollMs = now;

    const uint8_t hwPts = (s_touchMaxPts >= 1U && s_touchMaxPts <= kMaxHwTouchSlots)
                              ? s_touchMaxPts : 5U;
    const uint8_t totalBytes = static_cast<uint8_t>(4U + hwPts * 7U);
    uint8_t buf[4U + kMaxHwTouchSlots * 7U] = {};

    if (st7123Read16(0x0010, buf, totalBytes)) {
      const bool hasCoordReport = ((buf[0] & 0x08U) != 0U);
      if (hasCoordReport) {
        int16_t parsedX[kMaxCachedTouchPts] = {};
        int16_t parsedY[kMaxCachedTouchPts] = {};
        uint8_t found = 0U;

        for (uint8_t i = 0; i < hwPts && found < kMaxCachedTouchPts; ++i) {
          const uint8_t* p = buf + 4U + i * 7U;
          if ((p[0] & 0x80U) != 0U && p[0] != 0xFFU) {
            const uint16_t rx = static_cast<uint16_t>(((p[0] & 0x3FU) << 8) | p[1]);
            const uint16_t ry = static_cast<uint16_t>(((p[2] & 0x3FU) << 8) | p[3]);
            const int32_t px = (s_rawMaxX > 0 && s_rawMaxX != 320)
                                   ? ((static_cast<int32_t>(rx) * 320) / s_rawMaxX) : rx;
            const int32_t py = (s_rawMaxY > 0 && s_rawMaxY != 480)
                                   ? ((static_cast<int32_t>(ry) * 480) / s_rawMaxY) : ry;
            int32_t lx = s_flip180 ? py : (479 - py);
            int32_t ly = s_flip180 ? (319 - px) : px;
            if (lx < 0) lx = 0; else if (lx >= GD_LCD_W) lx = GD_LCD_W - 1;
            if (ly < 0) ly = 0; else if (ly >= GD_LCD_H) ly = GD_LCD_H - 1;
            parsedX[found] = static_cast<int16_t>(lx);
            parsedY[found] = static_cast<int16_t>(ly);
            found++;
          }
        }

        if (found > 0U) {
          // Block immediate post-release capacitance bounce
          if (s_latchedPts > 0U || s_lastReleaseMs == 0U || (now - s_lastReleaseMs) >= kRepressCooldownMs) {
            // 2-pixel deadband on held contact to keep stationary taps steady
            if (s_latchedPts > 0U) {
              const int16_t dx = static_cast<int16_t>(parsedX[0] - s_latchedX[0]);
              const int16_t dy = static_cast<int16_t>(parsedY[0] - s_latchedY[0]);
              if (dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2) {
                parsedX[0] = s_latchedX[0];
                parsedY[0] = s_latchedY[0];
              }
            }
            s_latchedPts = found;
            for (uint8_t i = 0; i < found; ++i) {
              s_latchedX[i] = parsedX[i];
              s_latchedY[i] = parsedY[i];
            }
            s_lastActiveMs     = now;
            s_emptyCoordStreak = 0U;
          }
        } else if (s_latchedPts > 0U) {
          // Explicit 0-finger report: confirm across 2 empty reports or 35 ms so drags never break
          s_emptyCoordStreak++;
          if (s_emptyCoordStreak >= 2U || (now - s_lastActiveMs) >= kExplicitLiftHoldMs) {
            s_latchedPts       = 0U;
            s_emptyCoordStreak = 0U;
            s_lastReleaseMs    = now;
          }
        }
      } else if (s_latchedPts > 0U) {
        // with_coord == 0 between 60 Hz scan ticks: keep latched state until 75 ms of total silence
        if ((now - s_lastActiveMs) >= kIdleWatchdogLiftMs) {
          s_latchedPts       = 0U;
          s_emptyCoordStreak = 0U;
          s_lastReleaseMs    = now;
        }
      }
    } else if (s_latchedPts > 0U && (now - s_lastActiveMs) >= kIdleWatchdogLiftMs) {
      s_latchedPts       = 0U;
      s_emptyCoordStreak = 0U;
      s_lastReleaseMs    = now;
    }
  }

  const uint8_t retPts = (s_latchedPts < maxPts) ? s_latchedPts : maxPts;
  for (uint8_t i = 0; i < retPts; ++i) {
    outX[i] = s_latchedX[i];
    outY[i] = s_latchedY[i];
  }

  if (locked) {
    xSemaphoreGive(s_touchMutex);
  }
  return retPts;
}

uint8_t boardHalLastTouchId(uint8_t idx) {
  return idx;
}

bool boardHalReadTouch(int16_t& outX, int16_t& outY) {
  return boardHalReadTouchPoints(&outX, &outY, 1U) > 0U;
}

const char* boardHalName() {
  return "ES3C35P-S3-3.5";
}

const char* boardHalTouchName() {
  return s_touchReady ? "ST7123 (0x55)" : "NONE";
}

bool boardHalPmicReady() {
  return true;
}

bool boardHalTouchReady() {
  return s_touchReady;
}

void boardHalLatchBacklightLowForReboot() {
  boardHalSetBacklight255(0);
  pinMode(es3c35p::kPinLcdBl, OUTPUT);
  digitalWrite(es3c35p::kPinLcdBl, LOW);
  gpio_hold_en(static_cast<gpio_num_t>(es3c35p::kPinLcdBl));
}

bool boardHalI2cProbe7(uint8_t addr7) {
  if (!s_touchReady) return false;
  const bool locked = (s_touchMutex != nullptr) && (xSemaphoreTake(s_touchMutex, pdMS_TO_TICKS(50)) == pdTRUE);
  Wire.beginTransmission(addr7);
  const bool ok = (Wire.endTransmission() == 0);
  if (locked) xSemaphoreGive(s_touchMutex);
  return ok;
}

bool boardHalI2cWriteReg8(uint8_t addr7, uint8_t reg, uint8_t val) {
  if (!s_touchReady) return false;
  const bool locked = (s_touchMutex != nullptr) && (xSemaphoreTake(s_touchMutex, pdMS_TO_TICKS(50)) == pdTRUE);
  Wire.beginTransmission(addr7);
  Wire.write(reg);
  Wire.write(val);
  const bool ok = (Wire.endTransmission() == 0);
  if (locked) xSemaphoreGive(s_touchMutex);
  return ok;
}

bool boardHalI2cReadReg8(uint8_t addr7, uint8_t reg, uint8_t* dst, size_t len) {
  if (!s_touchReady || !dst || len == 0U) return false;
  const bool locked = (s_touchMutex != nullptr) && (xSemaphoreTake(s_touchMutex, pdMS_TO_TICKS(50)) == pdTRUE);
  Wire.beginTransmission(addr7);
  Wire.write(reg);
  bool ok = (Wire.endTransmission(false) == 0);
  if (ok && Wire.requestFrom(addr7, len) == len) {
    for (size_t i = 0; i < len; ++i) {
      dst[i] = static_cast<uint8_t>(Wire.read());
    }
  } else {
    ok = false;
  }
  if (locked) xSemaphoreGive(s_touchMutex);
  return ok;
}

bool boardHalReprobeSdNow() {
  return boardHalEnsureSd();
}

size_t boardHalSdReadChunked(fs::File& f, uint8_t* dst, size_t len) {
  if (!f || !dst || len == 0U) return 0U;
  return f.read(dst, len);
}

size_t boardHalSdWriteChunked(fs::File& f, const uint8_t* src, size_t len) {
  if (!f || !src || len == 0U) return 0U;
  return f.write(src, len);
}

#endif // CONFIG_IDF_TARGET_ESP32S3
