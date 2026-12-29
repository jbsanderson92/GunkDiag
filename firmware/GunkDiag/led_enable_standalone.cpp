/*
 * GunkDiag(TM) - Clean-Room Saab NG9-3 Exterior LED Enable (UEC 0x24F / REC 0x249)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "led_enable_standalone.h"

#include <Arduino.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board_hal.h"
#include "backup_store.h"
#include "sd_compat.h"
#include "user_config.h"
#include "shared_protocol.h"
#include "icm_link.h"
#include "shared_state.h"
#include "boot_handoff.h"
#include "games/game_boot.h"
#include "icm2_ui.h"
#include "display_hw.h"
#include "ui_theme.h"
#include "gunkdong_usb_host.h"
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace {

constexpr uint16_t kUecTxId    = 0x24FU;
constexpr uint16_t kUecRxId    = 0x64FU;
constexpr uint16_t kRecTxId    = 0x249U;
constexpr uint16_t kRecRxId    = 0x649U;
constexpr uint16_t kAhmTxId    = 0x25EU;
constexpr uint16_t kAhmRxId    = 0x65EU;
constexpr uint8_t  kIbusIdx    = 1U;

constexpr uint8_t  kDidVin     = 0x90U;
constexpr uint8_t  kDidUecPwm  = 0x40U;
constexpr uint8_t  kDidUecBulb = 0x4DU;
constexpr uint8_t  kDidRecBulb = 0x45U;
constexpr uint8_t  kDidRecCfg  = 0x46U;

constexpr size_t   kMaxDidLen  = 16U;
constexpr uint32_t kBackupMagic= 0x314B424CUL; // 'LBK1'
const char* const  kBackupDir  = "/LIGHTING_BACKUPS";

struct __attribute__((packed)) StockLightingBackupBin {
    uint32_t magic;
    char     vin[18];
    uint8_t  uec40Len;
    uint8_t  uec4dLen;
    uint8_t  rec45Len;
    uint8_t  rec46Len;
    uint8_t  uec40[kMaxDidLen];
    uint8_t  uec4d[kMaxDidLen];
    uint8_t  rec45[kMaxDidLen];
    uint8_t  rec46[kMaxDidLen];
    uint16_t crc16;
};

struct DidImage {
    uint8_t live[kMaxDidLen];
    uint8_t edit[kMaxDidLen];
    uint8_t len;
    bool    valid;
};

EXT_RAM_BSS_ATTR DidImage s_uec4d;
EXT_RAM_BSS_ATTR DidImage s_uec40;
EXT_RAM_BSS_ATTR DidImage s_rec45;
EXT_RAM_BSS_ATTR DidImage s_rec46;
char     s_vin[18]            = "";
bool     s_loaded             = false;
bool     s_stockBackupPresent = false;
bool     s_towbarDetected     = false;
char     s_status[96]         = "Connect GunkDong USB-C & turn Ignition ON, then tap READ CAR LIGHTING CONFIG";
uint32_t s_statusCol          = 0U;
bool     s_dirty              = true;

EXT_RAM_BSS_ATTR UiThemePalette s_pal;
lgfx::LGFX_Sprite* s_spr = nullptr;

bool imageModified(const DidImage& img) {
    return img.valid && (memcmp(img.live, img.edit, img.len) != 0);
}

bool hasUnsavedEdits() {
    return imageModified(s_uec4d) || imageModified(s_uec40) || imageModified(s_rec45);
}

void setStatus(const char* msg, uint32_t col = 0U) {
    strncpy(s_status, msg, sizeof(s_status) - 1U);
    s_status[sizeof(s_status) - 1U] = '\0';
    s_statusCol = col;
    s_dirty     = true;
}

bool validVin17(const char* v) {
    if (!v || strlen(v) != 17U) return false;
    for (int i = 0; i < 17; ++i) {
        if (!isalnum(static_cast<unsigned char>(v[i]))) return false;
    }
    return true;
}

void buildStockBackupPath(char* out, size_t cap) {
    snprintf(out, cap, "%s/%s_stock_lighting.bin", kBackupDir, validVin17(s_vin) ? s_vin : "UNKNOWN_VIN");
}

// Clean-room GMLAN SW-CAN wakeup + ISO-TP $1A / $3B / $AE helpers over GunkDong
bool wakeSwcanIbus() {
    GunkDongLiveState st{};
    g_dongle.getLiveState(st);
    if (!st.protoReady) return false;
    if (!st.ibusActive) {
        if (!g_dongle.canSendSwcanWakeup(SaabDiag::BusType::IBUS_33K3, 0x100U)) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(150));
    } else {
        const uint8_t tp[8] = { 0xFEU, 0x01U, 0x3EU, 0U, 0U, 0U, 0U, 0U };
        (void)g_dongle.sendRawCan(kIbusIdx, 0x101U, tp, 8U, false);
    }
    return true;
}

bool readGmlanDid1A(uint16_t txId, uint16_t rxId, uint8_t did,
                    uint8_t* outBuf, uint8_t outCap, uint8_t& outLen) {
    outLen = 0U;
    const uint8_t req[2] = { 0x1AU, did };
    uint8_t rsp[64]{};
    uint16_t rspLen = 0U;
    uint8_t nrc = 0U;
    if (!g_dongle.transceiveHwIsotp(kIbusIdx, txId, rxId, req, 2U, rsp, sizeof(rsp), rspLen, 1200UL, true, &nrc)) {
        return false;
    }
    if (rspLen < 2U || rsp[0] != 0x5AU || rsp[1] != did) {
        return false;
    }
    const uint16_t payLen = static_cast<uint16_t>(rspLen - 2U);
    outLen = static_cast<uint8_t>((payLen > outCap) ? outCap : payLen);
    if (outLen > 0U && outBuf) {
        memcpy(outBuf, &rsp[2], outLen);
    }
    return true;
}

bool writeGmlanDid3B(uint16_t txId, uint16_t rxId, uint8_t did,
                     const uint8_t* data, uint8_t len) {
    if (!data || len == 0U || len > kMaxDidLen) return false;
    uint8_t req[2U + kMaxDidLen]{};
    req[0] = 0x3BU;
    req[1] = did;
    memcpy(&req[2], data, len);

    uint8_t rsp[32]{};
    uint16_t rspLen = 0U;
    uint8_t nrc = 0U;
    if (!g_dongle.transceiveHwIsotp(kIbusIdx, txId, rxId, req, static_cast<uint16_t>(2U + len),
                                    rsp, sizeof(rsp), rspLen, 1800UL, true, &nrc)) {
        return false;
    }
    return (rspLen >= 1U && rsp[0] == 0x7BU);
}

bool detectTowbarPresence() {
    // 1. Probe Trailer Hitch Module (AHM 0x25E -> 0x65E)
    uint8_t tmp[32]{};
    uint8_t tlen = 0U;
    if (readGmlanDid1A(kAhmTxId, kAhmRxId, kDidVin, tmp, sizeof(tmp), tlen)) {
        return true;
    }
    // 2. Check REC DID 0x46 / DID 0x45 trailer monitoring enable flag
    if (s_rec46.valid && s_rec46.len >= 1U && (s_rec46.live[0] & 0x01U) != 0U) {
        return true;
    }
    if (s_rec45.valid && s_rec45.len >= 3U && (s_rec45.live[2] & 0x04U) != 0U) {
        return true;
    }
    return false;
}

void savePristineBackupIfMissing() {
    s_stockBackupPresent = false;
    if (!validVin17(s_vin)) return;

    char path[72];
    buildStockBackupPath(path, sizeof(path));
    if (backupStoreExists(path) && backupStoreFileSize(path) >= sizeof(StockLightingBackupBin)) {
        s_stockBackupPresent = true;
        return;
    }
    StockLightingBackupBin bin{};
    bin.magic    = kBackupMagic;
    memcpy(bin.vin, s_vin, 18);
    bin.uec40Len = s_uec40.len;
    bin.uec4dLen = s_uec4d.len;
    bin.rec45Len = s_rec45.len;
    bin.rec46Len = s_rec46.valid ? s_rec46.len : 0U;
    memcpy(bin.uec40, s_uec40.live, s_uec40.len);
    memcpy(bin.uec4d, s_uec4d.live, s_uec4d.len);
    memcpy(bin.rec45, s_rec45.live, s_rec45.len);
    if (s_rec46.valid) memcpy(bin.rec46, s_rec46.live, s_rec46.len);
    bin.crc16 = gunkdong_crc16_ccitt(reinterpret_cast<const uint8_t*>(&bin),
                                     static_cast<uint32_t>(sizeof(bin) - sizeof(uint16_t)));

    s_stockBackupPresent = backupStoreWrite(path, reinterpret_cast<const uint8_t*>(&bin), sizeof(bin));
}

bool loadPristineBackupIntoEdit(char* msgOut, size_t msgCap) {
    if (!s_loaded) {
        snprintf(msgOut, msgCap, "Tap READ CAR LIGHTING CONFIG first");
        return false;
    }
    char path[72];
    buildStockBackupPath(path, sizeof(path));
    StockLightingBackupBin bin{};
    size_t got = 0U;
    if (!backupStoreRead(path, reinterpret_cast<uint8_t*>(&bin), sizeof(bin), got) ||
        got != sizeof(bin) || bin.magic != kBackupMagic) {
        snprintf(msgOut, msgCap, "No valid stock backup found for %s", s_vin);
        return false;
    }
    const uint16_t calc = gunkdong_crc16_ccitt(reinterpret_cast<const uint8_t*>(&bin),
                                               static_cast<uint32_t>(sizeof(bin) - sizeof(uint16_t)));
    if (calc != bin.crc16 || strcmp(bin.vin, s_vin) != 0) {
        snprintf(msgOut, msgCap, "Backup CRC or VIN mismatch");
        return false;
    }
    if (bin.uec40Len != s_uec40.len || bin.uec4dLen != s_uec4d.len || bin.rec45Len != s_rec45.len) {
        snprintf(msgOut, msgCap, "Backup DID length mismatch");
        return false;
    }
    memcpy(s_uec40.edit, bin.uec40, bin.uec40Len);
    memcpy(s_uec4d.edit, bin.uec4d, bin.uec4dLen);
    memcpy(s_rec45.edit, bin.rec45, bin.rec45Len);
    snprintf(msgOut, msgCap, "Stock backup loaded — tap SAVE LED SETTINGS TO CAR");
    return true;
}

// =============================================================================
// Verbatim ICM67 Saab Matte Switch-Card UI Layout (full 480x320 handheld panel)
// =============================================================================
struct Rect {
    int16_t x, y, w, h;
    bool contains(int16_t px, int16_t py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

constexpr int16_t kTop        = TOP_CROP_PIXELS;
constexpr int16_t kHdrH       = 28;
constexpr int16_t kActY       = kTop + kHdrH + 3;
constexpr int16_t kActUnreadH = 54;
constexpr int16_t kActSaveH   = 34;
constexpr int16_t kActQuickY  = kActY + kActSaveH + 3;
constexpr int16_t kActQuickH  = 28;
constexpr int16_t kStatusY    = kActQuickY + kActQuickH + 3;
constexpr int16_t kBodyY      = kStatusY + 18;
constexpr int16_t kBodyBot    = 319;
constexpr int16_t kBodyVisH   = kBodyBot - kBodyY;
constexpr int16_t kSecHdrH    = 30;
constexpr int16_t kRowH       = 44;
constexpr int16_t kExitRowH   = 46;
constexpr int16_t kScrollW    = 10;

const Rect kBtnReadUnread = {   6, kActY,      468, kActUnreadH };
const Rect kBtnSaveLoaded = {   6, kActY,      468, kActSaveH   };
const Rect kBtnAllLed     = {   6, kActQuickY, 152, kActQuickH  };
const Rect kBtnAllHalogen = { 164, kActQuickY, 152, kActQuickH  };
const Rect kBtnReRead     = { 322, kActQuickY, 152, kActQuickH  };

constexpr uint32_t kAmber = 0xF2A900UL;
constexpr uint32_t kRed   = 0xE04448UL;
constexpr uint32_t kGreen = 0x2FB36AUL;

struct LampChannelDef {
    const char* label;
    const char* subtitle;
    bool        isRear;
    uint8_t     byteIdx;
    uint8_t     mask;
};

const LampChannelDef kLampChannels[] = {
    { "Low Beam Headlights",         "Stops LED low-beam strobing & bulb-out alert",   false, 1U, 0x20U },
    { "High Beam Headlights",        "Stops LED main-beam pulse flash & alert",        false, 1U, 0x10U },
    { "Front Fog Lights",            "Disables cold/hot filament check on fog lamps",  false, 1U, 0x40U },
    { "Front Turn Signals",          "Stops front LED indicator strobe pulse",         false, 1U, 0x01U },
    { "Front Parking / Side Markers","Stops LED position & marker startup flicker",    false, 1U, 0x80U },
    { "Tail & Brake Lights",         "Disables rear tail & stop lamp filament checks", true,  1U, 0xA0U },
    { "Rear Turn Signals",           "Stops rear LED indicator pulse check",           true,  2U, 0x08U },
    { "Reverse Lights",              "Stops LED reverse lamp flicker when key is ON",  true,  1U, 0x10U },
    { "Rear Fog Light",              "Disables rear fog bulb-out filament check",      true,  1U, 0x40U },
    { "License Plate Lights",        "Stops license plate LED key-on strobe flash",    true,  1U, 0x08U },
};
constexpr int kFrontLampCount = 5;
constexpr int kTotalLampCount = static_cast<int>(sizeof(kLampChannels) / sizeof(kLampChannels[0]));

enum ListItemKind : uint8_t {
    ITEM_SEC_FRONT = 0,
    ITEM_LAMP      = 1,
    ITEM_SEC_REAR  = 2,
    ITEM_PREVIEW   = 3,
    ITEM_FACTORY   = 4,
    ITEM_EXIT      = 5
};

struct ListItemLayout {
    ListItemKind kind;
    int          lampIdx;
    int          yOff;
    int          h;
};

float s_scrollPx = 0.0f;
int   s_selItem  = -1;

int buildListLayout(ListItemLayout* out, int maxItems, int& outTotalH) {
    int n = 0;
    int y = 2;
    auto push = [&](ListItemKind kind, int lampIdx, int h) {
        if (n < maxItems) {
            if (out) out[n] = { kind, lampIdx, y, h };
            n++;
        }
        y += h + 3;
    };

    push(ITEM_SEC_FRONT, -1, kSecHdrH);
    for (int i = 0; i < kFrontLampCount; ++i) push(ITEM_LAMP, i, kRowH);
    push(ITEM_SEC_REAR, -1, kSecHdrH);
    for (int i = kFrontLampCount; i < kTotalLampCount; ++i) push(ITEM_LAMP, i, kRowH);
    if (s_loaded) {
        push(ITEM_PREVIEW, -1, 48);
    }
    if (s_loaded && s_stockBackupPresent) {
        push(ITEM_FACTORY, -1, 48);
    }
    push(ITEM_EXIT, -1, kExitRowH);
    outTotalH = y + 4;
    return n;
}

int maxScrollPx() {
    int totH = 0;
    (void)buildListLayout(nullptr, 24, totH);
    return (totH > kBodyVisH) ? (totH - kBodyVisH) : 0;
}

const DidImage& lampImgConst(const LampChannelDef& ch) { return ch.isRear ? s_rec45 : s_uec4d; }
DidImage&       lampImgMut(const LampChannelDef& ch)   { return ch.isRear ? s_rec45 : s_uec4d; }

bool lampIsAvailable(const LampChannelDef& ch) {
    const DidImage& b = lampImgConst(ch);
    return s_loaded && b.valid && ch.byteIdx < b.len;
}

bool lampIsLed(const LampChannelDef& ch) {
    const DidImage& b = lampImgConst(ch);
    if (!s_loaded || !b.valid || ch.byteIdx >= b.len) return false;
    return (b.edit[ch.byteIdx] & ch.mask) == 0U;
}

bool lampIsChanged(const LampChannelDef& ch) {
    const DidImage& b = lampImgConst(ch);
    if (!s_loaded || !b.valid || ch.byteIdx >= b.len) return false;
    return ((b.edit[ch.byteIdx] ^ b.live[ch.byteIdx]) & ch.mask) != 0U;
}

void setLampLedMode(const LampChannelDef& ch, bool enableLed) {
    DidImage& b = lampImgMut(ch);
    if (!s_loaded || !b.valid || ch.byteIdx >= b.len) return;
    if (enableLed) b.edit[ch.byteIdx] &= static_cast<uint8_t>(~ch.mask);
    else           b.edit[ch.byteIdx] |= ch.mask;
}

void applyAllLampsMode(bool enableLed) {
    if (!s_loaded) {
        setStatus("Tap READ CAR LIGHTING CONFIG first (Ignition ON)", kAmber);
        return;
    }
    for (int i = 0; i < kTotalLampCount; ++i) {
        setLampLedMode(kLampChannels[i], enableLed);
    }
    setStatus(enableLed ? "All front & rear lights set to LED — tap SAVE TO CAR"
                        : "All front & rear lights set to HALOGEN — tap SAVE TO CAR",
              kAmber);
}

lgfx::LovyanGFX& G() {
    if (s_spr) return *s_spr;
    return sa::tft();
}

void btn(const Rect& r, const char* label, bool enabled, bool accent, const lgfx::IFont* font = nullptr) {
    auto& g = G();
    const lgfx::IFont* f = font ? font : icm2UiFont24();
    const uint32_t hairline = uiBlendRgb(0x2D3843UL, s_pal.line, 110U);
    const uint32_t fill = !enabled ? uiBlendRgb(0x0B0F13UL, s_pal.panel, 64U)
                        : (accent ? uiBlendRgb(uiBlendRgb(0x162029UL, s_pal.card, 128U), s_pal.primary, 52U)
                                  : uiBlendRgb(0x10161CUL, s_pal.panel, 88U));
    const uint32_t bd   = !enabled ? s_pal.dim
                        : (accent ? uiBlendRgb(hairline, s_pal.primary, 168U) : hairline);
    const uint32_t txt  = !enabled ? s_pal.dim : (accent ? s_pal.bright : s_pal.primary);
    g.fillRoundRect(r.x, r.y, r.w, r.h, 5, fill);
    g.drawRoundRect(r.x, r.y, r.w, r.h, 5, bd);
    if (enabled && accent && r.w > 12 && r.h >= 24) {
        g.fillRect(r.x + 5, r.y + r.h - 3, r.w - 10, 2, s_pal.primary);
    }
    g.setFont(f);
    g.setTextDatum(MC_DATUM);
    g.setTextColor(txt);
    g.drawString(label, r.x + r.w / 2, r.y + r.h / 2);
}

template <typename Canvas>
void drawSectionHeader(Canvas& c, int ry, int rowW, const char* title, const char* sub) {
    const uint32_t well = uiRecessedWellCol(s_pal);
    const uint32_t rim  = uiBlendRgb(0x2D3843UL, s_pal.line, 118U);
    c.fillRoundRect(6, ry, rowW, kSecHdrH - 2, 4, well);
    c.drawRoundRect(6, ry, rowW, kSecHdrH - 2, 4, rim);
    c.fillRoundRect(9, ry + 5, 3, kSecHdrH - 12, 1, s_pal.primary);
    c.setTextDatum(ML_DATUM);
    c.setTextColor(s_pal.primary);
    c.drawString(title, 18, ry + (kSecHdrH - 2) / 2, icm2UiFont24());
    if (sub && sub[0] != '\0') {
        c.setTextDatum(MR_DATUM);
        c.setTextColor(uiSubtleTextCol(s_pal));
        c.drawString(sub, 6 + rowW - 10, ry + (kSecHdrH - 2) / 2, &fonts::Font2);
    }
}

template <typename Canvas>
void drawLampRow(Canvas& c, int ry, int rowW, bool sel, const LampChannelDef& ch) {
    const bool have  = lampIsAvailable(ch);
    const bool isLed = lampIsLed(ch);
    const bool chg   = lampIsChanged(ch);
    const char* swTxt = have ? (isLed ? "LED" : "HALOGEN") : "READ CAR";
    uiDrawIcmCardRow(c, 6, ry, rowW, kRowH - 2, s_pal, 0U, sel,
                     ch.label, ch.subtitle,
                     icm2UiFont24(), &fonts::Font2,
                     swTxt,
                     uiRecessedWellCol(s_pal), chg ? kAmber : 0U, have ? s_pal.bright : s_pal.dim,
                     false, chg ? kAmber : (isLed && have ? s_pal.primary : 0U),
                     kBodyY, kBodyBot, false, &fonts::Font2);
}

void pushFrame() {
    if (s_spr) {
        Spi2Guard guard(false);
        s_spr->pushSprite(0, 0);
    }
    if (g_displayHw.isRevealPending()) {
        g_displayHw.revealAfterFirstFrame(icmHandoffTargetPwm(200U), 220U, true);
    }
}

void renderFrameBody() {
    auto& g = G();
    const uint32_t hairline = uiBlendRgb(0x2D3843UL, s_pal.line, 110U);
    g.fillRect(0, 0, sa::kW, sa::kH, s_pal.bg);

    if (!s_spr) return;
    UiStripSpriteAdapter c(*s_spr, 0, sa::kH, sa::kW);

    uiDrawIcmHeaderBar(c, kTop, kHdrH, sa::kW,
                       6, 86, "BACK", false,
                       100, s_loaded ? (sa::kW - 92) : (sa::kW - 8), "LED ENABLER",
                       s_pal, 0U, icm2UiFont24());
    if (s_loaded) {
        uiDrawIcmPillBadge(c, sa::kW - 86, kTop + 3, 80, kHdrH - 6,
                           "UEC+REC", 0x0A2A16UL, kGreen, kGreen, &fonts::Font2, 4);
    }

    if (!s_loaded) {
        uiDrawIcmActionBtn(c, kBtnReadUnread.x, kBtnReadUnread.y, kBtnReadUnread.w, kBtnReadUnread.h,
                           "READ CAR LIGHTING CONFIG",
                           "Reads Front UEC (0x24F) & Rear REC (0x249) over USB-C",
                           UI_ACT_STYLE_PRIMARY, true,
                           s_pal, icm2UiFont24(), &fonts::Font2, 5);
    } else {
        const bool pend = hasUnsavedEdits();
        uiDrawIcmActionBtn(c, kBtnSaveLoaded.x, kBtnSaveLoaded.y, kBtnSaveLoaded.w, kBtnSaveLoaded.h,
                           pend ? "SAVE LED SETTINGS TO CAR" : "LED SETTINGS SYNCED TO CAR",
                           nullptr,
                           pend ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_SUCCESS, pend,
                           s_pal, icm2UiFont24(), &fonts::Font0, 5);

        uiDrawIcmActionBtn(c, kBtnAllLed.x, kBtnAllLed.y, kBtnAllLed.w, kBtnAllLed.h,
                           "ALL LED", nullptr,
                           UI_ACT_STYLE_ACCENT, false, s_pal, icm2UiFont24(), &fonts::Font0, 5);
        uiDrawIcmActionBtn(c, kBtnAllHalogen.x, kBtnAllHalogen.y, kBtnAllHalogen.w, kBtnAllHalogen.h,
                           "ALL HALOGEN", nullptr,
                           UI_ACT_STYLE_NEUTRAL, false, s_pal, icm2UiFont24(), &fonts::Font0, 5);
        uiDrawIcmActionBtn(c, kBtnReRead.x, kBtnReRead.y, kBtnReRead.w, kBtnReRead.h,
                           "RE-READ CAR", nullptr,
                           UI_ACT_STYLE_NEUTRAL, false, s_pal, icm2UiFont24(), &fonts::Font0, 5);
    }

    c.drawFastHLine(6, kStatusY - 1, sa::kW - 12, hairline);
    c.setTextDatum(ML_DATUM);
    c.setTextColor(s_statusCol ? s_statusCol : uiSubtleTextCol(s_pal));
    c.setClipRect(8, kStatusY, (s_loaded && hasUnsavedEdits()) ? 364 : (sa::kW - 16), 17);
    c.drawString(s_status, 8, kStatusY + 8, &fonts::Font2);
    c.clearClipRect();
    if (s_loaded && hasUnsavedEdits()) {
        c.setTextDatum(MR_DATUM);
        c.setTextColor(kAmber);
        c.drawString("UNSAVED", sa::kW - 8, kStatusY + 8, &fonts::Font2);
    }
    c.drawFastHLine(6, kBodyY - 1, sa::kW - 12, hairline);

    ListItemLayout items[24]{};
    int totalH = 0;
    const int nItems  = buildListLayout(items, 24, totalH);
    const int scrollY = static_cast<int>(lroundf(s_scrollPx));
    const int rowW    = sa::kW - kScrollW - 12;

    c.setClipRect(0, kBodyY, sa::kW, kBodyVisH);
    for (int i = 0; i < nItems; ++i) {
        const ListItemLayout& it = items[i];
        const int ry = kBodyY + it.yOff - scrollY;
        if ((ry + it.h) <= kBodyY || ry >= kBodyBot) continue;
        const bool sel = (i == s_selItem);

        switch (it.kind) {
            case ITEM_SEC_FRONT:
                drawSectionHeader(c, ry, rowW, "FRONT LIGHTS", "UEC 0x24F");
                break;
            case ITEM_SEC_REAR:
                drawSectionHeader(c, ry, rowW, "REAR LIGHTS", s_towbarDetected ? "REC 0x249 · TOWBAR" : "REC 0x249");
                break;
            case ITEM_LAMP:
                if (it.lampIdx >= 0 && it.lampIdx < kTotalLampCount) {
                    drawLampRow(c, ry, rowW, sel, kLampChannels[it.lampIdx]);
                }
                break;
            case ITEM_PREVIEW:
                uiDrawIcmCardRow(c, 6, ry, rowW, it.h - 2, s_pal, 0U, sel,
                                 "3-Second Live Lamp Test ($AE)",
                                 "Pulses UEC & REC lamps for 3s while watching 0x380 faults",
                                 icm2UiFont24(), &fonts::Font2,
                                 "3S TEST", uiRecessedWellCol(s_pal), s_pal.primary, s_pal.bright,
                                 false, s_pal.primary, kBodyY, kBodyBot, false, &fonts::Font2);
                break;
            case ITEM_FACTORY:
                uiDrawIcmCardRow(c, 6, ry, rowW, it.h - 2, s_pal, 0U, sel,
                                 "Restore Original Car Settings",
                                 "Loads /LIGHTING_BACKUPS/<VIN>_stock_lighting.bin",
                                 icm2UiFont24(), &fonts::Font2,
                                 "RESTORE", uiRecessedWellCol(s_pal), s_pal.line, s_pal.bright,
                                 false, 0U, kBodyY, kBodyBot, false, &fonts::Font2);
                break;
            case ITEM_EXIT:
                uiDrawIcmActionBtn(c, 6, ry, rowW, it.h - 2,
                                   "EXIT",
                                   "Return to APPS menu",
                                   UI_ACT_STYLE_NEUTRAL, sel,
                                   s_pal, icm2UiFont30(), &fonts::Font2, 5);
                break;
        }
    }
    c.clearClipRect();
    uiDrawIcmScrollbar(c, sa::kW - kScrollW - 2, kBodyY, kBodyVisH,
                       totalH, s_scrollPx, kScrollW, s_pal);
}

void render() {
    if (uiIsBusyLockActive()) return;
    if (s_spr) renderFrameBody();
    else { Spi2Guard guard(false); renderFrameBody(); }
    pushFrame();
    s_dirty = false;
}

enum TouchEvtType : uint8_t { TE_NONE = 0, TE_TAP, TE_BACK };
struct TouchEvt { TouchEvtType type; int16_t x, y; };

bool     s_tDown     = false;
bool     s_tDragging = false;
int16_t  s_tX0 = 0, s_tY0 = 0, s_tX1 = 0, s_tY1 = 0;
float    s_tScroll0 = 0.0f;
uint32_t s_tMs0 = 0;

TouchEvt pollTouch(bool allowBodyScroll = true) {
    TouchEvt e{ TE_NONE, 0, 0 };
    sa::TouchPt p[1];
    const uint8_t n = sa::readTouch(p, 1U);
    const uint32_t now = millis();
    if (n > 0U) {
        if (!s_tDown) {
            s_tDown     = true;
            s_tDragging = false;
            s_tX0 = s_tX1 = p[0].x;
            s_tY0 = s_tY1 = p[0].y;
            s_tScroll0  = s_scrollPx;
            s_tMs0      = now;
        } else {
            s_tX1 = p[0].x;
            s_tY1 = p[0].y;
            const int dx = s_tX1 - s_tX0;
            const int dy = s_tY1 - s_tY0;
            if (allowBodyScroll && s_tY0 >= kBodyY && s_tY0 < kBodyBot) {
                if (!s_tDragging && abs(dy) >= 10 && abs(dy) > abs(dx)) s_tDragging = true;
                if (s_tDragging) {
                    const float maxS = static_cast<float>(maxScrollPx());
                    float nextS = s_tScroll0 - static_cast<float>(dy);
                    if (nextS < 0.0f) nextS = 0.0f;
                    if (nextS > maxS) nextS = maxS;
                    const int prevYi = static_cast<int>(lroundf(s_scrollPx));
                    const int nextYi = static_cast<int>(lroundf(nextS));
                    s_scrollPx = nextS;
                    if (nextYi != prevYi) s_dirty = true;
                }
            }
        }
        return e;
    }
    if (!s_tDown) return e;
    s_tDown = false;
    const bool wasDrag = s_tDragging;
    s_tDragging = false;
    const int dx = s_tX1 - s_tX0;
    const int dy = s_tY1 - s_tY0;
    if (allowBodyScroll && s_tX0 <= 56 && dx >= 52 && abs(dx) > (abs(dy) * 2)) {
        e.type = TE_BACK;
        return e;
    }
    if (wasDrag) return e;

    if ((dx * dx + dy * dy) <= (24 * 24) && (now - s_tMs0) < 900UL) {
        e.type = TE_TAP;
        e.x    = s_tX0;
        e.y    = s_tY0;
    }
    return e;
}

bool modal(const char* title, const char* l1, const char* l2, const char* l3,
           const char* ok, const char* cancel, bool danger) {
    const Rect card    = { 30, 54, 420, 224 };
    const Rect bCancel = { 50, 218, 180, 46 };
    const Rect bOk     = cancel ? Rect{ 250, 218, 180, 46 } : Rect{ 150, 218, 180, 46 };
    auto draw = [&]() {
        renderFrameBody();
        auto& g = G();
        g.fillRect(0, 0, sa::kW, sa::kH, uiBlendRgb(s_pal.bg, 0x000000UL, 136U));
        g.fillRoundRect(card.x, card.y, card.w, card.h, 6, uiBlendRgb(0x10161CUL, s_pal.panel, 104U));
        g.drawRoundRect(card.x, card.y, card.w, card.h, 6, danger ? kRed : s_pal.primary);
        g.setTextDatum(MC_DATUM);
        g.setFont(icm2UiFont30());
        g.setTextColor(danger ? kRed : s_pal.primary);
        g.drawString(title, card.x + card.w / 2, card.y + 24);
        g.drawFastHLine(card.x + 18, card.y + 44, card.w - 36, uiBlendRgb(0x2D3843UL, s_pal.line, 110U));
        g.setFont(icm2UiFont24());
        g.setTextColor(s_pal.bright);
        if (l1) g.drawString(l1, card.x + card.w / 2, card.y + 68);
        g.setFont(&fonts::Font2);
        g.setTextColor(uiSubtleTextCol(s_pal));
        if (l2) g.drawString(l2, card.x + card.w / 2, card.y + 98);
        if (l3) g.drawString(l3, card.x + card.w / 2, card.y + 122);
        if (cancel) btn(bCancel, cancel, true, false, icm2UiFont24());
        btn(bOk, ok, true, true, icm2UiFont24());
    };
    if (s_spr) draw();
    else { Spi2Guard guard(false); draw(); }
    pushFrame();
    sa::waitRelease();
    s_tDown = false;
    bool result = false;
    for (;;) {
        const TouchEvt e = pollTouch(false);
        if (e.type == TE_TAP) {
            if (bOk.contains(e.x, e.y)) { result = true; break; }
            if (cancel && bCancel.contains(e.x, e.y)) { result = false; break; }
        }
        vTaskDelay(pdMS_TO_TICKS(12));
    }
    s_dirty = true;
    return result;
}

void busyStatus(const char* msg) {
    setStatus(msg, kAmber);
    uiDrawBusyLockModal("PLEASE WAIT...", msg);
}

bool carMoving() {
    GunkDongLiveState st{};
    g_dongle.getLiveState(st);
    return st.liveSpeedKph10 > 0U;
}

void doReadLighting() {
    if (s_loaded && hasUnsavedEdits()) {
        if (!modal("RE-READ CAR?", "Discard unsaved LED / Halogen changes?",
                   "Re-reads Front UEC & Rear REC settings from the car", nullptr,
                   "RE-READ", "CANCEL", false)) {
            return;
        }
    }
    GunkDongLiveState gd{};
    g_dongle.getLiveState(gd);
    if (!gd.usbAttached || !gd.protoReady) {
        setStatus("CONNECT GUNKDONG USB-C", kRed);
        return;
    }

    UiBusyLockScope busyScope("PLEASE WAIT...", "Waking SW-CAN Lighting Bus...");
    s_loaded = false;
    s_uec4d.valid = s_uec40.valid = s_rec45.valid = s_rec46.valid = false;
    (void)wakeSwcanIbus();

    busyStatus("Reading Front UEC (0x24F)...");
    uint8_t vinRaw[32]{};
    uint8_t vinLen = 0U;
    if (!readGmlanDid1A(kUecTxId, kUecRxId, kDidVin, vinRaw, sizeof(vinRaw), vinLen)) {
        setStatus("Could not reach Front UEC (0x24F) — check Ignition ON", kRed);
        return;
    }
    uint8_t o = 0U;
    for (uint8_t i = 0U; i < vinLen && o < 17U; ++i) {
        if (vinRaw[i] > 0x20U && vinRaw[i] < 0x7FU) s_vin[o++] = static_cast<char>(vinRaw[i]);
    }
    s_vin[o] = '\0';

    if (!readGmlanDid1A(kUecTxId, kUecRxId, kDidUecPwm,  s_uec40.live, kMaxDidLen, s_uec40.len) ||
        !readGmlanDid1A(kUecTxId, kUecRxId, kDidUecBulb, s_uec4d.live, kMaxDidLen, s_uec4d.len) ||
        s_uec40.len < 2U || s_uec4d.len < 4U) {
        setStatus("Front UEC lighting DID read failed — check Ignition ON", kRed);
        return;
    }

    busyStatus("Reading Rear REC (0x249)...");
    if (!readGmlanDid1A(kRecTxId, kRecRxId, kDidRecBulb, s_rec45.live, kMaxDidLen, s_rec45.len) ||
        s_rec45.len < 4U) {
        setStatus("Could not reach Rear REC (0x249) — check Ignition ON", kRed);
        return;
    }
    s_rec46.valid = readGmlanDid1A(kRecTxId, kRecRxId, kDidRecCfg, s_rec46.live, kMaxDidLen, s_rec46.len);

    memcpy(s_uec40.edit, s_uec40.live, s_uec40.len);
    memcpy(s_uec4d.edit, s_uec4d.live, s_uec4d.len);
    memcpy(s_rec45.edit, s_rec45.live, s_rec45.len);
    s_uec40.valid = s_uec4d.valid = s_rec45.valid = true;
    s_loaded = true;
    s_towbarDetected = detectTowbarPresence();

    busyStatus("Saving pristine lighting backup to MicroSD...");
    savePristineBackupIfMissing();
    setStatus(s_towbarDetected ? "Loaded (Towbar detected) — toggle lamps, then tap SAVE"
                               : "Car lighting loaded — toggle HALOGEN / LED, then tap SAVE",
              kGreen);
}

void doWriteLighting() {
    if (!s_loaded) {
        setStatus("Tap READ CAR LIGHTING CONFIG first", kAmber);
        return;
    }
    if (carMoving()) {
        (void)modal("CAR IS MOVING", "Stop the vehicle before saving", "Vehicle speed must be 0", nullptr, "OK", nullptr, true);
        return;
    }
    if (s_rec45.len >= 1U && s_rec45.edit[0] == 0U) {
        s_rec45.edit[0] = (s_rec45.live[0] != 0U) ? s_rec45.live[0] : 139U;
    }
    if (!hasUnsavedEdits()) {
        setStatus("All LED / Halogen settings are already saved to car", kGreen);
        return;
    }

    const bool rearTurnLed = (s_rec45.len >= 3U) && ((s_rec45.edit[2] & 0x08U) == 0U);
    if ((s_towbarDetected && imageModified(s_rec45)) ||
        (s_rec45.len >= 3U && (s_rec45.edit[2] & 0x04U) != 0U && rearTurnLed)) {
        if (!modal("TRAILER / TOWBAR GUARD", "Trailer / Towbar Installed — Override?",
                   "Disabling Rear Turn outage checks pauses automatic trailer bulb sense.",
                   "Confirm OVERRIDE only if trailer lighting is verified manually.",
                   "OVERRIDE", "CANCEL", true)) {
            return;
        }
    }

    const bool chgFront = imageModified(s_uec4d) || imageModified(s_uec40);
    const bool chgRear  = imageModified(s_rec45);
    const char* scopeLine = (chgFront && chgRear) ? "Updates Front UEC (0x24F) & Rear REC (0x249)"
                          : (chgFront             ? "Updates Front UEC (0x24F)"
                                                  : "Updates Rear REC (0x249)");
    if (!modal("SAVE LED SETTINGS", "Write lighting settings to car?", scopeLine,
               s_stockBackupPresent ? "Original stock lighting backed up in /LIGHTING_BACKUPS/"
                                    : "Warning: Insert MicroSD to back up stock lighting first",
               "SAVE", "CANCEL", !s_stockBackupPresent)) {
        return;
    }

    UiBusyLockScope busyScope("PLEASE WAIT...", "Writing LED Settings to Car...");
    (void)wakeSwcanIbus();

    if (imageModified(s_uec4d)) {
        busyStatus("Writing Front UEC DID 0x4D...");
        if (!writeGmlanDid3B(kUecTxId, kUecRxId, kDidUecBulb, s_uec4d.edit, s_uec4d.len)) {
            setStatus("Failed writing Front UEC DID 0x4D — check Ignition ON", kRed);
            return;
        }
        memcpy(s_uec4d.live, s_uec4d.edit, s_uec4d.len);
    }
    if (imageModified(s_uec40)) {
        busyStatus("Writing Front UEC DID 0x40...");
        if (!writeGmlanDid3B(kUecTxId, kUecRxId, kDidUecPwm, s_uec40.edit, s_uec40.len)) {
            setStatus("Failed writing Front UEC DID 0x40 — check Ignition ON", kRed);
            return;
        }
        memcpy(s_uec40.live, s_uec40.edit, s_uec40.len);
    }
    if (imageModified(s_rec45)) {
        busyStatus("Writing Rear REC DID 0x45...");
        if (!writeGmlanDid3B(kRecTxId, kRecRxId, kDidRecBulb, s_rec45.edit, s_rec45.len)) {
            setStatus("Failed writing Rear REC DID 0x45 — check Ignition ON", kRed);
            return;
        }
        memcpy(s_rec45.live, s_rec45.edit, s_rec45.len);
    }

    busyStatus("Verifying UEC & REC read-back...");
    uint8_t chk[kMaxDidLen]{};
    uint8_t chkLen = 0U;
    const bool okU = readGmlanDid1A(kUecTxId, kUecRxId, kDidUecBulb, chk, kMaxDidLen, chkLen) &&
                     (chkLen == s_uec4d.len) && (memcmp(chk, s_uec4d.live, chkLen) == 0);
    const bool okR = readGmlanDid1A(kRecTxId, kRecRxId, kDidRecBulb, chk, kMaxDidLen, chkLen) &&
                     (chkLen == s_rec45.len) && (memcmp(chk, s_rec45.live, chkLen) == 0);
    setStatus((okU && okR) ? "LED settings saved and verified on car!"
                           : "Saved, but verification differed — tap RE-READ CAR",
              (okU && okR) ? kGreen : kAmber);
}

void doThreeSecLampPreview() {
    if (carMoving()) {
        setStatus("Stop vehicle before running 3s Lamp Test", kRed);
        return;
    }
    UiBusyLockScope busyScope("3S LAMP PREVIEW", "Actuating UEC & REC lamps ($AE CPID 0x02)...");
    (void)wakeSwcanIbus();
    g_dongle.clear380FaultWatch();

    const uint8_t aeOn[7]  = { 0xAEU, 0x02U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U };
    const uint8_t aeOff[2] = { 0xAEU, 0x00U };
    uint8_t rsp[16]{};
    uint16_t rl = 0U;

    const uint32_t t0 = millis();
    while ((millis() - t0) < 3000UL) {
        (void)g_dongle.transceiveHwIsotp(kIbusIdx, kUecTxId, kUecRxId, aeOn, sizeof(aeOn), rsp, sizeof(rsp), rl, 350UL, false);
        (void)g_dongle.transceiveHwIsotp(kIbusIdx, kRecTxId, kRecRxId, aeOn, sizeof(aeOn), rsp, sizeof(rsp), rl, 350UL, false);
        vTaskDelay(pdMS_TO_TICKS(450));
    }
    (void)g_dongle.transceiveHwIsotp(kIbusIdx, kUecTxId, kUecRxId, aeOff, sizeof(aeOff), rsp, sizeof(rsp), rl, 350UL, false);
    (void)g_dongle.transceiveHwIsotp(kIbusIdx, kRecTxId, kRecRxId, aeOff, sizeof(aeOff), rsp, sizeof(rsp), rl, 350UL, false);

    uint8_t last380[8]{};
    const uint32_t faultMask = g_dongle.read380FaultWatch(last380);
    if (faultMask == 0U) {
        setStatus("3s Lamp Test PASS — 0 exterior bulb faults on 0x380", kGreen);
    } else {
        char buf[88];
        snprintf(buf, sizeof(buf), "3s Lamp Test: 0x380 bulb fault bits 0x%08lX observed",
                 static_cast<unsigned long>(faultMask));
        setStatus(buf, kAmber);
    }
}

void exitApp() {
    if (s_spr) {
        s_spr->deleteSprite();
        delete s_spr;
        s_spr = nullptr;
    }
    boardHalUnmountSd();
    icmExitStandaloneToIcm67();
}

void handleTap(int16_t x, int16_t y) {
    if (y >= kTop && y <= (kTop + kHdrH + 2) && x <= 104) {
        exitApp();
        return;
    }
    if (!s_loaded) {
        if (kBtnReadUnread.contains(x, y)) {
            doReadLighting();
            return;
        }
    } else {
        if (kBtnSaveLoaded.contains(x, y))   { doWriteLighting(); return; }
        if (kBtnAllLed.contains(x, y))       { applyAllLampsMode(true); return; }
        if (kBtnAllHalogen.contains(x, y))   { applyAllLampsMode(false); return; }
        if (kBtnReRead.contains(x, y))       { doReadLighting(); return; }
    }

    if (y < kBodyY || y >= kBodyBot) return;
    ListItemLayout items[24]{};
    int totalH = 0;
    const int nItems = buildListLayout(items, 24, totalH);
    const int relY   = static_cast<int>(lroundf(static_cast<float>(y - kBodyY) + s_scrollPx));

    for (int i = 0; i < nItems; ++i) {
        const ListItemLayout& it = items[i];
        if (relY >= it.yOff && relY < (it.yOff + it.h)) {
            s_selItem = i;
            s_dirty   = true;
            if (it.kind == ITEM_LAMP && it.lampIdx >= 0 && it.lampIdx < kTotalLampCount) {
                if (!s_loaded) {
                    setStatus("Tap READ CAR LIGHTING CONFIG at top first", kAmber);
                    return;
                }
                const LampChannelDef& ch = kLampChannels[it.lampIdx];
                const bool nextLed = !lampIsLed(ch);
                setLampLedMode(ch, nextLed);
                char msg[80];
                snprintf(msg, sizeof(msg), "%s: %s", ch.label, nextLed ? "LED (bulb check OFF)" : "HALOGEN (bulb check ON)");
                setStatus(msg, kAmber);
                return;
            }
            if (it.kind == ITEM_PREVIEW) {
                doThreeSecLampPreview();
                return;
            }
            if (it.kind == ITEM_FACTORY) {
                if (!modal("RESTORE ORIGINAL", "Load stock lighting backup?",
                           "Restores /LIGHTING_BACKUPS/<VIN>_stock_lighting.bin.",
                           "Tap SAVE LED SETTINGS TO CAR afterwards to write.",
                           "RESTORE", "CANCEL", false)) {
                    return;
                }
                char m[96];
                const bool ok = loadPristineBackupIntoEdit(m, sizeof(m));
                setStatus(m, ok ? kAmber : kRed);
                return;
            }
            if (it.kind == ITEM_EXIT) {
                exitApp();
                return;
            }
            return;
        }
    }
}

void ledEnableUiTask(void* arg) {
    (void)arg;
    UiThemeConfig cfg = makeStockSaabTheme();
    loadThemeNvs(cfg);
    computeThemePalette(cfg, s_pal);
    s_statusCol = 0U;

    s_spr = new lgfx::LGFX_Sprite(&sa::tft());
    if (s_spr) {
        s_spr->setColorDepth(16);
        s_spr->setPsram(true);
        if (!s_spr->createSprite(sa::kW, sa::kH)) {
            delete s_spr;
            s_spr = nullptr;
        }
    }
    if (!sa::sdReady()) {
        setStatus("MicroSD not found — insert MicroSD to save stock lighting backup", kAmber);
    }
    sa::waitRelease();
    for (;;) {
        if (uiConsumeBusyLockDirty()) s_dirty = true;
        if (s_dirty && !uiIsBusyLockActive()) render();
        const TouchEvt e = pollTouch();
        if (e.type == TE_BACK) exitApp();
        else if (e.type == TE_TAP) handleTap(e.x, e.y);
        vTaskDelay(pdMS_TO_TICKS(12));
    }
}

} // namespace

void ledEnableStandaloneRun(IcmLinkPort* port, IcmRouter* router) {
    (void)port;
    (void)router;
    (void)icmHandoffApplySavedTime();
    sa::initHardware(true);
    g_displayHw.setAutoRevealOnFirstFrame(false);
    xTaskCreatePinnedToCore(ledEnableUiTask, "GD_LedUi", 16384, nullptr, 12, nullptr, 1);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

// =============================================================================
// In-Process Non-Blocking Session & Worker (ESP32-P4 Keep-BLE-Alive Mode)
// =============================================================================
namespace {

enum LedInProcJob : uint8_t {
    LED_JOB_NONE = 0,
    LED_JOB_READ = 1,
    LED_JOB_SAVE = 2,
    LED_JOB_PREVIEW3S = 3
};

struct LedInProcWorkspace {
    DidImage uec4d;
    DidImage uec40;
    DidImage rec45;
    DidImage rec46;
    char     vin[18];
    bool     loaded;
    bool     stockBackupPresent;
    bool     towbarDetected;
    volatile bool busy;
    volatile bool writeActive;
    volatile uint32_t seq;
    char     status[96];
};

SemaphoreHandle_t   s_ledInProcMtx    = nullptr;
LedInProcWorkspace* s_ledWs           = nullptr;
TaskHandle_t        s_ledWorkerHandle = nullptr;

void ensureLedInProcMtx() {
    if (!s_ledInProcMtx) s_ledInProcMtx = xSemaphoreCreateMutex();
}

void ledWsSetStatus(LedInProcWorkspace* ws, const char* msg) {
    if (!ws) return;
    strncpy(ws->status, msg ? msg : "", sizeof(ws->status) - 1U);
    ws->status[sizeof(ws->status) - 1U] = '\0';
    ws->seq = ws->seq + 1U;
}

bool ledWsImgMod(const DidImage& img) {
    return img.valid && (memcmp(img.live, img.edit, img.len) != 0);
}

void ledInProcWorkerEntry(void* arg) {
    const LedInProcJob job = static_cast<LedInProcJob>(reinterpret_cast<uintptr_t>(arg));
    ensureLedInProcMtx();

    GunkDongLiveState gd{};
    g_dongle.getLiveState(gd);
    const bool linkOk = gd.usbAttached && gd.protoReady;

    if (job == LED_JOB_READ) {
        if (!linkOk) {
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs) ledWsSetStatus(s_ledWs, "CONNECT GUNKDONG USB-C");
                xSemaphoreGive(s_ledInProcMtx);
            }
        } else {
            (void)wakeSwcanIbus();
            DidImage u40{}, u4d{}, r45{}, r46{};
            char vinBuf[18]{};
            uint8_t vinRaw[32]{};
            uint8_t vinLen = 0U;
            bool ok = readGmlanDid1A(kUecTxId, kUecRxId, kDidVin, vinRaw, sizeof(vinRaw), vinLen);
            if (!ok) {
                if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                    if (s_ledWs) ledWsSetStatus(s_ledWs, "No Front UEC (0x24F) reply - check Key ON");
                    xSemaphoreGive(s_ledInProcMtx);
                }
            } else {
                uint8_t o = 0U;
                for (uint8_t i = 0U; i < vinLen && o < 17U; ++i) {
                    if (vinRaw[i] > 0x20U && vinRaw[i] < 0x7FU) vinBuf[o++] = static_cast<char>(vinRaw[i]);
                }
                vinBuf[o] = '\0';

                if (!readGmlanDid1A(kUecTxId, kUecRxId, kDidUecPwm, u40.live, kMaxDidLen, u40.len) ||
                    !readGmlanDid1A(kUecTxId, kUecRxId, kDidUecBulb, u4d.live, kMaxDidLen, u4d.len) ||
                    u40.len < 2U || u4d.len < 4U) {
                    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                        if (s_ledWs) ledWsSetStatus(s_ledWs, "Front UEC DID read failed - check Key ON");
                        xSemaphoreGive(s_ledInProcMtx);
                    }
                } else if (!readGmlanDid1A(kRecTxId, kRecRxId, kDidRecBulb, r45.live, kMaxDidLen, r45.len) ||
                           r45.len < 4U) {
                    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                        if (s_ledWs) ledWsSetStatus(s_ledWs, "No Rear REC (0x249) reply - check Key ON");
                        xSemaphoreGive(s_ledInProcMtx);
                    }
                } else {
                    r46.valid = readGmlanDid1A(kRecTxId, kRecRxId, kDidRecCfg, r46.live, kMaxDidLen, r46.len);
                    memcpy(u40.edit, u40.live, u40.len);
                    memcpy(u4d.edit, u4d.live, u4d.len);
                    memcpy(r45.edit, r45.live, r45.len);
                    u40.valid = u4d.valid = r45.valid = true;

                    uint8_t ahmTmp[32]{};
                    uint8_t ahmLen = 0U;
                    const bool tow = readGmlanDid1A(kAhmTxId, kAhmRxId, kDidVin, ahmTmp, sizeof(ahmTmp), ahmLen) ||
                                     (r46.valid && r46.len >= 1U && (r46.live[0] & 0x01U) != 0U) ||
                                     (r45.len >= 3U && (r45.live[2] & 0x04U) != 0U);

                    bool bakOk = false;
                    if (validVin17(vinBuf)) {
                        char path[72];
                        snprintf(path, sizeof(path), "%s/%s_stock_lighting.bin", kBackupDir, vinBuf);
                        if (backupStoreExists(path) && backupStoreFileSize(path) >= sizeof(StockLightingBackupBin)) {
                            bakOk = true;
                        } else {
                            StockLightingBackupBin bin{};
                            bin.magic    = kBackupMagic;
                            memcpy(bin.vin, vinBuf, 18);
                            bin.uec40Len = u40.len;
                            bin.uec4dLen = u4d.len;
                            bin.rec45Len = r45.len;
                            bin.rec46Len = r46.valid ? r46.len : 0U;
                            memcpy(bin.uec40, u40.live, u40.len);
                            memcpy(bin.uec4d, u4d.live, u4d.len);
                            memcpy(bin.rec45, r45.live, r45.len);
                            if (r46.valid) memcpy(bin.rec46, r46.live, r46.len);
                            bin.crc16 = gunkdong_crc16_ccitt(reinterpret_cast<const uint8_t*>(&bin),
                                                             static_cast<uint32_t>(sizeof(bin) - sizeof(uint16_t)));
                            bakOk = backupStoreWrite(path, reinterpret_cast<const uint8_t*>(&bin), sizeof(bin));
                        }
                    }

                    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                        if (s_ledWs) {
                            s_ledWs->uec40 = u40;
                            s_ledWs->uec4d = u4d;
                            s_ledWs->rec45 = r45;
                            s_ledWs->rec46 = r46;
                            memcpy(s_ledWs->vin, vinBuf, 18);
                            s_ledWs->loaded             = true;
                            s_ledWs->towbarDetected     = tow;
                            s_ledWs->stockBackupPresent = bakOk;
                            ledWsSetStatus(s_ledWs, tow ? "Loaded (Towbar detected) - toggle LED/Halogen"
                                                        : "Loaded - toggle LED/Halogen, then tap Save");
                        }
                        xSemaphoreGive(s_ledInProcMtx);
                    }
                }
            }
        }
    } else if (job == LED_JOB_SAVE) {
        if (!linkOk) {
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs) ledWsSetStatus(s_ledWs, "CONNECT GUNKDONG USB-C");
                xSemaphoreGive(s_ledInProcMtx);
            }
        } else if (carMoving()) {
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs) ledWsSetStatus(s_ledWs, "Stop vehicle before writing lighting DIDs");
                xSemaphoreGive(s_ledInProcMtx);
            }
        } else {
            DidImage u40{}, u4d{}, r45{};
            bool loaded = false;
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs && s_ledWs->loaded) {
                    if (s_ledWs->rec45.len >= 1U && s_ledWs->rec45.edit[0] == 0U) {
                        s_ledWs->rec45.edit[0] = (s_ledWs->rec45.live[0] != 0U) ? s_ledWs->rec45.live[0] : 139U;
                    }
                    u40    = s_ledWs->uec40;
                    u4d    = s_ledWs->uec4d;
                    r45    = s_ledWs->rec45;
                    loaded = true;
                    s_ledWs->writeActive = true;
                    ledWsSetStatus(s_ledWs, "Writing UEC & REC lighting DIDs ($3B)...");
                }
                xSemaphoreGive(s_ledInProcMtx);
            }
            if (loaded) {
                (void)wakeSwcanIbus();
                bool ok = true;
                if (ledWsImgMod(u4d)) {
                    if (!writeGmlanDid3B(kUecTxId, kUecRxId, kDidUecBulb, u4d.edit, u4d.len)) ok = false;
                    else memcpy(u4d.live, u4d.edit, u4d.len);
                }
                if (ok && ledWsImgMod(u40)) {
                    if (!writeGmlanDid3B(kUecTxId, kUecRxId, kDidUecPwm, u40.edit, u40.len)) ok = false;
                    else memcpy(u40.live, u40.edit, u40.len);
                }
                if (ok && ledWsImgMod(r45)) {
                    if (!writeGmlanDid3B(kRecTxId, kRecRxId, kDidRecBulb, r45.edit, r45.len)) ok = false;
                    else memcpy(r45.live, r45.edit, r45.len);
                }
                uint8_t chk[kMaxDidLen]{};
                uint8_t chkLen = 0U;
                const bool vU = ok && readGmlanDid1A(kUecTxId, kUecRxId, kDidUecBulb, chk, kMaxDidLen, chkLen) &&
                                (chkLen == u4d.len) && (memcmp(chk, u4d.live, chkLen) == 0);
                const bool vR = ok && readGmlanDid1A(kRecTxId, kRecRxId, kDidRecBulb, chk, kMaxDidLen, chkLen) &&
                                (chkLen == r45.len) && (memcmp(chk, r45.live, chkLen) == 0);

                if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                    if (s_ledWs) {
                        s_ledWs->uec40 = u40;
                        s_ledWs->uec4d = u4d;
                        s_ledWs->rec45 = r45;
                        s_ledWs->writeActive = false;
                        ledWsSetStatus(s_ledWs, !ok ? "Write failed ($3B) - check Ignition ON"
                                                    : ((vU && vR) ? "LED settings saved & verified on car!"
                                                                  : "Saved (re-read recommended to verify)"));
                    }
                    xSemaphoreGive(s_ledInProcMtx);
                }
            }
        }
    } else if (job == LED_JOB_PREVIEW3S) {
        if (!linkOk) {
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs) ledWsSetStatus(s_ledWs, "CONNECT GUNKDONG USB-C");
                xSemaphoreGive(s_ledInProcMtx);
            }
        } else if (carMoving()) {
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                if (s_ledWs) ledWsSetStatus(s_ledWs, "Stop vehicle before 3s Lamp Test");
                xSemaphoreGive(s_ledInProcMtx);
            }
        } else {
            (void)wakeSwcanIbus();
            g_dongle.clear380FaultWatch();
            const uint8_t aeOn[7]  = { 0xAEU, 0x02U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x00U };
            const uint8_t aeOff[2] = { 0xAEU, 0x00U };
            uint8_t rsp[16]{};
            uint16_t rl = 0U;
            const uint32_t t0 = millis();
            while ((millis() - t0) < 3000UL) {
                (void)g_dongle.transceiveHwIsotp(kIbusIdx, kUecTxId, kUecRxId, aeOn, sizeof(aeOn), rsp, sizeof(rsp), rl, 350UL, false);
                (void)g_dongle.transceiveHwIsotp(kIbusIdx, kRecTxId, kRecRxId, aeOn, sizeof(aeOn), rsp, sizeof(rsp), rl, 350UL, false);
                vTaskDelay(pdMS_TO_TICKS(450));
            }
            (void)g_dongle.transceiveHwIsotp(kIbusIdx, kUecTxId, kUecRxId, aeOff, sizeof(aeOff), rsp, sizeof(rsp), rl, 350UL, false);
            (void)g_dongle.transceiveHwIsotp(kIbusIdx, kRecTxId, kRecRxId, aeOff, sizeof(aeOff), rsp, sizeof(rsp), rl, 350UL, false);
            uint8_t last380[8]{};
            const uint32_t faultMask = g_dongle.read380FaultWatch(last380);
            if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(300)) == pdTRUE) {
                if (s_ledWs) {
                    if (faultMask == 0U) {
                        ledWsSetStatus(s_ledWs, "3s Lamp Test PASS - 0 faults on 0x380");
                    } else {
                        char buf[88];
                        snprintf(buf, sizeof(buf), "3s Test: 0x380 fault mask 0x%08lX",
                                 static_cast<unsigned long>(faultMask));
                        ledWsSetStatus(s_ledWs, buf);
                    }
                }
                xSemaphoreGive(s_ledInProcMtx);
            }
        }
    }

    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(300)) == pdTRUE) {
        if (s_ledWs) {
            s_ledWs->writeActive = false;
            s_ledWs->busy        = false;
            s_ledWs->seq         = s_ledWs->seq + 1U;
        }
        xSemaphoreGive(s_ledInProcMtx);
    }
    s_ledWorkerHandle = nullptr;
    vTaskDelete(nullptr);
}

bool spawnLedInProcJob(LedInProcJob job, const char* startStatus) {
    ensureLedInProcMtx();
    if (!s_ledWs || s_ledWorkerHandle != nullptr) return false;
    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    if (!s_ledWs || s_ledWs->busy) {
        xSemaphoreGive(s_ledInProcMtx);
        return false;
    }
    s_ledWs->busy = true;
    ledWsSetStatus(s_ledWs, startStatus);
    xSemaphoreGive(s_ledInProcMtx);

    BaseType_t rc = xTaskCreatePinnedToCore(
        ledInProcWorkerEntry, "Task_LedWork", 8192,
        reinterpret_cast<void*>(static_cast<uintptr_t>(job)), 9, &s_ledWorkerHandle, 1);
    if (rc != pdPASS) {
        if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (s_ledWs) {
                s_ledWs->busy = false;
                ledWsSetStatus(s_ledWs, "Worker spawn failed");
            }
            xSemaphoreGive(s_ledInProcMtx);
        }
        s_ledWorkerHandle = nullptr;
        return false;
    }
    return true;
}

} // namespace

bool ledEnableInProcOpen() {
    ensureLedInProcMtx();
    if (s_ledWs) return true;
    void* mem = heap_caps_calloc(1U, sizeof(LedInProcWorkspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) mem = heap_caps_calloc(1U, sizeof(LedInProcWorkspace), MALLOC_CAP_8BIT);
    if (!mem) return false;
    LedInProcWorkspace* ws = static_cast<LedInProcWorkspace*>(mem);
    ws->seq = 1U;
    ledWsSetStatus(ws, "Tap Read Car Lighting Config (Key ON)");
    xSemaphoreTake(s_ledInProcMtx, portMAX_DELAY);
    s_ledWs = ws;
    xSemaphoreGive(s_ledInProcMtx);
    return true;
}

void ledEnableInProcClose() {
    ensureLedInProcMtx();
    for (uint8_t w = 0U; w < 80U && s_ledWorkerHandle != nullptr; ++w) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(300)) == pdTRUE) {
        if (s_ledWs && s_ledWorkerHandle == nullptr) {
            heap_caps_free(s_ledWs);
            s_ledWs = nullptr;
        }
        xSemaphoreGive(s_ledInProcMtx);
    }
}

bool ledEnableInProcIsOpen() {
    return s_ledWs != nullptr;
}

bool ledEnableInProcIsBusy() {
    return s_ledWs && s_ledWs->busy;
}

bool ledEnableInProcIsWriteActive() {
    return s_ledWs && s_ledWs->writeActive;
}

uint32_t ledEnableInProcStateSeq() {
    return s_ledWs ? s_ledWs->seq : 0U;
}

bool ledEnableInProcIsLoaded() {
    return s_ledWs && s_ledWs->loaded;
}

bool ledEnableInProcHasUnsavedEdits() {
    if (!s_ledWs || !s_ledWs->loaded) return false;
    return ledWsImgMod(s_ledWs->uec4d) || ledWsImgMod(s_ledWs->uec40) || ledWsImgMod(s_ledWs->rec45);
}

bool ledEnableInProcHasStockBackup() {
    return s_ledWs && s_ledWs->stockBackupPresent;
}

bool ledEnableInProcTowbarDetected() {
    return s_ledWs && s_ledWs->towbarDetected;
}

const char* ledEnableInProcVin() {
    return (s_ledWs && s_ledWs->vin[0]) ? s_ledWs->vin : "--";
}

const char* ledEnableInProcStatusText() {
    return s_ledWs ? s_ledWs->status : "";
}

int ledEnableInProcLampCount() {
    return kTotalLampCount;
}

const char* ledEnableInProcLampLabel(int idx) {
    if (idx < 0 || idx >= kTotalLampCount) return "";
    return kLampChannels[idx].label;
}

bool ledEnableInProcLampAvailable(int idx) {
    if (!s_ledWs || !s_ledWs->loaded || idx < 0 || idx >= kTotalLampCount) return false;
    const LampChannelDef& ch = kLampChannels[idx];
    const DidImage& img = ch.isRear ? s_ledWs->rec45 : s_ledWs->uec4d;
    return img.valid && ch.byteIdx < img.len;
}

bool ledEnableInProcLampIsLed(int idx) {
    if (!ledEnableInProcLampAvailable(idx)) return false;
    const LampChannelDef& ch = kLampChannels[idx];
    const DidImage& img = ch.isRear ? s_ledWs->rec45 : s_ledWs->uec4d;
    return (img.edit[ch.byteIdx] & ch.mask) == 0U;
}

bool ledEnableInProcLampChanged(int idx) {
    if (!ledEnableInProcLampAvailable(idx)) return false;
    const LampChannelDef& ch = kLampChannels[idx];
    const DidImage& img = ch.isRear ? s_ledWs->rec45 : s_ledWs->uec4d;
    return ((img.edit[ch.byteIdx] ^ img.live[ch.byteIdx]) & ch.mask) != 0U;
}

void ledEnableInProcToggleLamp(int idx) {
    if (!s_ledWs || s_ledWs->busy || !ledEnableInProcLampAvailable(idx)) return;
    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_ledWs && !s_ledWs->busy) {
            const LampChannelDef& ch = kLampChannels[idx];
            DidImage& img = ch.isRear ? s_ledWs->rec45 : s_ledWs->uec4d;
            const bool nextLed = (img.edit[ch.byteIdx] & ch.mask) != 0U;
            if (nextLed) img.edit[ch.byteIdx] &= static_cast<uint8_t>(~ch.mask);
            else         img.edit[ch.byteIdx] |= ch.mask;
            char msg[80];
            snprintf(msg, sizeof(msg), "%s -> %s", ch.label, nextLed ? "LED" : "HALOGEN");
            ledWsSetStatus(s_ledWs, msg);
        }
        xSemaphoreGive(s_ledInProcMtx);
    }
}

void ledEnableInProcSetAllLamps(bool enableLed) {
    if (!s_ledWs || s_ledWs->busy || !s_ledWs->loaded) return;
    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_ledWs && !s_ledWs->busy && s_ledWs->loaded) {
            for (int i = 0; i < kTotalLampCount; ++i) {
                const LampChannelDef& ch = kLampChannels[i];
                DidImage& img = ch.isRear ? s_ledWs->rec45 : s_ledWs->uec4d;
                if (img.valid && ch.byteIdx < img.len) {
                    if (enableLed) img.edit[ch.byteIdx] &= static_cast<uint8_t>(~ch.mask);
                    else           img.edit[ch.byteIdx] |= ch.mask;
                }
            }
            ledWsSetStatus(s_ledWs, enableLed ? "All lamps staged LED - tap Save to Car"
                                              : "All lamps staged HALOGEN - tap Save to Car");
        }
        xSemaphoreGive(s_ledInProcMtx);
    }
}

bool ledEnableInProcRequestRead() {
    return spawnLedInProcJob(LED_JOB_READ, "Reading UEC (0x24F) & REC (0x249)...");
}

bool ledEnableInProcRequestSave() {
    return spawnLedInProcJob(LED_JOB_SAVE, "Writing LED config to UEC & REC ($3B)...");
}

bool ledEnableInProcRequestPreview3s() {
    return spawnLedInProcJob(LED_JOB_PREVIEW3S, "Running 3s Lamp Test ($AE CPID 0x02)...");
}

bool ledEnableInProcRestoreStockToEdit(char* msgOut, size_t msgCap) {
    if (!s_ledWs || !s_ledWs->loaded) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "Read Car Lighting first");
        return false;
    }
    char path[72];
    snprintf(path, sizeof(path), "%s/%s_stock_lighting.bin",
             kBackupDir, validVin17(s_ledWs->vin) ? s_ledWs->vin : "UNKNOWN_VIN");
    StockLightingBackupBin bin{};
    size_t got = 0U;
    if (!backupStoreRead(path, reinterpret_cast<uint8_t*>(&bin), sizeof(bin), got) ||
        got != sizeof(bin) || bin.magic != kBackupMagic) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "No stock backup found");
        return false;
    }
    const uint16_t calc = gunkdong_crc16_ccitt(reinterpret_cast<const uint8_t*>(&bin),
                                               static_cast<uint32_t>(sizeof(bin) - sizeof(uint16_t)));
    if (calc != bin.crc16 || strcmp(bin.vin, s_ledWs->vin) != 0) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "Backup CRC / VIN mismatch");
        return false;
    }
    if (xSemaphoreTake(s_ledInProcMtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_ledWs && bin.uec40Len == s_ledWs->uec40.len &&
            bin.uec4dLen == s_ledWs->uec4d.len && bin.rec45Len == s_ledWs->rec45.len) {
            memcpy(s_ledWs->uec40.edit, bin.uec40, bin.uec40Len);
            memcpy(s_ledWs->uec4d.edit, bin.uec4d, bin.uec4dLen);
            memcpy(s_ledWs->rec45.edit, bin.rec45, bin.rec45Len);
            ledWsSetStatus(s_ledWs, "Stock backup loaded - tap Save to Car");
            xSemaphoreGive(s_ledInProcMtx);
            if (msgOut && msgCap) snprintf(msgOut, msgCap, "STOCK BACKUP STAGED");
            return true;
        }
        xSemaphoreGive(s_ledInProcMtx);
    }
    if (msgOut && msgCap) snprintf(msgOut, msgCap, "DID length mismatch");
    return false;
}
