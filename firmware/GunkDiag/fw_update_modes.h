/*
 * GunkDiag(TM) - ICM67 SD Firmware Update & UART-C ROM Download Bootloader
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_FW_UPDATE_MODES_H_
#define GUNKDIAG_FW_UPDATE_MODES_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "ui_theme.h"

#if defined(CONFIG_IDF_TARGET_ESP32P4)
  #define S3_FW_SD_IMAGE_PATH "/FIRMWARE/gunkdiag_p4.bin"
#else
  #define S3_FW_SD_IMAGE_PATH "/FIRMWARE/gunkdiag.bin"
#endif

#define GD_FW_SD_FALLBACK_PATH "/FIRMWARE/gunkdiag.bin"

// Scans 4-bit SD_MMC (boardHalEnsureSd()) for /FIRMWARE/gunkdiag_p4.bin (fallback /FIRMWARE/gunkdiag.bin),
// verifies ESP image magic 0xE9, target chip ID, segment count, and valid OTA partition size.
// Fills badge/status msg ("READY (X.X MB)" or "NO FILE" / exact error) and optional resolved path.
bool s3FwSdImageCheck(uint32_t& sizeOut, char* msg, size_t msgCap);
bool gdFwSdBadgeCheck(char* badgeOut, size_t badgeCap, char* detailOut = nullptr, size_t detailCap = 0U);

// Asserts ICM_HB_FLG_FLASH_SAFE, displays "UART-C DOWNLOAD MODE ACTIVE — READY FOR ESPTOOL / IDE",
// unmounts SD_MMC, flushes LCD (120 ms), and reboots into ESP32-P4 / ESP32-S3 ROM Download Bootloader.
void s3FwEnterUsbDownloadMode(const UiThemePalette& pal);

// Asserts ICM_HB_FLG_FLASH_SAFE, locks touch navigation, streams 16 KB PSRAM chunks into Update.h,
// renders a 480x320 Matte progress bar (0..100%), verifies Update.end(true), unmounts SD_MMC, and restarts.
void s3FwRunSdUpdate(const UiThemePalette& pal);

#endif // GUNKDIAG_FW_UPDATE_MODES_H_
