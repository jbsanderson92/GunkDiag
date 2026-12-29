/*
 * GunkDiag(TM) - Inline No-Op Stubs for Permanently Removed Fixed-Car / SID Subsystems
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Ensures GunkDiag links zero SID-HPD renderer, zero ACC auto-start, zero dash
 * button/crank/window spoofing, zero USB MSC SD hijack, and zero ICM2 head-unit code.
 */
#pragma once
#ifndef GUNKDIAG_HANDHELD_DISABLED_STUBS_H_
#define GUNKDIAG_HANDHELD_DISABLED_STUBS_H_

#include <LovyanGFX.hpp>
#include <stddef.h>
#include <stdint.h>
#include "shared_state.h"
#include "ui_theme.h"

// ---- SID page & alert bit constants (no SID-HPD driver or renderer exists in GunkDiag) ----
static constexpr uint8_t SID_PAGE_CLOCK_TEMP   = 0U;
static constexpr uint8_t SID_PAGE_BOOST_ENGINE = 1U;
static constexpr uint8_t SID_PAGE_BATT_BUS     = 2U;
static constexpr uint8_t SID_PAGE_SPEED_TRIP   = 3U;
static constexpr uint8_t SID_PAGE_CUSTOM       = 4U;
static constexpr uint8_t SID_PAGE_STD_COUNT    = 4U;
static constexpr uint8_t SID_PAGE_TOTAL        = 5U;


static constexpr size_t  SID_PANEL_GREEN_W      = 384U;
static constexpr size_t  SID_PANEL_GREEN_H      = 64U;
static constexpr size_t  SID_PANEL_GREEN_STRIDE = 48U;
static constexpr size_t  SID_PANEL_GREEN_BYTES  = 3072U;

static constexpr uint8_t CSID_SLOT_COUNT  = 6U;
static constexpr uint8_t CSID_TOK_COUNT   = 1U;
static constexpr uint8_t CSID_TAG_MAX_LEN = 8U;

struct CustomSidConfig {
    uint8_t labeledFormat = 1U;
    uint8_t slots[CSID_SLOT_COUNT]{};
    char    customTag[CSID_TAG_MAX_LEN + 1]{};
};

inline void customSidLoadNvs() {}
inline void customSidSetDefaults(CustomSidConfig& c) { c = CustomSidConfig{}; }
inline void customSidGetConfig(CustomSidConfig& c) { c = CustomSidConfig{}; }
inline void customSidSetConfig(const CustomSidConfig&, bool) {}
inline const char* customSidTokenName(uint8_t) { return "OFF"; }
inline void sidRenderPagePreviewFb(uint8_t, const CustomSidConfig&, const VehicleStateSnapshot&,
                                   bool, bool, bool, uint8_t* fb, uint8_t, bool) {
    if (fb) {
        for (size_t i = 0; i < SID_PANEL_GREEN_BYTES; ++i) fb[i] = 0U;
    }
}

// ---- Dash / Trunk / Crank / ICM2 disabled stubs ----
static constexpr uint16_t CRANK_PBUS_CAN_ID     = 0x380U;
static constexpr float    TRUNK_MAX_SPEED_MPH   = 5.0f;
static constexpr uint16_t TRUNK_MAX_SPEED_KPH10 = 80U;
static constexpr uint16_t TRUNK_AE_CAN_ID       = 0x249U;

enum TrunkTxFeedback : uint8_t {
    TRUNK_FB_NONE        = 0,
    TRUNK_FB_SENT_OK     = 1,
    TRUNK_FB_ERR_OFFLINE = 2
};

inline TrunkTxFeedback dashCanCtrlConsumeTrunkFeedback() { return TRUNK_FB_NONE; }
inline bool dashCanCtrlIsCranking() { return false; }
inline const char* icm2MarriageStatusLabel(const VehicleStateSnapshot&) { return "OBD CLIENT"; }

// ---- ACC Auto Start (openACC 12758248CA -> GunkDong C6 NVS "gd_auto") ----
#include <Preferences.h>
#include <stdio.h>
#include <math.h>
#include "gunkdong_usb_host.h"

