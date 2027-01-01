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
#ifndef GUNKDIAG_HAL_S3_ES3C35P_H_
#define GUNKDIAG_HAL_S3_ES3C35P_H_

#include <Arduino.h>
#include <stdint.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3)

namespace es3c35p {

inline constexpr int kPinLcdCs    = 10;
inline constexpr int kPinLcdSck   = 12;
inline constexpr int kPinLcdD0    = 11;
inline constexpr int kPinLcdD1    = 13;
inline constexpr int kPinLcdD2    = 14;
inline constexpr int kPinLcdD3    = 9;
inline constexpr int kPinLcdBl    = 41;
inline constexpr uint32_t kQspiHz = 40000000UL;

inline constexpr int kPinI2cSda   = 38;
inline constexpr int kPinI2cScl   = 39;
inline constexpr int kPinTouchInt = 47;
inline constexpr int kPinTouchRst = 48;
inline constexpr uint8_t kTouchAddr = 0x55; // ST7123

inline constexpr int kPinSdClk    = 5;
inline constexpr int kPinSdCmd    = 4;
inline constexpr int kPinSdD0     = 6;
inline constexpr int kPinSdD1     = 7;
inline constexpr int kPinSdD2     = 2;
inline constexpr int kPinSdD3     = 3;

inline constexpr int kPinAudioEn  = 1; // ES8311 PA_EN (active LOW -> hold HIGH to mute)

} // namespace es3c35p

#endif // CONFIG_IDF_TARGET_ESP32S3
#endif // GUNKDIAG_HAL_S3_ES3C35P_H_
