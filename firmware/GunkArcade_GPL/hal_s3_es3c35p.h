/*
 * GunkDiag(TM) - Minimal Hardware HAL for ES3C35P ESP32-S3 3.5" QSPI Handheld
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Hardware map (batteryless 5V USB operation):
 *  - ST77922 QSPI (480x320 landscape):
 *      * SCK=12, D0..D3=11,13,14,9, CS=10, BL=41
 *  - ST7123 Capacitive Touch (I2C 0x55):
 *      * SDA=38, SCL=39, INT=47, RST=48
 *  - 4-bit SDMMC:
 *      * CLK=5, CMD=4, D0..D3=6,7,2,3
 *  - Native USB OTG Host:
 *      * D-=GPIO19, D+=GPIO20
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