static constexpr uint8_t ACC_FAN_COUNT       = 12U;
static constexpr uint8_t ACC_AIR_COUNT       = 7U;
static constexpr uint8_t ACC_AC_COUNT        = 3U;
static constexpr uint8_t ACC_REC_COUNT       = 4U;
static constexpr uint8_t ACC_SEAT_HEAT_COUNT = 4U;

enum AccAutoRunState : uint8_t {
    ACC_RUN_DISABLED    = 0,
    ACC_RUN_WAIT_ZERO   = 1,
    ACC_RUN_ARMED       = 2,
    ACC_RUN_SETTLE_WAIT = 3,
    ACC_RUN_APPLY_STG1  = 4,
    ACC_RUN_STAGE1_DONE = 5,
    ACC_RUN_APPLY_STG2  = 6,
    ACC_RUN_WARMUP_DONE = 7,
    ACC_RUN_TEST_APPLY  = 8
};

struct AccAutoConfig {
    uint8_t masterEnable      = 0U;
    uint8_t zoneSyncBoth      = 1U;
    uint8_t driverTemp        = 44U; // 22.0 C / 72 F
    uint8_t passengerTemp     = 44U;
    uint8_t startFan          = 1U;  // AUTO
    uint8_t startAirflow      = 1U;  // AUTO
    uint8_t acMode            = 1U;  // A/C AUTO
    uint8_t recircMode        = 1U;  // AUTO
    uint8_t driverSeatHeat    = 0U;
    uint8_t passengerSeatHeat = 0U;
    uint8_t warmupEnable      = 0U;
    uint8_t warmupHalfC       = 142U; // 71.0 C / 160 F
    uint8_t warmupFan         = 1U;
    uint8_t warmupAirflow     = 1U;
    uint8_t coldDefrostAssist = 0U;
};

struct AccLiveStatusSnapshot {
    AccAutoRunState runState            = ACC_RUN_DISABLED;
    bool            busPassive          = false;
    bool            busBlocked          = false;
    bool            accOnline           = false;
    bool            acCompressorReq     = false;
    bool            coolingFanReq       = false;
    bool            stage1Done          = false;
    bool            stage2Done          = false;
    bool            defrostAssistActive = false;
    bool            seatHeatAutoActive  = false;
    uint8_t         accMode575          = 0U;
    uint8_t         raw545[8]{};
    uint32_t        lastAccRxMs         = 0U;
    uint32_t        txStepCount         = 0U;
};

inline AccAutoConfig& gdAccAutoCfgRef() {
    static AccAutoConfig s_cfg{};
    return s_cfg;
}

inline bool& gdAccTestReqFlag() {
    static bool s_req = false;
    return s_req;
}

inline void accAutoLoadNvs() {
    static bool s_loaded = false;
    if (s_loaded) return;
    s_loaded = true;
    Preferences p;
    if (p.begin("gd_acc", true)) {
        AccAutoConfig tmp{};
        if (p.getBytes("cfg", &tmp, sizeof(tmp)) == sizeof(tmp)) {
            gdAccAutoCfgRef() = tmp;
        }
        p.end();
    }
}

inline void accAutoGetConfig(AccAutoConfig& c) {
    accAutoLoadNvs();
    c = gdAccAutoCfgRef();
}

void gdPushAutonomousCfgToDongle(bool triggerTestAcc = false);

inline void accAutoSetConfig(const AccAutoConfig& c, bool saveNvs) {
    accAutoLoadNvs();
    gdAccAutoCfgRef() = c;
    if (saveNvs) {
        Preferences p;
        if (p.begin("gd_acc", false)) {
            p.putBytes("cfg", &c, sizeof(c));
            p.end();
        }
    }
    gdPushAutonomousCfgToDongle(false);
}

