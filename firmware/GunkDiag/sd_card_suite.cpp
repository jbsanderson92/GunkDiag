/*
 * GunkDiag(TM) - Unified SD Card Hub, Raw SD_MMC USB Drive & Wi-Fi File Host
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "sd_card_suite.h"

#include "board_hal.h"
#include "boot_handoff.h"
#include "display_hw.h"
#include "gunkdong_ble_client.h"
#include "gunk_v245_handheld.h"
#include "p4_ota_vault_rx.h"
#include "games/game_boot.h"

#include <FS.h>
#include <LovyanGFX.hpp>
#include <Preferences.h>
#include <SD_MMC.h>
#include <Network.h>
#include <WebServer.h>
#include "esp_wifi.h"
#include <WiFi.h>
#include <atomic>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"

#if defined(SOC_USB_OTG_SUPPORTED) && SOC_USB_OTG_SUPPORTED && \
    defined(CONFIG_TINYUSB_ENABLED) && CONFIG_TINYUSB_ENABLED && \
    defined(CONFIG_TINYUSB_MSC_ENABLED) && CONFIG_TINYUSB_MSC_ENABLED
  #define GD_TINYUSB_MSC_OK 1
  #include <USB.h>
  #include <USBMSC.h>
#else
  #define GD_TINYUSB_MSC_OK 0
#endif

#ifndef GD_USB_GUARDS_GLOBAL
  #define GD_USB_GUARDS_GLOBAL 0
#endif

namespace {

static constexpr const char* kWifiNvsNs = "gd_wifi";

GdSdCardStats s_sdStats{};
bool          s_sdStatsLoaded = false;

GdWifiConfig  s_wifiCfg{};
bool          s_wifiLoaded = false;

// ---- On-Screen Touch QWERTY / IP Keypad State --------------------------------
struct WifiKbdState {
    GdWifiKbdField field      = GD_KBD_SSID;
    char           buf[65]{};
    uint8_t        len        = 0U;
    uint8_t        maxLen     = 32U;
    bool           shift      = false;
    bool           symbols    = false;
    bool           showPass   = false;
    bool           ipNumeric  = false;
    int16_t        bodyTopY   = 28;
    int16_t        bodyBotY   = 312;
    uint32_t       editSeq    = 1U;
    int8_t         flashRow   = -1;
    int8_t         flashCol   = -1;
    uint32_t       flashMs    = 0U;
};
WifiKbdState s_kbd{};

void copySafe(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0U) return;
    if (!src) src = "";
    strncpy(dst, src, cap - 1U);
    dst[cap - 1U] = '\0';
}

void trimStr(char* s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0U && (s[n - 1U] == ' ' || s[n - 1U] == '\t' || s[n - 1U] == '\r' || s[n - 1U] == '\n')) {
        s[--n] = '\0';
    }
    size_t i = 0U;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i > 0U) memmove(s, s + i, n - i + 1U);
}

void deriveGatewayFromIp(const char* ipStr, char* gwOut, size_t gwCap) {
    IPAddress ip;
    if (ip.fromString(ipStr)) {
        snprintf(gwOut, gwCap, "%u.%u.%u.1", ip[0], ip[1], ip[2]);
    } else {
        copySafe(gwOut, gwCap, "192.168.1.1");
    }
}

} // namespace

// =============================================================================
// 1. Live SD_MMC Stats & Installed Asset Inspector
// =============================================================================
void gdSdRefreshStats(bool forceRemount) {
    if (forceRemount) {
        boardHalUnmountSd();
    }
    memset(&s_sdStats, 0, sizeof(s_sdStats));
    if (!boardHalEnsureSd()) {
        copySafe(s_sdStats.typeLabel, sizeof(s_sdStats.typeLabel), "NO CARD");
        copySafe(s_sdStats.packsBadge, sizeof(s_sdStats.packsBadge), "NONE");
        copySafe(s_sdStats.packsDetail, sizeof(s_sdStats.packsDetail), "INSERT FAT32 MICROSD CARD");
        s_sdStatsLoaded = true;
        return;
    }

    const sdcard_type_t ct = SD_MMC.cardType();
    if (ct == CARD_NONE) {
        copySafe(s_sdStats.typeLabel, sizeof(s_sdStats.typeLabel), "NO CARD");
        copySafe(s_sdStats.packsBadge, sizeof(s_sdStats.packsBadge), "NONE");
        copySafe(s_sdStats.packsDetail, sizeof(s_sdStats.packsDetail), "INSERT FAT32 MICROSD CARD");
        s_sdStatsLoaded = true;
        return;
    }

    s_sdStats.mounted    = true;
    s_sdStats.cardBytes  = SD_MMC.cardSize();
    s_sdStats.totalBytes = SD_MMC.totalBytes();
    s_sdStats.usedBytes  = SD_MMC.usedBytes();

    const char* tName = (ct == CARD_SDHC) ? ((s_sdStats.cardBytes > 35000000000ULL) ? "SDXC" : "SDHC")
                      : (ct == CARD_SD)   ? "SDSC"
                      : (ct == CARD_MMC)  ? "MMC" : "SD";
    copySafe(s_sdStats.typeLabel, sizeof(s_sdStats.typeLabel), tName);

    s_sdStats.hasWis     = SD_MMC.exists("/wis/models.tsv");
    s_sdStats.hasDiag    = SD_MMC.exists("/saab_diag");
    s_sdStats.hasTech2   = SD_MMC.exists("/tech2/eprom.bin") || SD_MMC.exists("/tech2/EPROM.BIN");
    s_sdStats.hasFlasher = SD_MMC.exists("/FLASHER");
    s_sdStats.hasTcm     = SD_MMC.exists("/TCM_TUNES");

    uint8_t packCnt = 0U;
    if (s_sdStats.hasWis)     packCnt++;
    if (s_sdStats.hasDiag)    packCnt++;
    if (s_sdStats.hasTech2)   packCnt++;
    if (s_sdStats.hasFlasher) packCnt++;
    if (s_sdStats.hasTcm)     packCnt++;

    snprintf(s_sdStats.packsBadge, sizeof(s_sdStats.packsBadge), "%u/5 READY", static_cast<unsigned>(packCnt));
    snprintf(s_sdStats.packsDetail, sizeof(s_sdStats.packsDetail),
             "WIS:%s DIAG:%s 68K:%s CAL:%s TCM:%s",
             s_sdStats.hasWis ? "OK" : "--",
             s_sdStats.hasDiag ? "OK" : "--",
             s_sdStats.hasTech2 ? "OK" : "--",
             s_sdStats.hasFlasher ? "OK" : "--",
             s_sdStats.hasTcm ? "OK" : "--");
    s_sdStatsLoaded = true;
}

const GdSdCardStats& gdSdGetStats() {
    if (!s_sdStatsLoaded) {
        gdSdRefreshStats(false);
    }
    return s_sdStats;
}

// =============================================================================
// 2. Wi-Fi Configuration Store (NVS "gd_wifi", Zero Hardcoded Credentials)
// =============================================================================
void gdWifiResetDefaults() {
    memset(&s_wifiCfg, 0, sizeof(s_wifiCfg));
    s_wifiCfg.apMode      = false; // STA mode when SSID set; auto-falls back to GunkDiag-SD AP if blank/unreachable
    s_wifiCfg.useStaticIp = false;
    copySafe(s_wifiCfg.staticIp, sizeof(s_wifiCfg.staticIp), "192.168.1.200");
    copySafe(s_wifiCfg.gateway,  sizeof(s_wifiCfg.gateway),  "192.168.1.1");
    copySafe(s_wifiCfg.subnet,   sizeof(s_wifiCfg.subnet),   "255.255.255.0");
}

void gdWifiLoadConfig() {
    if (s_wifiLoaded) return;
    gdWifiResetDefaults();

    Preferences prefs;
    if (prefs.begin(kWifiNvsNs, true)) {
        s_wifiCfg.apMode      = prefs.getBool("ap_mode", false);
        s_wifiCfg.useStaticIp = prefs.getBool("static_en", false);
        prefs.getString("ssid", s_wifiCfg.ssid, sizeof(s_wifiCfg.ssid));
        prefs.getString("pass", s_wifiCfg.pass, sizeof(s_wifiCfg.pass));
        if (prefs.isKey("ip"))  prefs.getString("ip",  s_wifiCfg.staticIp, sizeof(s_wifiCfg.staticIp));
        if (prefs.isKey("gw"))  prefs.getString("gw",  s_wifiCfg.gateway,  sizeof(s_wifiCfg.gateway));
        if (prefs.isKey("sub")) prefs.getString("sub", s_wifiCfg.subnet,   sizeof(s_wifiCfg.subnet));
        prefs.end();
    }
    s_wifiLoaded = true;
}

void gdWifiSaveConfig() {
    Preferences prefs;
    if (prefs.begin(kWifiNvsNs, false)) {
        prefs.putBool("ap_mode",   s_wifiCfg.apMode);
        prefs.putBool("static_en", s_wifiCfg.useStaticIp);
        prefs.putString("ssid",    s_wifiCfg.ssid);
        prefs.putString("pass",    s_wifiCfg.pass);
        prefs.putString("ip",      s_wifiCfg.staticIp);
        prefs.putString("gw",      s_wifiCfg.gateway);
        prefs.putString("sub",     s_wifiCfg.subnet);
        prefs.end();
    }
    s_wifiLoaded = true;
}

GdWifiConfig& gdWifiCfg() {
    gdWifiLoadConfig();
    return s_wifiCfg;
}

bool gdWifiImportFromSdFile(char* msgOut, size_t msgCap) {
    gdWifiLoadConfig();
    if (!boardHalEnsureSd() || !SD_MMC.exists("/wifi.cfg")) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO /WIFI.CFG ON SD");
        return false;
    }
    File f = SD_MMC.open("/wifi.cfg", FILE_READ);
    if (!f) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "CANNOT OPEN /WIFI.CFG");
        return false;
    }

    char line[128];
    int  keysApplied = 0;
    while (f.available()) {
        const size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1U);
        line[n] = '\0';
        trimStr(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* k = line;
        char* v = eq + 1;
        trimStr(k);
        trimStr(v);
        if (strcasecmp(k, "ssid") == 0) {
            copySafe(s_wifiCfg.ssid, sizeof(s_wifiCfg.ssid), v);
            keysApplied++;
        } else if (strcasecmp(k, "pass") == 0 || strcasecmp(k, "password") == 0) {
            copySafe(s_wifiCfg.pass, sizeof(s_wifiCfg.pass), v);
            keysApplied++;
        } else if (strcasecmp(k, "mode") == 0) {
            s_wifiCfg.apMode = (strcasecmp(v, "ap") == 0 || strcasecmp(v, "hotspot") == 0);
            keysApplied++;
        } else if (strcasecmp(k, "ip") == 0) {
            if (strcasecmp(v, "dhcp") == 0 || strcasecmp(v, "auto") == 0) {
                s_wifiCfg.useStaticIp = false;
            } else {
                copySafe(s_wifiCfg.staticIp, sizeof(s_wifiCfg.staticIp), v);
                deriveGatewayFromIp(v, s_wifiCfg.gateway, sizeof(s_wifiCfg.gateway));
                s_wifiCfg.useStaticIp = true;
            }
            keysApplied++;
        } else if (strcasecmp(k, "gw") == 0 || strcasecmp(k, "gateway") == 0) {
            copySafe(s_wifiCfg.gateway, sizeof(s_wifiCfg.gateway), v);
            keysApplied++;
        }
    }
    f.close();
    if (keysApplied == 0) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "/WIFI.CFG EMPTY");
        return false;
    }
    gdWifiSaveConfig();
    if (msgOut && msgCap) snprintf(msgOut, msgCap, "IMPORTED /WIFI.CFG");
    return true;
}

// =============================================================================
// 3. Full-Screen 480x320 Touch QWERTY & Static-IP Keypad (SCR_SD_WIFI_KBD)
// =============================================================================
namespace {

static const char* const kQwertyLo[4] = {
    "1234567890",
    "qwertyuiop",
    "asdfghjkl<",
    "^#zxcvbnm."
};
static const char* const kQwertyHi[4] = {
    "1234567890",
    "QWERTYUIOP",
    "ASDFGHJKL<",
    "^#ZXCVBNM-"
};
static const char* const kQwertySym[4] = {
    "!@#$%^&*()",
    "-_=+[]{}\\|",
    ":;\"'<>,./<",
    "^#?~`+._-/"
};

// 4x4 grid for fast IPv4 entry ("192.168.1.222")
static const char* const kIpPad[4][4] = {
    { "1", "2", "3", "BKSP" },
    { "4", "5", "6", "."    },
    { "7", "8", "9", "CLR"  },
    { "192.168.", "0", ".1", "AUTO" }
};

const char* kbdTitleForField(GdWifiKbdField f) {
    switch (f) {
        case GD_KBD_SSID:      return "ENTER WI-FI SSID";
        case GD_KBD_PASS:      return "ENTER WI-FI PASSWORD";
        case GD_KBD_STATIC_IP: return "STATIC IP ADDRESS";
        case GD_KBD_GATEWAY:   return "GATEWAY IP ADDRESS";
        default:               return "INPUT";
    }
}

void kbdPushChar(char c) {
    if (s_kbd.len + 1U <= s_kbd.maxLen) {
        s_kbd.buf[s_kbd.len++] = c;
        s_kbd.buf[s_kbd.len]   = '\0';
        s_kbd.editSeq++;
    }
}

void kbdPushStr(const char* s) {
    while (s && *s) {
        if (s_kbd.len + 1U > s_kbd.maxLen) break;
        s_kbd.buf[s_kbd.len++] = *s++;
    }
    s_kbd.buf[s_kbd.len] = '\0';
    s_kbd.editSeq++;
}

void kbdBackspace() {
    if (s_kbd.len > 0U) {
        s_kbd.buf[--s_kbd.len] = '\0';
        s_kbd.editSeq++;
    }
}

void kbdClear() {
    s_kbd.len    = 0U;
    s_kbd.buf[0] = '\0';
    s_kbd.editSeq++;
}

bool kbdCommitField() {
    GdWifiConfig& cfg = gdWifiCfg();
    trimStr(s_kbd.buf);
    if (s_kbd.field == GD_KBD_SSID) {
        copySafe(cfg.ssid, sizeof(cfg.ssid), s_kbd.buf);
    } else if (s_kbd.field == GD_KBD_PASS) {
        copySafe(cfg.pass, sizeof(cfg.pass), s_kbd.buf);
    } else if (s_kbd.field == GD_KBD_STATIC_IP) {
        IPAddress testIp;
        if (s_kbd.buf[0] == '\0' || !testIp.fromString(s_kbd.buf)) {
            return false;
        }
        copySafe(cfg.staticIp, sizeof(cfg.staticIp), s_kbd.buf);
        deriveGatewayFromIp(cfg.staticIp, cfg.gateway, sizeof(cfg.gateway));
        cfg.useStaticIp = true;
    } else if (s_kbd.field == GD_KBD_GATEWAY) {
        IPAddress testGw;
        if (s_kbd.buf[0] == '\0' || !testGw.fromString(s_kbd.buf)) {
            return false;
        }
        copySafe(cfg.gateway, sizeof(cfg.gateway), s_kbd.buf);
    }
    gdWifiSaveConfig();
    return true;
}

} // namespace

void gdWifiKbdOpen(GdWifiKbdField field) {
    GdWifiConfig& cfg = gdWifiCfg();
    s_kbd.field     = field;
    s_kbd.shift     = false;
    s_kbd.symbols   = false;
    s_kbd.showPass  = (field != GD_KBD_PASS);
    s_kbd.ipNumeric = (field == GD_KBD_STATIC_IP || field == GD_KBD_GATEWAY);
    s_kbd.flashRow  = -1;
    s_kbd.flashCol  = -1;

    const char* initVal = "";
    if (field == GD_KBD_SSID) {
        initVal      = cfg.ssid;
        s_kbd.maxLen = 32U;
    } else if (field == GD_KBD_PASS) {
        initVal      = cfg.pass;
        s_kbd.maxLen = 63U;
    } else if (field == GD_KBD_STATIC_IP) {
        initVal      = cfg.staticIp;
        s_kbd.maxLen = 15U;
    } else {
        initVal      = cfg.gateway;
        s_kbd.maxLen = 15U;
    }
    copySafe(s_kbd.buf, sizeof(s_kbd.buf), initVal);
    s_kbd.len = static_cast<uint8_t>(strlen(s_kbd.buf));
    s_kbd.editSeq++;
}

uint32_t sdCardWifiKbdUiHash(uint32_t nowMs) {
    uint32_t h = 0x811C9DC5UL;
    h = (h ^ s_kbd.editSeq) * 16777619UL;
    h = (h ^ (s_kbd.shift ? 1U : 0U) ^ (s_kbd.symbols ? 2U : 0U) ^ (s_kbd.showPass ? 4U : 0U)) * 16777619UL;
    const uint32_t blink = (nowMs / 450UL) & 1UL;
    h = (h ^ blink) * 16777619UL;
    const uint32_t flashActive = ((nowMs - s_kbd.flashMs) < 130UL) ? 1UL : 0UL;
    h = (h ^ flashActive) * 16777619UL;
    return h;
}

void sdCardDrawWifiKbdScreen(const UsbSdUiDrawArgs& args, uint32_t nowMs) {
    if (!args.sp || !args.pal) return;
    LGFX_Sprite& g = *args.sp;
    const UiThemePalette& pal = *args.pal;

    s_kbd.bodyTopY = args.bodyTopY;
    s_kbd.bodyBotY = args.bodyBotY;

    const int16_t sy    = args.stripY;
    const int16_t topY  = args.bodyTopY;
    const int16_t botY  = args.bodyBotY;
    const int16_t avail = botY - topY;

    const auto prevDatum = g.getTextDatum();
    g.fillRect(0, topY - sy, 480, avail, pal.bg);

    // Input box row (topY + 3 .. topY + 41)
    const int16_t boxY = topY + 3;
    const int16_t boxH = 38;
    const int16_t eyeW = (s_kbd.field == GD_KBD_PASS) ? 68 : 62;
    const int16_t boxW = 480 - 16 - eyeW - 6;

    g.fillRoundRect(8, boxY - sy, boxW, boxH, 6, 0x0A0E13UL);
    g.drawRoundRect(8, boxY - sy, boxW, boxH, 6, pal.primary);

    char disp[70];
    if (s_kbd.field == GD_KBD_PASS && !s_kbd.showPass) {
        const size_t n = strlen(s_kbd.buf);
        for (size_t i = 0; i < n && i < 64U; ++i) disp[i] = '*';
        disp[n < 64U ? n : 64U] = '\0';
    } else {
        copySafe(disp, sizeof(disp), s_kbd.buf);
    }
    const size_t dLen = strlen(disp);
    const char* tail = (dLen > 30U) ? (disp + (dLen - 30U)) : disp;
    char shown[40];
    snprintf(shown, sizeof(shown), "%s%s", tail, (((nowMs / 450UL) & 1UL) != 0UL) ? "_" : "");

    g.setFont(&fonts::DejaVu18);
    g.setTextDatum(lgfx::textdatum_t::middle_left);
    g.setTextColor(pal.bright);
    g.drawString(shown, 16, boxY + boxH / 2 - sy);

    // Top-right button: SHOW/HIDE (password) or CLR (other fields)
    const int16_t eyeX = 8 + boxW + 6;
    g.fillRoundRect(eyeX, boxY - sy, eyeW, boxH, 6, pal.panel);
    g.drawRoundRect(eyeX, boxY - sy, eyeW, boxH, 6, pal.dim);
    g.setFont(&fonts::DejaVu12);
    g.setTextDatum(lgfx::textdatum_t::middle_center);
    g.setTextColor(pal.primary);
    if (s_kbd.field == GD_KBD_PASS) {
        g.drawString(s_kbd.showPass ? "HIDE" : "SHOW", eyeX + eyeW / 2, boxY + boxH / 2 - sy);
    } else {
        g.drawString("CLEAR", eyeX + eyeW / 2, boxY + boxH / 2 - sy);
    }

    // Key grid + bottom action bar inside (boxY + boxH + 4 .. botY - 3)
    const int16_t gridTop = boxY + boxH + 4;
    const int16_t gridH   = (botY - 3) - gridTop;
    const int16_t rowH    = gridH / 5; // 4 key rows + 1 bottom action row
    const bool    flashing = ((nowMs - s_kbd.flashMs) < 130UL);

    if (s_kbd.ipNumeric) {
        const int16_t colW = (480 - 16) / 4;
        for (int r = 0; r < 4; ++r) {
            const int16_t ky = gridTop + r * rowH;
            for (int cIdx = 0; cIdx < 4; ++cIdx) {
                const int16_t kx = 8 + cIdx * colW;
                const bool hi = flashing && (s_kbd.flashRow == r) && (s_kbd.flashCol == cIdx);
                g.fillRoundRect(kx + 2, ky + 1 - sy, colW - 4, rowH - 3, 6, hi ? pal.primary : pal.panel);
                g.drawRoundRect(kx + 2, ky + 1 - sy, colW - 4, rowH - 3, 6, hi ? pal.bright : pal.dim);
                g.setFont(&fonts::DejaVu18);
                g.setTextColor(hi ? 0x080C10UL : pal.bright);
                g.drawString(kIpPad[r][cIdx], kx + colW / 2, ky + (rowH - 2) / 2 - sy);
            }
        }
    } else {
        const char* const* rows = s_kbd.symbols ? kQwertySym : (s_kbd.shift ? kQwertyHi : kQwertyLo);
        const int16_t colW = (480 - 12) / 10; // 46px per key
        for (int r = 0; r < 4; ++r) {
            const int16_t ky = gridTop + r * rowH;
            for (int cIdx = 0; cIdx < 10; ++cIdx) {
                const int16_t kx = 6 + cIdx * colW;
                const char ch = rows[r][cIdx];
                const bool isModActive =
                    (r == 3 && cIdx == 0 && s_kbd.shift && !s_kbd.symbols) ||
                    (r == 3 && cIdx == 1 && s_kbd.symbols);
                const bool hi = (flashing && s_kbd.flashRow == r && s_kbd.flashCol == cIdx) || isModActive;

                g.fillRoundRect(kx + 1, ky + 1 - sy, colW - 2, rowH - 3, 5, hi ? pal.primary : pal.panel);
                g.drawRoundRect(kx + 1, ky + 1 - sy, colW - 2, rowH - 3, 5, hi ? pal.bright : pal.dim);

                char lbl[6] = { ch, '\0', 0, 0, 0, 0 };
                if (r == 2 && cIdx == 9) {
                    copySafe(lbl, sizeof(lbl), "DEL");
                    g.setFont(&fonts::DejaVu12);
                } else if (r == 3 && cIdx == 0) {
                    copySafe(lbl, sizeof(lbl), "SHF");
                    g.setFont(&fonts::DejaVu12);
                } else if (r == 3 && cIdx == 1) {
                    copySafe(lbl, sizeof(lbl), s_kbd.symbols ? "ABC" : "#+=");
                    g.setFont(&fonts::DejaVu12);
                } else {
                    g.setFont(&fonts::DejaVu18);
                }
                g.setTextColor(hi ? 0x080C10UL : pal.bright);
                g.drawString(lbl, kx + colW / 2, ky + (rowH - 2) / 2 - sy);
            }
        }
    }

    // Row 5: Bottom Action Bar [ CANCEL ] | [ SPACE / CLEAR ] | [ SAVE ]
    const int16_t actY = gridTop + 4 * rowH + 1;
    const int16_t actH = rowH - 2;

    g.fillRoundRect(8, actY - sy, 126, actH, 6, 0x2A1012UL);
    g.drawRoundRect(8, actY - sy, 126, actH, 6, 0xD83A3EUL);

    g.fillRoundRect(142, actY - sy, 196, actH, 6, pal.panel);
    g.drawRoundRect(142, actY - sy, 196, actH, 6, pal.dim);

    g.fillRoundRect(346, actY - sy, 126, actH, 6, pal.primary);
    g.drawRoundRect(346, actY - sy, 126, actH, 6, pal.bright);

    g.setFont(&fonts::DejaVu12);
    g.setTextColor(pal.bright);
    g.drawString("CANCEL", 71, actY + actH / 2 - sy);
    g.drawString(s_kbd.ipNumeric ? "DEFAULT .200" : "SPACE", 240, actY + actH / 2 - sy);
    g.setTextColor(0x080C10UL);
    g.drawString("SAVE", 409, actY + actH / 2 - sy);

    g.setTextDatum(prevDatum);
}

bool sdCardTapWifiKbdScreen(int16_t x, int16_t y) {
    const int16_t topY  = s_kbd.bodyTopY;
    const int16_t botY  = s_kbd.bodyBotY;
    const int16_t boxY  = topY + 3;
    const int16_t boxH  = 38;
    const int16_t eyeW  = (s_kbd.field == GD_KBD_PASS) ? 68 : 62;
    const int16_t boxW  = 480 - 16 - eyeW - 6;
    const int16_t eyeX  = 8 + boxW + 6;

    if (y >= boxY && y <= (boxY + boxH) && x >= eyeX) {
        if (s_kbd.field == GD_KBD_PASS) {
            s_kbd.showPass = !s_kbd.showPass;
            s_kbd.editSeq++;
        } else {
            kbdClear();
        }
        return false;
    }

    const int16_t gridTop = boxY + boxH + 4;
    const int16_t gridH   = (botY - 3) - gridTop;
    const int16_t rowH    = (gridH > 20) ? (gridH / 5) : 36;

    if (y < gridTop || y > botY) return false;
    const int r = (y - gridTop) / rowH;

    if (r >= 4) {
        if (x < 138) {
            return true; // CANCEL -> popScreen()
        } else if (x < 342) {
            if (s_kbd.ipNumeric) {
                copySafe(s_kbd.buf, sizeof(s_kbd.buf),
                         (s_kbd.field == GD_KBD_GATEWAY) ? "192.168.1.1" : "192.168.1.200");
                s_kbd.len = static_cast<uint8_t>(strlen(s_kbd.buf));
                s_kbd.editSeq++;
            } else {
                kbdPushChar(' ');
            }
            return false;
        } else {
            if (kbdCommitField()) {
                return true; // SAVE OK -> popScreen()
            }
            // Invalid IPv4 format: keep keyboard open for correction
            return false;
        }
    }

    if (s_kbd.ipNumeric) {
        const int16_t colW = (480 - 16) / 4;
        const int cIdx = constrain(static_cast<int>((x - 8) / colW), 0, 3);
        s_kbd.flashRow = static_cast<int8_t>(r);
        s_kbd.flashCol = static_cast<int8_t>(cIdx);
        s_kbd.flashMs  = millis();

        const char* tok = kIpPad[r][cIdx];
        if (strcmp(tok, "BKSP") == 0) {
            kbdBackspace();
        } else if (strcmp(tok, "CLR") == 0) {
            kbdClear();
        } else if (strcmp(tok, "AUTO") == 0) {
            if (s_kbd.field == GD_KBD_STATIC_IP) {
                GdWifiConfig& cfg = gdWifiCfg();
                cfg.useStaticIp = false;
                gdWifiSaveConfig();
                return true;
            }
        } else {
            kbdPushStr(tok);
        }
        return false;
    }

    const int16_t colW = (480 - 12) / 10;
    const int cIdx = constrain(static_cast<int>((x - 6) / colW), 0, 9);
    s_kbd.flashRow = static_cast<int8_t>(r);
    s_kbd.flashCol = static_cast<int8_t>(cIdx);
    s_kbd.flashMs  = millis();

    if (r == 2 && cIdx == 9) {
        kbdBackspace();
    } else if (r == 3 && cIdx == 0) {
        s_kbd.symbols = false;
        s_kbd.shift   = !s_kbd.shift;
        s_kbd.editSeq++;
    } else if (r == 3 && cIdx == 1) {
        s_kbd.symbols = !s_kbd.symbols;
        s_kbd.editSeq++;
    } else {
        const char* const* rows = s_kbd.symbols ? kQwertySym : (s_kbd.shift ? kQwertyHi : kQwertyLo);
        kbdPushChar(rows[r][cIdx]);
    }
    return false;
}

// =============================================================================
// 4. Standalone USB Drive Mode (ICM_BOOT_USB_MSC over 4-bit SD_MMC Raw Sectors)
// =============================================================================
namespace {

#if GD_TINYUSB_MSC_OK
alignas(64) uint8_t       s_mscDmaSector[512];
SemaphoreHandle_t         s_mscMutex = nullptr;
uint32_t                  s_mscSectorCount = 0U;
std::atomic<bool>         s_mscActive{false};
std::atomic<bool>         s_mscHostEjected{false};
std::atomic<uint32_t>     s_mscReadSectors{0U};
std::atomic<uint32_t>     s_mscWriteSectors{0U};
std::atomic<uint32_t>     s_mscErrors{0U};
std::atomic<uint32_t>     s_mscLastIoMs{0U};

int32_t gdMscOnRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize) {
    if (!buffer || !s_mscActive.load(std::memory_order_acquire)) return -1;
    if (bufsize == 0U) return 0;
    if (xSemaphoreTake(s_mscMutex, portMAX_DELAY) != pdTRUE) return -1;

    uint8_t* dst = static_cast<uint8_t*>(buffer);
    uint32_t rem = bufsize;
    uint32_t curLba = lba + (offset / 512U);
    uint32_t curOff = offset % 512U;
    bool ok = true;

    while (rem > 0U) {
        if (curLba >= s_mscSectorCount || !SD_MMC.readRAW(s_mscDmaSector, curLba)) {
            ok = false;
            break;
        }
        const uint32_t chunk = ((512U - curOff) < rem) ? (512U - curOff) : rem;
        memcpy(dst, s_mscDmaSector + curOff, chunk);
        dst    += chunk;
        rem    -= chunk;
        curLba += 1U;
        curOff  = 0U;
        s_mscReadSectors.fetch_add(1U, std::memory_order_relaxed);
    }

    s_mscLastIoMs.store(millis(), std::memory_order_relaxed);
    if (!ok) s_mscErrors.fetch_add(1U, std::memory_order_relaxed);
    xSemaphoreGive(s_mscMutex);
    return ok ? static_cast<int32_t>(bufsize) : -1;
}

int32_t gdMscOnWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize) {
    if (!buffer || !s_mscActive.load(std::memory_order_acquire)) return -1;
    if (bufsize == 0U) return 0;
    if (xSemaphoreTake(s_mscMutex, portMAX_DELAY) != pdTRUE) return -1;

    const uint8_t* src = buffer;
    uint32_t rem = bufsize;
    uint32_t curLba = lba + (offset / 512U);
    uint32_t curOff = offset % 512U;
    bool ok = true;

    while (rem > 0U) {
        if (curLba >= s_mscSectorCount) { ok = false; break; }
        const uint32_t chunk = ((512U - curOff) < rem) ? (512U - curOff) : rem;
        if (curOff != 0U || chunk < 512U) {
            if (!SD_MMC.readRAW(s_mscDmaSector, curLba)) { ok = false; break; }
        }
        memcpy(s_mscDmaSector + curOff, src, chunk);
        if (!SD_MMC.writeRAW(s_mscDmaSector, curLba)) { ok = false; break; }
        src    += chunk;
        rem    -= chunk;
        curLba += 1U;
        curOff  = 0U;
        s_mscWriteSectors.fetch_add(1U, std::memory_order_relaxed);
    }

    s_mscLastIoMs.store(millis(), std::memory_order_relaxed);
    if (!ok) s_mscErrors.fetch_add(1U, std::memory_order_relaxed);
    xSemaphoreGive(s_mscMutex);
    return ok ? static_cast<int32_t>(bufsize) : -1;
}

bool gdMscOnStartStop(uint8_t, bool start, bool load_eject) {
    if (load_eject && !start) {
        s_mscHostEjected.store(true, std::memory_order_release);
        s_mscActive.store(false, std::memory_order_release);
    }
    return true;
}
#endif // GD_TINYUSB_MSC_OK

bool pollSimpleTap(int16_t& tapX, int16_t& tapY) {
    static bool    wasDown = false;
    static int16_t lastX   = 0;
    static int16_t lastY   = 0;
    int16_t x = 0, y = 0;
    if (boardHalReadTouch(x, y)) {
        wasDown = true;
        lastX   = x;
        lastY   = y;
        return false;
    }
    if (wasDown) {
        wasDown = false;
        tapX    = lastX;
        tapY    = lastY;
        return true;
    }
    return false;
}

} // namespace

void sdCardUsbMscStandaloneRun() {
    sa::initHardware(true);
    LGFX_Sprite canvas(&sa::tft());
    canvas.setPsram(true);
    canvas.setColorDepth(16);
    canvas.createSprite(480, 320);

    UiThemeConfig cfg = makeStockSaabTheme();
    loadThemeNvs(cfg);
    UiThemePalette pal{};
    computeThemePalette(cfg, pal);

    bool sdOk = boardHalEnsureSd() && (SD_MMC.cardType() != CARD_NONE);
    uint64_t cardBytes = sdOk ? SD_MMC.cardSize() : 0ULL;
    bool mscStarted = false;

#if GD_TINYUSB_MSC_OK
    static USBMSC msc;
    if (!s_mscMutex) s_mscMutex = xSemaphoreCreateMutex();
    s_mscSectorCount = sdOk ? static_cast<uint32_t>(SD_MMC.numSectors()) : 0U;
    if (s_mscSectorCount == 0U && cardBytes >= 512ULL) {
        s_mscSectorCount = static_cast<uint32_t>(cardBytes / 512ULL);
    }
    s_mscReadSectors.store(0U);
    s_mscWriteSectors.store(0U);
    s_mscErrors.store(0U);
    s_mscHostEjected.store(false);

    if (sdOk && s_mscSectorCount > 0U) {
        msc.vendorID("GunkDiag");
        msc.productID("Handheld SD");
        msc.productRevision("1.0");
        msc.onRead(gdMscOnRead);
        msc.onWrite(gdMscOnWrite);
        msc.onStartStop(gdMscOnStartStop);
        msc.isWritable(true);
        msc.mediaPresent(true);
        if (msc.begin(s_mscSectorCount, 512U)) {
            s_mscActive.store(true, std::memory_order_release);
#if defined(ARDUINO_USB_MODE) && (ARDUINO_USB_MODE != 0) && GD_USB_GUARDS_GLOBAL
            static ESPUSB s_usbDev;
            s_usbDev.manufacturerName("GunkDiag");
            s_usbDev.productName("Handheld SD");
            s_usbDev.begin();
#else
            USB.manufacturerName("GunkDiag");
            USB.productName("Handheld SD");
            USB.begin();
#endif
            mscStarted = true;
        }
    }
#endif

    const uint8_t rawBrt = icmHandoffTargetPwm(210U); const uint8_t targetBrt = (rawBrt > 75U) ? rawBrt : 75U;
    bool     revealed       = false;
    uint32_t confirmUntilMs = 0U;
    uint32_t lastDrawMs     = 0U;

    for (;;) {
        const uint32_t now = millis();
        int16_t tx = 0, ty = 0;
        if (pollSimpleTap(tx, ty)) {
            if (ty >= 262 && tx >= 90 && tx <= 390) {
#if GD_TINYUSB_MSC_OK
                const bool busyMounted = mscStarted && !s_mscHostEjected.load(std::memory_order_acquire);
#else
                const bool busyMounted = false;
#endif
                if (busyMounted && now >= confirmUntilMs) {
                    confirmUntilMs = now + 4000UL;
                } else {
#if GD_TINYUSB_MSC_OK
                    s_mscActive.store(false, std::memory_order_release);
                    if (mscStarted) {
                        msc.mediaPresent(false);
                        msc.end();
                    }
#endif
                    delay(80);
                    gunkdongBleClientDisconnectForReboot();
                    sa::exitToIcm67();
                }
            }
        }

        if ((now - lastDrawMs) >= 90UL) {
            lastDrawMs = now;
            canvas.fillSprite(pal.bg);

            // Header
            canvas.fillRect(0, 0, 480, 36, pal.panel);
            canvas.drawFastHLine(0, 35, 480, pal.dim);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_left);
            canvas.setTextColor(pal.primary);
            canvas.drawString("SD CARD > USB DRIVE MODE", 14, 18);

            // Status Card
            canvas.fillRoundRect(12, 46, 456, 94, 8, pal.panel);
            canvas.drawRoundRect(12, 46, 456, 94, 8, pal.dim);

            const char* stTitle = "SD CARD NOT DETECTED";
            uint32_t    stCol   = 0xFF4444UL;
            const char* stSub   = "Insert FAT32 MicroSD card and try again.";

#if GD_TINYUSB_MSC_OK
            const bool ejected = s_mscHostEjected.load(std::memory_order_acquire);
            const bool ioLive  = (now - s_mscLastIoMs.load(std::memory_order_relaxed)) < 300UL;
            if (mscStarted && ejected) {
                stTitle = "SAFELY EJECTED BY COMPUTER";
                stCol   = 0x18D860UL;
                stSub   = "Safe to unplug USB-C cable or tap EXIT below.";
            } else if (mscStarted) {
                stTitle = ioLive ? "TRANSFERRING DATA OVER USB-C..." : "USB MASS STORAGE ACTIVE";
                stCol   = ioLive ? 0xFFB000UL : pal.primary;
                stSub   = "Plug USB-C into PC/Phone. Eject in OS before exiting.";
            }
#endif
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextColor(stCol);
            canvas.drawString(stTitle, 24, 68);
            canvas.setFont(&fonts::DejaVu12);
            canvas.setTextColor(pal.bright);
            canvas.drawString(stSub, 24, 96);

            char capLine[64];
            snprintf(capLine, sizeof(capLine), "Capacity: %.2f GB  (Raw 4-Bit SD_MMC Block Access)",
                     static_cast<double>(cardBytes) / (1024.0 * 1024.0 * 1024.0));
            canvas.setTextColor(pal.dim);
            canvas.drawString(capLine, 24, 118);

            // Live Counters Card
            canvas.fillRoundRect(12, 148, 456, 102, 8, pal.panel);
            canvas.drawRoundRect(12, 148, 456, 102, 8, pal.dim);
#if GD_TINYUSB_MSC_OK
            const uint32_t rdSec = s_mscReadSectors.load(std::memory_order_relaxed);
            const uint32_t wrSec = s_mscWriteSectors.load(std::memory_order_relaxed);
            const uint32_t errs  = s_mscErrors.load(std::memory_order_relaxed);
#else
            const uint32_t rdSec = 0U, wrSec = 0U, errs = 0U;
#endif
            char ln1[64], ln2[64], ln3[64];
            snprintf(ln1, sizeof(ln1), "Read  : %.2f MB  (%lu sectors)",
                     static_cast<double>(rdSec) / 2048.0, static_cast<unsigned long>(rdSec));
            snprintf(ln2, sizeof(ln2), "Write : %.2f MB  (%lu sectors)",
                     static_cast<double>(wrSec) / 2048.0, static_cast<unsigned long>(wrSec));
            snprintf(ln3, sizeof(ln3), "I/O Errors: %lu   |   GunkDong Host resumes on Exit",
                     static_cast<unsigned long>(errs));

            canvas.setTextColor(pal.bright);
            canvas.drawString(ln1, 24, 170);
            canvas.drawString(ln2, 24, 196);
            canvas.setTextColor(errs > 0U ? 0xFF4444UL : pal.dim);
            canvas.drawString(ln3, 24, 222);

            // Bottom Exit Button
            const bool armed = (now < confirmUntilMs);
            canvas.fillRoundRect(90, 264, 300, 44, 8, armed ? 0xD83A3EUL : 0x261014UL);
            canvas.drawRoundRect(90, 264, 300, 44, 8, armed ? 0xFFFFFFUL : 0xD83A3EUL);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_center);
            canvas.setTextColor(0xFFFFFFUL);
            canvas.drawString(armed ? "TAP AGAIN TO FORCE EXIT" : "EJECT & RETURN TO SD MENU", 240, 286);

            canvas.pushSprite(0, 0);
            if (!revealed) {
                revealed = true;
                boardHalSetBacklight255(targetBrt);
            }
        }
        delay(10);
    }
}

// =============================================================================
// 5. Standalone Wi-Fi File Host (ICM_BOOT_WIFI_SD + Complete Modem Shutdown)
// =============================================================================
namespace {

static const char kWebUiHtml[] PROGMEM = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>GunkDiag Wireless SD</title>
<style>
body{margin:0;font-family:system-ui,sans-serif;background:#0d1217;color:#e6edf3}
header{background:#151c24;padding:14px 18px;border-bottom:1px solid #283442;display:flex;justify-content:space-between;align-items:center}
h1{margin:0;font-size:18px;color:#30ff60}
.wrap{max-width:860px;margin:16px auto;padding:0 14px}
.card{background:#151c24;border:1px solid #283442;border-radius:8px;padding:14px;margin-bottom:14px}
.bar{height:10px;background:#090c10;border-radius:5px;overflow:hidden;margin-top:8px}
.fill{height:100%;background:#30ff60;width:0%}
button,label.btn{background:#1f2a36;color:#e6edf3;border:1px solid #3c4d60;padding:8px 13px;border-radius:6px;cursor:pointer;font-size:14px;display:inline-block}
button.pri,label.pri{background:#1c472a;border-color:#30ff60;color:#fff}
button.del{background:#3a1418;border-color:#d83a3e;padding:5px 10px;font-size:12px}
table{width:100%;border-collapse:collapse;margin-top:8px}
th,td{text-align:left;padding:9px 8px;border-bottom:1px solid #222c38;font-size:14px}
a{color:#58a6ff;text-decoration:none}
#prog{display:none;margin-top:10px}
</style></head><body>
<header><h1>GunkDiag Wireless SD Host</h1><span id="stat">Loading...</span></header>
<div class="wrap">
  <div class="card">
    <div style="display:flex;justify-content:space-between;flex-wrap:wrap;gap:8px;align-items:center">
      <div>Path: <strong id="curPath">/</strong></div>
      <div style="display:flex;gap:8px;flex-wrap:wrap">
        <button onclick="upDir()">Up</button>
        <button onclick="mkDir()">+ Folder</button>
        <label class="btn pri">Upload Files<input type="file" id="fIn" multiple style="display:none" onchange="uploadFiles(this.files)"></label>
      </div>
    </div>
    <div class="bar"><div class="fill" id="capFill"></div></div>
    <div id="prog"><div id="progTxt" style="font-size:13px;margin-top:6px">Uploading...</div>
      <div class="bar"><div class="fill" id="upFill" style="background:#ffb000"></div></div></div>
  </div>
  <div class="card"><table><thead><tr><th>Name</th><th>Size</th><th style="text-align:right">Action</th></tr></thead>
    <tbody id="rows"></tbody></table></div>
</div>
<script>
let cur='/';
function fmt(b){if(b<1024)return b+' B';if(b<1048576)return(b/1024).toFixed(1)+' KB';if(b<1073741824)return(b/1048576).toFixed(2)+' MB';return(b/1073741824).toFixed(2)+' GB';}
async function load(p){
  cur=p||'/'; document.getElementById('curPath').textContent=cur;
  const r=await fetch('/api/list?dir='+encodeURIComponent(cur)); const j=await r.json();
  const pct=j.total>0?Math.min(100,(j.used/j.total)*100):0;
  document.getElementById('capFill').style.width=pct.toFixed(1)+'%';
  document.getElementById('stat').textContent=fmt(j.used)+' / '+fmt(j.total)+' used';
  const tb=document.getElementById('rows'); tb.innerHTML='';
  j.items.sort((a,b)=>(b.dir-a.dir)||a.name.localeCompare(b.name));
  for(const it of j.items){
    const full=(cur==='/'?'':cur)+'/'+it.name;
    const tr=document.createElement('tr');
    const nm=it.dir?`<a href="#" onclick="load('${full.replace(/'/g,"\\'")}');return false;">[DIR] ${it.name}</a>`:`<a href="/api/download?path=${encodeURIComponent(full)}">${it.name}</a>`;
    tr.innerHTML=`<td>${nm}</td><td>${it.dir?'--':fmt(it.size)}</td><td style="text-align:right"><button class="del" onclick="delItem('${full.replace(/'/g,"\\'")}')">Delete</button></td>`;
    tb.appendChild(tr);
  }
}
function upDir(){if(cur==='/')return;const i=cur.lastIndexOf('/');load(i<=0?'/':cur.slice(0,i));}
async function mkDir(){const n=prompt('New folder name:');if(!n)return;const p=(cur==='/'?'':cur)+'/'+n.trim();await fetch('/api/mkdir?path='+encodeURIComponent(p),{method:'POST'});load(cur);}
async function delItem(p){if(!confirm('Delete '+p+'?'))return;await fetch('/api/delete?path='+encodeURIComponent(p),{method:'POST'});load(cur);}
function uploadFiles(files){
  if(!files||!files.length)return;
  const box=document.getElementById('prog'),txt=document.getElementById('progTxt'),fill=document.getElementById('upFill');
  box.style.display='block'; let idx=0;
  function next(){
    if(idx>=files.length){box.style.display='none';document.getElementById('fIn').value='';load(cur);return;}
    const f=files[idx++]; const fd=new FormData(); fd.append('file',f,f.name);
    const x=new XMLHttpRequest();
    x.open('POST','/api/upload?dir='+encodeURIComponent(cur));
    x.upload.onprogress=e=>{if(e.lengthComputable){const p=(e.loaded/e.total)*100;fill.style.width=p.toFixed(1)+'%';txt.textContent=`Uploading ${f.name} (${idx}/${files.length}) - ${p.toFixed(0)}%`;}};
    x.onload=()=>next(); x.onerror=()=>{alert('Upload failed: '+f.name);next();}; x.send(fd);
  }
  next();
}
load('/');
</script></body></html>)HTML";

WebServer* s_http       = nullptr;
File       s_uploadFile;
uint64_t   s_wifiRxBytes = 0ULL;
uint64_t   s_wifiTxBytes = 0ULL;
char       s_lastWebAct[44] = "Idle - Ready for Browser";

void sanitizeSdPath(const String& raw, char* out, size_t cap) {
    String s = raw;
    s.trim();
    s.replace("\\", "/");
    while (s.indexOf("..") >= 0) s.replace("..", "");
    while (s.indexOf("//") >= 0) s.replace("//", "/");
    if (!s.startsWith("/")) s = "/" + s;
    if (s.length() > 1 && s.endsWith("/")) s.remove(s.length() - 1);
    copySafe(out, cap, s.c_str());
}

void jsonEscapeAppend(String& dst, const char* s) {
    while (s && *s) {
        const char c = *s++;
        if (c == '"' || c == '\\') { dst += '\\'; dst += c; }
        else if (static_cast<uint8_t>(c) >= 0x20U) dst += c;
    }
}

void handleWebRoot() {
    s_http->send_P(200, "text/html", kWebUiHtml);
}

void handleApiList() {
    char dirPath[128];
    sanitizeSdPath(s_http->hasArg("dir") ? s_http->arg("dir") : "/", dirPath, sizeof(dirPath));

    File dir = SD_MMC.open(dirPath);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        s_http->send(404, "application/json", "{\"items\":[],\"used\":0,\"total\":0}");
        return;
    }

    String json;
    json.reserve(4096);
    json += "{\"used\":";
    json += String(static_cast<unsigned long long>(SD_MMC.usedBytes()));
    json += ",\"total\":";
    json += String(static_cast<unsigned long long>(SD_MMC.totalBytes()));
    json += ",\"items\":[";

    bool first = true;
    int count = 0;
    File entry = dir.openNextFile();
    while (entry && count < 250) {
        const char* rawName = entry.name();
        const char* base = strrchr(rawName, '/');
        base = base ? (base + 1) : rawName;
        if (base[0] != '\0') {
            if (!first) json += ',';
            first = false;
            json += "{\"name\":\"";
            jsonEscapeAppend(json, base);
            json += "\",\"dir\":";
            json += entry.isDirectory() ? "true" : "false";
            json += ",\"size\":";
            json += String(static_cast<unsigned long long>(entry.size()));
            json += '}';
            count++;
        }
        entry.close();
        entry = dir.openNextFile();
    }
    dir.close();
    json += "]}";
    s_http->send(200, "application/json", json);
}

void handleApiDownload() {
    char path[160];
    sanitizeSdPath(s_http->arg("path"), path, sizeof(path));
    File f = SD_MMC.open(path, FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        s_http->send(404, "text/plain", "Not found");
        return;
    }
    const char* base = strrchr(path, '/');
    base = base ? (base + 1) : path;
    snprintf(s_lastWebAct, sizeof(s_lastWebAct), "GET %.34s", base);
    s_wifiTxBytes += f.size();
    s_http->sendHeader("Content-Disposition", String("attachment; filename=\"") + base + "\"");
    s_http->streamFile(f, "application/octet-stream");
    f.close();
}

void handleApiMkdir() {
    char path[160];
    sanitizeSdPath(s_http->arg("path"), path, sizeof(path));
    const bool ok = SD_MMC.mkdir(path);
    snprintf(s_lastWebAct, sizeof(s_lastWebAct), "MKDIR %.32s", path);
    s_http->send(ok ? 200 : 500, "text/plain", ok ? "OK" : "FAIL");
}

void handleApiDelete() {
    char path[160];
    sanitizeSdPath(s_http->arg("path"), path, sizeof(path));
    bool ok = false;
    if (strcmp(path, "/") != 0) {
        File f = SD_MMC.open(path);
        const bool isDir = f && f.isDirectory();
        if (f) f.close();
        ok = isDir ? SD_MMC.rmdir(path) : SD_MMC.remove(path);
    }
    snprintf(s_lastWebAct, sizeof(s_lastWebAct), "DEL %.34s", path);
    s_http->send(ok ? 200 : 500, "text/plain", ok ? "OK" : "FAIL");
}

void handleApiUploadDone() {
    s_http->send(200, "text/plain", "OK");
}

void handleApiUploadStream() {
    HTTPUpload& up = s_http->upload();
    if (up.status == UPLOAD_FILE_START) {
        char dirPath[128];
        sanitizeSdPath(s_http->hasArg("dir") ? s_http->arg("dir") : "/", dirPath, sizeof(dirPath));
        String fname = up.filename;
        const int slash = fname.lastIndexOf('/');
        if (slash >= 0) fname = fname.substring(slash + 1);
        fname.replace("..", "");

        char fullPath[192];
        snprintf(fullPath, sizeof(fullPath), "%s/%s", (strcmp(dirPath, "/") == 0) ? "" : dirPath, fname.c_str());
        snprintf(s_lastWebAct, sizeof(s_lastWebAct), "PUT %.34s", fname.c_str());
        if (s_uploadFile) s_uploadFile.close();
        s_uploadFile = SD_MMC.open(fullPath, FILE_WRITE);
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (s_uploadFile && up.currentSize > 0U) {
            s_uploadFile.write(up.buf, up.currentSize);
            s_wifiRxBytes += up.currentSize;
        }
    } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (s_uploadFile) {
            s_uploadFile.flush();
            s_uploadFile.close();
        }
    }
}

bool s_httpPushOk = false;
char s_httpPushMsg[80] = "";

void handleApiOtaInfo() {
    P4PushStatusInfo st{};
    p4PushQueryStatus(st);
    GunkOnboardGpackDiag gd{};
    (void)gunkV245QueryOnboardGpackDiag(gd, false);

    String json;
    json.reserve(384);
    json += "{\"fw_ver\":\"" GUNKDIAG_FW_VERSION_STR "\",\"chip_id\":18,\"running_slot\":";
    json += String(static_cast<unsigned>(st.running_slot));
    json += ",\"next_slot\":";
    json += String(static_cast<unsigned>(st.next_ota_slot));
    json += ",\"next_cap\":";
    json += String(static_cast<unsigned long>(st.next_ota_cap));
    json += ",\"spiffs_total\":";
    json += String(static_cast<unsigned long>(st.spiffs_total));
    json += ",\"spiffs_used\":";
    json += String(static_cast<unsigned long>(st.spiffs_used));
    json += ",\"gpack_loaded\":";
    json += gd.loaded ? "true" : "false";
    json += ",\"gpack_source\":\"";
    jsonEscapeAppend(json, gd.source);
    json += "\",\"gpack_cals\":";
    json += String(static_cast<unsigned>(gd.cal_count));
    json += "}";
    s_http->send(200, "application/json", json);
}

void handleApiP4PushDone() {
    String json = "{\"ok\":";
    json += s_httpPushOk ? "true" : "false";
    json += ",\"msg\":\"";
    jsonEscapeAppend(json, s_httpPushMsg);
    json += "\"}";
    s_http->send(s_httpPushOk ? 200 : 400, "application/json", json);
}

void handleApiP4PushStreamCommon(P4PushTarget tgt, const char* tagLabel) {
    HTTPUpload& up = s_http->upload();
    if (up.status == UPLOAD_FILE_START) {
        s_httpPushOk = false;
        const uint32_t totalB = s_http->hasArg("bytes")
                                    ? static_cast<uint32_t>(strtoul(s_http->arg("bytes").c_str(), nullptr, 10))
                                    : 0UL;
        const uint32_t crc32  = s_http->hasArg("crc32")
                                    ? static_cast<uint32_t>(strtoul(s_http->arg("crc32").c_str(), nullptr, 16))
                                    : 0UL;
        uint8_t sha[32]{};
        if (s_http->hasArg("sha256")) {
            (void)p4PushParseHexBytes(s_http->arg("sha256").c_str(), sha, 32U);
        }
        if (totalB == 0UL) {
            snprintf(s_httpPushMsg, sizeof(s_httpPushMsg), "Missing ?bytes=<len> query parameter");
            return;
        }
        snprintf(s_lastWebAct, sizeof(s_lastWebAct), "%s (%lu KB)", tagLabel, static_cast<unsigned long>(totalB / 1024UL));
        s_httpPushOk = p4PushBegin(tgt, totalB, crc32, sha, s_httpPushMsg, sizeof(s_httpPushMsg));
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!s_httpPushOk || up.currentSize == 0U) return;
        s_httpPushOk = p4PushWriteChunk(p4PushGetStagedBytes(), up.buf, up.currentSize, s_httpPushMsg, sizeof(s_httpPushMsg));
        s_wifiRxBytes += up.currentSize;
    } else if (up.status == UPLOAD_FILE_END) {
        if (!s_httpPushOk) return;
        const bool noReboot = s_http->hasArg("noreboot") && (s_http->arg("noreboot") == "1");
        const bool dryRun   = s_http->hasArg("dryrun") && (s_http->arg("dryrun") == "1");
        s_httpPushOk = p4PushCommit(noReboot, dryRun, s_httpPushMsg, sizeof(s_httpPushMsg));
        snprintf(s_lastWebAct, sizeof(s_lastWebAct), "%s: %s", tagLabel, s_httpPushOk ? "VERIFIED OK" : "FAILED");
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        p4PushAbort();
        s_httpPushOk = false;
        snprintf(s_httpPushMsg, sizeof(s_httpPushMsg), "Upload aborted");
    }
}

void handleApiOtaP4Stream()   { handleApiP4PushStreamCommon(P4_PUSH_FIRMWARE_OTA,  "P4 OTA"); }
void handleApiGpackStream()   { handleApiP4PushStreamCommon(P4_PUSH_SPIFFS_GPACK,  "GPACK PUSH"); }
void handleApiC6FwStream()    { handleApiP4PushStreamCommon(P4_PUSH_SPIFFS_C6_FW,  "C6 FW STAGE"); }

void powerUpBoardWifiHardware() {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    // Wake onboard Waveshare ESP32-C6 wireless SDIO co-processor from hardware reset (GPIO54)
    gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
    gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);
    delay(35);
    gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 1);
    delay(950);
#endif
}

void powerDownBoardWifiHardwareComplete() {
    if (s_uploadFile) {
        s_uploadFile.flush();
        s_uploadFile.close();
    }
    if (s_http) {
        s_http->stop();
        delete s_http;
        s_http = nullptr;
    }
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true, false); // Power off STA RF without erasing saved credentials
    WiFi.mode(WIFI_OFF);
    (void)esp_wifi_stop();
    (void)esp_wifi_deinit();
    delay(80);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    // Hold onboard ESP32-C6 wireless chip back in physical hardware reset (0 mA RF draw)
    gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
    gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);
#endif
}

} // namespace

void sdCardWifiHostStandaloneRun() {
    sa::initHardware(true);
    LGFX_Sprite canvas(&sa::tft());
    canvas.setPsram(true);
    canvas.setColorDepth(16);
    canvas.createSprite(480, 320);

    UiThemeConfig tcfg = makeStockSaabTheme();
    loadThemeNvs(tcfg);
    UiThemePalette pal{};
    computeThemePalette(tcfg, pal);

    const uint8_t rawBrt = icmHandoffTargetPwm(210U); const uint8_t targetBrt = (rawBrt > 75U) ? rawBrt : 75U;
    (void)boardHalEnsureSd();

    GdWifiConfig& wcfg = gdWifiCfg();
    if (wcfg.ssid[0] == '\0' && SD_MMC.exists("/wifi.cfg")) {
        char tmp[48];
        (void)gdWifiImportFromSdFile(tmp, sizeof(tmp));
    }

    // Draw initial "Starting Wireless Modem..." splash before waking radio
    canvas.fillSprite(pal.bg);
    canvas.fillRect(0, 0, 480, 36, pal.panel);
    canvas.setFont(&fonts::DejaVu18);
    canvas.setTextDatum(lgfx::textdatum_t::middle_left);
    canvas.setTextColor(pal.primary);
    canvas.drawString("SD CARD > WI-FI FILE HOST", 14, 18);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setTextColor(pal.bright);
    canvas.drawString("Waking Wi-Fi Modem...", 240, 148);
    canvas.pushSprite(0, 0);
    boardHalSetBacklight255(targetBrt);

    powerUpBoardWifiHardware();
    WiFi.persistent(false);

    bool runningAp   = true;
    bool fallbackHit = false;
    char activeSsid[36] = "GunkDiag-SD";
    char activeIp[24]   = "192.168.4.1";

    if (!wcfg.apMode && wcfg.ssid[0] != '\0') {
        WiFi.mode(WIFI_STA);
        if (wcfg.useStaticIp) {
            IPAddress ip, gw, sub(255, 255, 255, 0);
            if (ip.fromString(wcfg.staticIp)) {
                if (!gw.fromString(wcfg.gateway)) {
                    gw = IPAddress(ip[0], ip[1], ip[2], 1);
                }
                (void)sub.fromString(wcfg.subnet);
                WiFi.config(ip, gw, sub);
            }
        }
        WiFi.begin(wcfg.ssid, wcfg.pass[0] ? wcfg.pass : nullptr);

        const uint32_t t0 = millis();
        bool forceAp = false;
        while (WiFi.status() != WL_CONNECTED && (millis() - t0) < 10500UL && !forceAp) {
            int16_t tx = 0, ty = 0;
            if (pollSimpleTap(tx, ty) && ty >= 250) {
                forceAp = true;
                break;
            }
            canvas.fillRect(20, 120, 440, 180, pal.bg);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_center);
            canvas.setTextColor(pal.bright);
            char cMsg[64];
            snprintf(cMsg, sizeof(cMsg), "Connecting to %.24s...", wcfg.ssid);
            canvas.drawString(cMsg, 240, 148);

            canvas.fillRoundRect(90, 260, 300, 44, 8, pal.panel);
            canvas.drawRoundRect(90, 260, 300, 44, 8, pal.primary);
            canvas.setFont(&fonts::DejaVu12);
            canvas.setTextColor(pal.primary);
            canvas.drawString("USE HOTSPOT MODE NOW", 240, 282);
            canvas.pushSprite(0, 0);
            delay(120);
        }

        if (WiFi.status() == WL_CONNECTED) {
            runningAp = false;
            copySafe(activeSsid, sizeof(activeSsid), wcfg.ssid);
            copySafe(activeIp, sizeof(activeIp), WiFi.localIP().toString().c_str());
        } else {
            WiFi.disconnect(true, false);
            fallbackHit = true;
        }
    }

    if (runningAp) {
        WiFi.mode(WIFI_AP);
        const char* apSsid = (wcfg.apMode && wcfg.ssid[0] != '\0') ? wcfg.ssid : "GunkDiag-SD";
        const char* apPass = (wcfg.apMode && strlen(wcfg.pass) >= 8U) ? wcfg.pass : nullptr;
        WiFi.softAP(apSsid, apPass);
        delay(120);
        copySafe(activeSsid, sizeof(activeSsid), apSsid);
        copySafe(activeIp, sizeof(activeIp), WiFi.softAPIP().toString().c_str());
    }

    s_wifiRxBytes = 0ULL;
    s_wifiTxBytes = 0ULL;
    copySafe(s_lastWebAct, sizeof(s_lastWebAct), "Ready - Open URL in Browser");

    s_http = new WebServer(80);
    s_http->on("/", HTTP_GET, handleWebRoot);
    s_http->on("/api/list", HTTP_GET, handleApiList);
    s_http->on("/api/download", HTTP_GET, handleApiDownload);
    s_http->on("/api/mkdir", HTTP_POST, handleApiMkdir);
    s_http->on("/api/delete", HTTP_POST, handleApiDelete);
    s_http->on("/api/upload", HTTP_POST, handleApiUploadDone, handleApiUploadStream);
    s_http->on("/api/ota_info", HTTP_GET, handleApiOtaInfo);
    s_http->on("/api/ota_p4", HTTP_POST, handleApiP4PushDone, handleApiOtaP4Stream);
    s_http->on("/api/gpack_upload", HTTP_POST, handleApiP4PushDone, handleApiGpackStream);
    s_http->on("/api/c6fw_upload", HTTP_POST, handleApiP4PushDone, handleApiC6FwStream);
    s_http->begin();

    uint32_t lastDrawMs = 0U;
    for (;;) {
        if (s_http) s_http->handleClient();

        int16_t tx = 0, ty = 0;
        if (pollSimpleTap(tx, ty)) {
            if (ty >= 260 && tx >= 70 && tx <= 410) {
                canvas.fillRect(70, 260, 340, 48, pal.bg);
                canvas.setFont(&fonts::DejaVu18);
                canvas.setTextDatum(lgfx::textdatum_t::middle_center);
                canvas.setTextColor(0xFFB000UL);
                canvas.drawString("Shutting Off Wi-Fi Modem...", 240, 284);
                canvas.pushSprite(0, 0);

                powerDownBoardWifiHardwareComplete();
                gunkdongBleClientDisconnectForReboot();
                sa::exitToIcm67();
            }
        }

        const uint32_t now = millis();
        if ((now - lastDrawMs) >= 180UL) {
            lastDrawMs = now;
            canvas.fillSprite(pal.bg);

            // Header
            canvas.fillRect(0, 0, 480, 36, pal.panel);
            canvas.drawFastHLine(0, 35, 480, pal.dim);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_left);
            canvas.setTextColor(pal.primary);
            canvas.drawString("SD CARD > WI-FI FILE HOST", 14, 18);

            // URL Card
            canvas.fillRoundRect(12, 44, 456, 104, 8, pal.panel);
            canvas.drawRoundRect(12, 44, 456, 104, 8, pal.primary);

            char modeLine[72];
            if (runningAp) {
                snprintf(modeLine, sizeof(modeLine), "%sHotspot SSID: %s",
                         fallbackHit ? "STA Timeout -> " : "Direct ", activeSsid);
            } else {
                snprintf(modeLine, sizeof(modeLine), "Connected to Wi-Fi: %s", activeSsid);
            }
            canvas.setFont(&fonts::DejaVu12);
            canvas.setTextColor(fallbackHit ? 0xFFB000UL : pal.bright);
            canvas.drawString(modeLine, 24, 62);

            char urlLine[48];
            snprintf(urlLine, sizeof(urlLine), "http://%s", activeIp);
            canvas.setFont(&fonts::DejaVu24);
            canvas.setTextColor(0x30FF60UL);
            canvas.drawString(urlLine, 24, 96);

            canvas.setFont(&fonts::DejaVu12);
            canvas.setTextColor(pal.dim);
            canvas.drawString("Open URL in Phone or PC Browser to Upload / Download", 24, 128);

            // Transfer Stats Card
            canvas.fillRoundRect(12, 156, 456, 96, 8, pal.panel);
            canvas.drawRoundRect(12, 156, 456, 96, 8, pal.dim);

            char xferLine[72];
            snprintf(xferLine, sizeof(xferLine), "Uploaded: %.2f MB   |   Downloaded: %.2f MB",
                     static_cast<double>(s_wifiRxBytes) / 1048576.0,
                     static_cast<double>(s_wifiTxBytes) / 1048576.0);
            canvas.setTextColor(pal.bright);
            canvas.drawString(xferLine, 24, 178);

            char actLine[64];
            snprintf(actLine, sizeof(actLine), "Activity: %s", s_lastWebAct);
            canvas.setTextColor(pal.primary);
            canvas.drawString(actLine, 24, 204);

            canvas.setTextColor(pal.dim);
            canvas.drawString("Modem powers completely OFF when you exit below.", 24, 228);

            // Bottom Hard-Off Exit Button
            canvas.fillRoundRect(75, 262, 330, 44, 8, 0x281014UL);
            canvas.drawRoundRect(75, 262, 330, 44, 8, 0xD83A3EUL);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_center);
            canvas.setTextColor(0xFFFFFFUL);
            canvas.drawString("TURN OFF WI-FI & EXIT", 240, 284);

            canvas.pushSprite(0, 0);
        }
        delay(2);
    }
}