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
#ifndef GUNKDIAG_HAL_WS_P4_35_H_
#define GUNKDIAG_HAL_WS_P4_35_H_

#include <Arduino.h>
#include <stdint.h>

#if defined(CONFIG_IDF_TARGET_ESP32P4)

namespace ws_p4_35 {

inline constexpr int kPinC6Reset      = 54;
inline constexpr int kPinPaCtrl       = 53;

inline constexpr uint8_t kEs8311Addr  = 0x18;
inline constexpr int kPinI2sMclk      = 13;
inline constexpr int kPinI2sSclk      = 12;
inline constexpr int kPinI2sAsdout    = 11; // ES8311 ASDOUT -> ESP32-P4 I2S DIN
inline constexpr int kPinI2sLrck      = 10;
inline constexpr int kPinI2sDsdin     = 9;  // ES8311 DSDIN  <- ESP32-P4 I2S DOUT

inline constexpr int kPinI2cSda       = 7;
inline constexpr int kPinI2cScl       = 8;
inline constexpr int kPinTouchInt     = 29;
inline constexpr int kPinTouchRst     = 50;

inline constexpr int kPinLcdMosi      = 20;
inline constexpr int kPinLcdSclk      = 21;
inline constexpr int kPinLcdCs        = 23;
inline constexpr int kPinLcdDc        = 26;
inline constexpr int kPinLcdRst       = 27;
inline constexpr int kPinLcdBl        = 28;
inline constexpr uint32_t kLcdSpiHz   = 80000000UL;

inline constexpr int kPinSdClk        = 43;
inline constexpr int kPinSdCmd        = 44;
inline constexpr int kPinSdD0         = 39;
inline constexpr int kPinSdD1         = 40;
inline constexpr int kPinSdD2         = 41;
inline constexpr int kPinSdD3         = 42;
inline constexpr int kPinSdPwrGate    = 45; // Active-LOW AO3401 P-FET gate
inline constexpr int kSdLdoChannel    = 4;  // ESP32-P4 internal LDO_VO4

} // namespace ws_p4_35

// Explicit manual MicroSD mount/retry (uses slot-safe Slot 0 check so SDMMC Slot 1 BLE stays alive)
bool boardHalManualRetrySd();
// Authorizes SD_MMC unmount right before esp_restart() after BLE has disconnected
void boardHalAllowSdUnmountForReboot();

#endif // CONFIG_IDF_TARGET_ESP32P4
#endif // GUNKDIAG_HAL_WS_P4_35_H_