inline void accAutoGetLiveStatus(AccLiveStatusSnapshot& s) {
    accAutoLoadNvs();
    s = AccLiveStatusSnapshot{};
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool conn = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    // 0xFFF0 ELM327 phone attached over BLE -> dongle CAN routing belongs to the phone
    const bool elmPhoneLock = conn && !ls.usbAttached && ((ls.hbFlags & GD_HB_FLG_ELM_BLE_MODE) != 0U);
    s.accOnline  = conn && ls.ibusActive;
    s.busBlocked = !conn || (ls.autoKillLayer != 0U) || elmPhoneLock;
    s.busPassive = !conn;
    if (gdAccAutoCfgRef().masterEnable == 0U) {
        s.runState = ACC_RUN_DISABLED;
    } else if (gdAccTestReqFlag()) {
        s.runState = ACC_RUN_TEST_APPLY;
    } else if (ls.liveRpm >= 900U) {
        s.runState   = ACC_RUN_STAGE1_DONE;
        s.stage1Done = true;
    } else {
        s.runState = ACC_RUN_ARMED;
    }
}

inline void accAutoRequestTestApply() {
    gdAccTestReqFlag() = true;
    gdPushAutonomousCfgToDongle(true);
    gdAccTestReqFlag() = false;
}

inline uint8_t accStepCabinTemp(uint8_t cur, int dir, bool /*useF*/) {
    static const uint8_t kSeq[] = {
        0U, 1U,
        30U, 31U, 32U, 33U, 34U, 35U, 36U, 37U, 38U, 39U,
        40U, 41U, 42U, 43U, 44U, 45U, 46U, 47U, 48U, 49U,
        50U, 51U, 52U, 53U, 54U, 55U
    };
    constexpr int kN = static_cast<int>(sizeof(kSeq) / sizeof(kSeq[0]));
    int idx = 16; // 44 = 22.0C
    for (int i = 0; i < kN; ++i) {
        if (kSeq[i] == cur) { idx = i; break; }
    }
    idx = (idx + ((dir >= 0) ? 1 : -1) + kN) % kN;
    return kSeq[idx];
}

inline uint8_t accStepWarmupTemp(uint8_t cur, int dir, bool /*useF*/) {
    int v = (cur < 98U || cur > 176U) ? 142 : static_cast<int>(cur);
    v += (dir >= 0) ? 4 : -4;
    if (v > 176) v = 98;
    if (v < 98)  v = 176;
    return static_cast<uint8_t>(v);
}

inline const char* accRunStateBadgeText(const AccLiveStatusSnapshot& s) {
    if (s.runState == ACC_RUN_DISABLED)   return "OFF";
    if (s.busBlocked)                     return "KILL-LOCK";
    if (s.runState == ACC_RUN_TEST_APPLY) return "APPLYING";
    if (s.stage1Done)                     return "APPLIED";
    return "ARMED 9440";
}

inline const char* accTempSettingLabel(uint8_t v, bool useF, char* b, size_t c, bool = false) {
    if (!b || c == 0U) return "";
    if (v == 0U) { snprintf(b, c, "KEEP"); return b; }
    if (v == 1U) { snprintf(b, c, "LO");   return b; }
    if (v >= 55U){ snprintf(b, c, "HI");   return b; }
    const float degC = static_cast<float>(v) * 0.5f;
    if (useF) snprintf(b, c, "%d\xC2\xB0" "F", static_cast<int>(lroundf(degC * 1.8f + 32.0f)));
    else      snprintf(b, c, "%.1f\xC2\xB0" "C", degC);
    return b;
}

inline const char* accFanSettingLabel(uint8_t v) {
    static const char* const k[12] = {
        "KEEP", "AUTO", "10%", "20%", "30%", "40%",
        "50%", "60%", "70%", "80%", "90%", "100%"
    };
    return k[v % 12U];
}

inline const char* accAirflowSettingLabel(uint8_t v) {
    static const char* const k[7] = {
        "KEEP", "AUTO", "DEFROST", "VENT", "FLOOR", "VENT+FLR", "DEF+FLR"
    };
    return k[v % 7U];
}

inline const char* accAcModeSettingLabel(uint8_t v) {
    static const char* const k[3] = { "KEEP", "A/C AUTO", "ECON (OFF)" };
    return k[v % 3U];
}

inline const char* accRecircSettingLabel(uint8_t v) {
    static const char* const k[4] = { "KEEP", "AUTO", "FRESH", "RECIRC" };
    return k[v % 4U];
}

