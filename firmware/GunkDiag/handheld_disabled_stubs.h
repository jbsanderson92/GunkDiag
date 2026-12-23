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

// ---- ACC Auto Start disabled stubs ----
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
    uint8_t driverTemp        = 44U;
    uint8_t passengerTemp     = 44U;
    uint8_t startFan          = 0U;
    uint8_t startAirflow      = 0U;
    uint8_t acMode            = 0U;
    uint8_t recircMode        = 0U;
    uint8_t driverSeatHeat    = 0U;
    uint8_t passengerSeatHeat = 0U;
    uint8_t warmupEnable      = 0U;
    uint8_t warmupHalfC       = 142U;
    uint8_t warmupFan         = 0U;
    uint8_t warmupAirflow     = 0U;
    uint8_t coldDefrostAssist = 0U;
};

struct AccLiveStatusSnapshot {
    AccAutoRunState runState            = ACC_RUN_DISABLED;
    bool            busPassive          = true;
    bool            busBlocked          = true;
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

inline void accAutoLoadNvs() {}
inline void accAutoGetConfig(AccAutoConfig& c) { c = AccAutoConfig{}; }
inline void accAutoSetConfig(const AccAutoConfig&, bool) {}
inline void accAutoGetLiveStatus(AccLiveStatusSnapshot& s) { s = AccLiveStatusSnapshot{}; }
inline void accAutoRequestTestApply() {}
inline uint8_t accStepCabinTemp(uint8_t cur, int, bool) { return cur; }
inline uint8_t accStepWarmupTemp(uint8_t cur, int, bool) { return cur; }
inline const char* accRunStateBadgeText(const AccLiveStatusSnapshot&) { return "OFF"; }
inline const char* accTempSettingLabel(uint8_t, bool, char* b, size_t c, bool = false) { if (b && c) b[0] = '\0'; return ""; }
inline const char* accFanSettingLabel(uint8_t) { return "OFF"; }
inline const char* accAirflowSettingLabel(uint8_t) { return "AUTO"; }
inline const char* accAcModeSettingLabel(uint8_t) { return "AUTO"; }
inline const char* accRecircSettingLabel(uint8_t) { return "AUTO"; }
inline const char* accSeatHeatLabel(uint8_t, bool, bool, char* b, size_t c, bool = false) { if (b && c) b[0] = '\0'; return "OFF"; }
inline const char* accWarmupTempLabel(uint8_t, bool, char* b, size_t c, bool = false) { if (b && c) b[0] = '\0'; return ""; }
inline const char* accColdDefrostLabel(uint8_t, bool, char* b, size_t c, bool = false) { if (b && c) b[0] = '\0'; return "OFF"; }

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

#define S3_FW_SD_IMAGE_PATH "/FIRMWARE/gunkdiag.bin"
inline bool s3FwSdImageCheck(uint32_t& sizeOut, char* msg, size_t msgCap) {
    sizeOut = 0U;
    if (msg && msgCap) msg[0] = '\0';
    return false;
}
inline void s3FwEnterUsbDownloadMode(const UiThemePalette&) {}
inline void s3FwRunSdUpdate(const UiThemePalette&) {}

#endif // GUNKDIAG_HANDHELD_DISABLED_STUBS_H_
