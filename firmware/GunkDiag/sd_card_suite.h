/*
 * GunkDiag(TM) - Unified SD Card Hub, Raw SD_MMC USB Drive & Wi-Fi File Host
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_SD_CARD_SUITE_H_
#define GUNKDIAG_SD_CARD_SUITE_H_

#include <Arduino.h>
#include <stdint.h>
#include "handheld_disabled_stubs.h"

struct GdSdCardStats {
    bool     mounted;
    char     typeLabel[12];
    uint64_t cardBytes;
    uint64_t totalBytes;
    uint64_t usedBytes;
    bool     hasWis;
    bool     hasDiag;
    bool     hasTech2;
    bool     hasFlasher;
    bool     hasTcm;
    char     packsBadge[20];
    char     packsDetail[64];
};

struct GdWifiConfig {
    bool apMode;         // true = Direct Hotspot (GunkDiag-SD @ 192.168.4.1), false = Router STA (with AP fallback)
    bool useStaticIp;    // STA static IP toggle
    char ssid[33];
    char pass[65];
    char staticIp[16];
    char gateway[16];
    char subnet[16];
};

enum GdWifiKbdField : uint8_t {
    GD_KBD_SSID      = 0,
    GD_KBD_PASS      = 1,
    GD_KBD_STATIC_IP = 2,
    GD_KBD_GATEWAY   = 3
};

void gdSdRefreshStats(bool forceRemount = false);
const GdSdCardStats& gdSdGetStats();

void gdWifiLoadConfig();
void gdWifiSaveConfig();
GdWifiConfig& gdWifiCfg();
bool gdWifiImportFromSdFile(char* msgOut, size_t msgCap);
void gdWifiResetDefaults();

void     gdWifiKbdOpen(GdWifiKbdField field);
void     sdCardDrawWifiKbdScreen(const UsbSdUiDrawArgs& args, uint32_t nowMs);
bool     sdCardTapWifiKbdScreen(int16_t x, int16_t y); // returns true when keyboard should popScreen()
uint32_t sdCardWifiKbdUiHash(uint32_t nowMs);

// Standalone boot runners (never return; hard-disable USB/Wi-Fi and soft-reboot back to SD Card menu)
void sdCardUsbMscStandaloneRun();
void sdCardWifiHostStandaloneRun();

#endif // GUNKDIAG_SD_CARD_SUITE_H_