inline const char* accSeatHeatLabel(uint8_t v, bool, bool useF, char* b, size_t c, bool = false) {
    if (!b || c == 0U) return "KEEP";
    if (v == 0U) snprintf(b, c, "KEEP");
    else if (v == 1U) snprintf(b, c, "OFF");
    else if (v == 2U) snprintf(b, c, "OEM AUTO");
    else snprintf(b, c, useF ? "<=38\xC2\xB0" "F HI" : "<=3\xC2\xB0" "C HI");
    return b;
}

inline const char* accWarmupTempLabel(uint8_t halfC, bool useF, char* b, size_t c, bool = false) {
    if (!b || c == 0U) return "";
    const float degC = static_cast<float>((halfC < 98U || halfC > 176U) ? 142U : halfC) * 0.5f;
    if (useF) snprintf(b, c, "%d\xC2\xB0" "F", static_cast<int>(lroundf(degC * 1.8f + 32.0f)));
    else      snprintf(b, c, "%.0f\xC2\xB0" "C", degC);
    return b;
}

inline const char* accColdDefrostLabel(uint8_t v, bool useF, char* b, size_t c, bool = false) {
    if (!b || c == 0U) return v ? "ON" : "OFF";
    snprintf(b, c, v ? (useF ? "ON (<=38F)" : "ON (<=3C)") : "OFF");
    return b;
}

// ---- USB SD MSC & S3 FW Update disabled stubs (USB OTG port is dedicated to GunkDong Host) ----
enum UsbSdState : uint8_t {
    USB_SD_STATE_NOT_READY     = 0,
    USB_SD_STATE_MOUNTED_TO_PC = 1,
    USB_SD_STATE_EJECTED_BY_PC = 2
};

enum UsbSdExitResult : uint8_t {
    USB_SD_EXIT_NEEDS_CONFIRM = 0,
    USB_SD_EXIT_DONE_OK       = 1,
    USB_SD_EXIT_DONE_NO_SD    = 2
};

struct UsbSdAppSnapshot {
    bool       supportedBuild   = false;
    bool       active           = false;
    UsbSdState state            = USB_SD_STATE_NOT_READY;
    uint32_t   sectorCount      = 0U;
    uint16_t   sectorSize       = 512U;
    uint64_t   capacityBytes    = 0ULL;
    uint32_t   readSectors      = 0U;
    uint32_t   writeSectors     = 0U;
    uint32_t   ioErrors         = 0U;
    bool       readActive       = false;
    bool       writeActive      = false;
    bool       ejectedByHost    = false;
    bool       confirmExitArmed = false;
    bool       localSdOk        = false;
    uint64_t   localCardBytes   = 0ULL;
    uint64_t   localTotalBytes  = 0ULL;
    uint64_t   localUsedBytes   = 0ULL;
    bool       rtcSynced        = false;
};

struct UsbSdUiDrawArgs {
    LGFX_Sprite*          sp;
    int16_t               stripY;
    int16_t               stripH;
    int16_t               bodyTopY;
    int16_t               bodyBotY;
    const UiThemePalette* pal;
    const lgfx::IFont*    font24;
    const lgfx::IFont*    font30;
};

inline bool            usbSdAppIsActive() { return false; }
inline bool            usbSdAppIsSupportedBuild() { return false; }
inline UsbSdState      usbSdAppEnter() { return USB_SD_STATE_NOT_READY; }
inline UsbSdExitResult usbSdAppRequestExit(uint32_t) { return USB_SD_EXIT_DONE_OK; }
inline bool            usbSdAppForceExitAndRemount() { return true; }
inline void            usbSdAppRefreshLocalStats() {}
inline void            usbSdAppTick(uint32_t) {}
inline uint32_t        usbSdAppComputeUiHash(uint32_t, uint32_t) { return 0U; }
inline void            usbSdAppGetSnapshot(uint32_t, UsbSdAppSnapshot& s) { s = UsbSdAppSnapshot{}; }
inline bool            usbSdAppHitExitButton(int16_t, int16_t, int16_t, int16_t) { return false; }
inline void            usbSdAppDrawScreen(const UsbSdUiDrawArgs&, uint32_t) {}

#include "fw_update_modes.h"

#endif // GUNKDIAG_HANDHELD_DISABLED_STUBS_H_
