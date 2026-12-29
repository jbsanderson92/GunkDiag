/*
 * GunkDiag(TM) - Unified "Set-Up Emu & Access" Provisioning Hub (XP -> Win11)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Mode 1: USB Thumb Drive Setup (ICM_BOOT_SETUP_EMU_USB)
 *   - Mounts 4 MB PSRAM GUNK_SETUP FAT16 drive when no MicroSD is inserted, OR
 *     mounts the full 4-bit MicroSD card when SD is present.
 *   - Pre-populates pure inbox cscript.exe //E:JScript + ADODB.Stream +
 *     Shell.Application EXTRACT.BAT (zero PowerShell / .NET required; works on
 *     Windows XP SP2/SP3 through Windows 11) that extracts TIS2000 / GlobalTIS /
 *     Tech2Win security slices (-> sec_nvs) and stream-copies 32 MB tech2.bin +
 *     eprom.bin into \tech2\ when MicroSD is inserted.
 *
 * Mode 2: Dual HTTP (Port 80) + HTTPS (Port 443) Wi-Fi Web Setup (ICM_BOOT_SETUP_EMU_WIFI)
 *   - Auto-detects User-Agent: serves pure HTML 4.01 + ES3 uploader to Windows XP
 *     / IE6-8 and a Modern Drag-and-Drop Dashboard to Win7-11 / macOS / mobile.
 *   - Stream-processes 32 MB tech2.bin, eprom.bin, dllsecurity.dll, and .jar
 *     uploads in 16 KB chunks (ROM miniz tinfl for .jar) -> builds sec_nvs in
 *     RAM while writing /tech2/tech2.bin straight to 4-bit SD_MMC when mounted!
 *   - Powers Wi-Fi RF off (WiFi.mode(WIFI_OFF) + GPIO54 LOW) on exit.
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

struct SetupEmuStatusInfo {
  bool     secNvsReady;
  bool     hasExtTables;
  uint16_t channelCount;
  uint32_t secNvsBytes;
  bool     sdMounted;
  bool     hasTech2Bin;
  bool     hasEpromBin;
  uint32_t tech2SizeMb;
  bool     spiffsBackupReady;
};

void setupEmuQueryStatus(SetupEmuStatusInfo& out);

// Standalone USB & Wi-Fi runners (soft-reboot cleanly back into SCR_SYS_SETUP_EMU_ACCESS)
void setupEmuUsbStandaloneRun();
void setupEmuWifiStandaloneRun();
