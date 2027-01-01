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
#ifndef GUNKDIAG_BOARD_HAL_H_
#define GUNKDIAG_BOARD_HAL_H_

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <stdint.h>

static constexpr int16_t GD_LCD_W     = 480;
static constexpr int16_t GD_LCD_H     = 320;
static constexpr int16_t GD_TOP_BAR_H = 28;

#if defined(CONFIG_IDF_TARGET_ESP32P4)
  #define GD_BOARD_IS_P4 1
  #define GD_BOARD_IS_S3 0
  #include "hal_ws_p4_35.h"
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  #define GD_BOARD_IS_P4 0
  #define GD_BOARD_IS_S3 1
  #include "hal_s3_es3c35p.h"
#else
  #error "GunkDiag requires ESP32-P4 (Waveshare 3.5) or ESP32-S3 (ES3C35P)"
#endif

bool        boardHalInit();
bool        boardHalEnsureSd();
bool        boardHalReprobeSdNow();
void        boardHalUnmountSd();
bool        boardHalSdMounted();
fs::FS&     boardHalSdFs();
size_t      boardHalSdReadChunked(fs::File& f, uint8_t* dst, size_t len);
size_t      boardHalSdWriteChunked(fs::File& f, const uint8_t* src, size_t len);
void        boardHalPushRect565(int16_t x, int16_t y, int16_t w, int16_t h, const uint16_t* be565);
void        boardHalFillRect565(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t be565Color);
void        boardHalSetBacklight(uint8_t pct0to100);
uint8_t     boardHalGetBacklight();
void        boardHalSetBacklight255(uint8_t level0to255);
uint8_t     boardHalGetBacklight255();
void        boardHalLatchBacklightLowForReboot();
void        boardHalSetPanelSleep(bool sleep);
void        boardHalSetLandscapeFlip(bool flip180);
bool        boardHalGetLandscapeFlip();
bool        boardHalTouchReady();
uint8_t     boardHalReadTouchPoints(int16_t* outX, int16_t* outY, uint8_t maxPts);
uint8_t     boardHalLastTouchId(uint8_t idx);
bool        boardHalReadTouch(int16_t& outX, int16_t& outY);
const char* boardHalName();
const char* boardHalTouchName();
bool        boardHalPmicReady();
bool        boardHalI2cProbe7(uint8_t addr7);
bool        boardHalI2cWriteReg8(uint8_t addr7, uint8_t reg, uint8_t val);
bool        boardHalI2cReadReg8(uint8_t addr7, uint8_t reg, uint8_t* dst, size_t len);

#endif // GUNKDIAG_BOARD_HAL_H_
