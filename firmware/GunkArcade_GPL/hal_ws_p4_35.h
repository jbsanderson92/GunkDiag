/*
 * GunkDiag(TM) - Minimal Hardware HAL for Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Hardware map (batteryless 5V USB operation):
 *  - Onboard ESP32-C6 reset: GPIO54 held LOW (power save), Speaker PA GPIO53 held LOW
 *  - I2C0 (400 kHz): SDA=GPIO7, SCL=GPIO8
 *      * AXP2101 PMIC @ 0x34 (batteryless 5V USB, 2A VBUS limit, LCD/system rails, OTG 5V VBUS)
 *      * TCA9554 IO Expander @ 0x20 (probed & configured when populated for LCD RST/CS/BL/VBUS)
 *      * FT6336 @ 0x38 (with GT911 @ 0x5D/0x14 fallback), TP_RST=GPIO50, TP_INT=GPIO29
 *  - ST7796 80 MHz SPI2 DMA (480x320 landscape):
 *      * MOSI=GPIO20, SCLK=GPIO21, CS=GPIO23, DC=GPIO26, RST=GPIO27, BL=GPIO28
 *  - 4-bit SDIO 3.0 MicroSD (LDO_VO4 ch4 + Q1 gate GPIO45=LOW):
 *      * CLK=GPIO43, CMD=GPIO44, D0..D3=GPIO39,40,41,42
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
