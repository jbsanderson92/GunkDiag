/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#include "boot_handoff.h"

#include <Preferences.h>
#include <esp_app_format.h>
#include <esp_attr.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "board_hal.h"
#include "gunkdong_ble_client.h"
#include "sd_compat.h"
#include "shared_protocol.h"
#include "shared_state.h"
#include "sd_logger.h"
#include "display_hw.h"

extern void icm2UiPostNonFaultToast(const char* msg) __attribute__((weak));
extern void flashFlightNoteIntentionalReboot() __attribute__((weak));

RTC_NOINIT_ATTR static IcmBootHandoff g_icmBootHandoff;
static IcmBootHandoff s_bootCopy{};

static bool     s_visPrepared     = false;
static uint8_t  s_visStyle        = ICM_TRANS_OFF;
static uint8_t  s_visPwm          = 200U;
static uint32_t s_visAccent       = 0x30FF60UL;

static bool     s_retPrepared     = false;
static uint16_t s_retScreen       = 0U;
static int16_t  s_retScroll       = 0;
static int16_t  s_retSel          = 0;

static bool     s_gameCfgPrepared = false;
static char     s_gameRomName[64] = "";
static uint8_t  s_doomCheatMask   = 0U;
static uint8_t  s_laraCheatMask   = 0U;
static uint8_t  s_returnGameId    = 0xFFU;

namespace {

constexpr const char* kHandoffNvsNs  = "gd_handoff";
constexpr const char* kHandoffNvsKey = "state";

uint32_t handoffCrc32(const IcmBootHandoff& h) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&h);
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < sizeof(IcmBootHandoff); ++i) {
        if (i >= offsetof(IcmBootHandoff, xorChecksum) &&
            i < offsetof(IcmBootHandoff, crc32) + sizeof(uint32_t)) {
            continue;
        }
        crc ^= p[i];
        for (uint8_t b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320UL & (-(static_cast<int32_t>(crc & 1U))));
        }
    }
    return ~crc;
}

uint32_t handoffChecksum(const IcmBootHandoff& h) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&h);
    uint32_t acc = 0xA5C3E1F0UL;
    for (size_t i = 0; i < sizeof(IcmBootHandoff); i++) {
        if (i >= offsetof(IcmBootHandoff, xorChecksum) &&
            i < offsetof(IcmBootHandoff, crc32) + sizeof(uint32_t)) {
            continue;
        }
        acc = ((acc << 5) | (acc >> 27)) ^ p[i];
    }
    return acc;
}

bool handoffStructValid(const IcmBootHandoff& h) {
    return h.magic == ICM_BOOT_HANDOFF_MAGIC &&
           h.magicInv == ICM_BOOT_HANDOFF_MAGIC_INV &&
           h.xorChecksum == handoffChecksum(h) &&
           h.crc32 == handoffCrc32(h);
}

bool handoffLoadNvs(IcmBootHandoff& out) {
    Preferences p;
    if (!p.begin(kHandoffNvsNs, true)) return false;
    IcmBootHandoff tmp{};
    const size_t got = p.getBytes(kHandoffNvsKey, &tmp, sizeof(tmp));
    p.end();
    if (got != sizeof(IcmBootHandoff) || !handoffStructValid(tmp)) return false;
    out = tmp;
    return true;
}

void handoffSaveNvs(const IcmBootHandoff& src) {
    Preferences p;
    if (p.begin(kHandoffNvsNs, false)) {
        p.putBytes(kHandoffNvsKey, &src, sizeof(src));
        p.end();
    }
}

bool handoffValid() {
    if (esp_reset_reason() != ESP_RST_SW) return false;
    // Always prioritize NVS ("gd_handoff") so cross-partition ota_0 <-> ota_1 hops
    // are immune to per-binary .rtc_noinit linker address differences!
    IcmBootHandoff nvsCopy{};
    if (handoffLoadNvs(nvsCopy)) {
        g_icmBootHandoff = nvsCopy;
        return true;
    }
    return handoffStructValid(g_icmBootHandoff);
}

void handoffSeal() {
    g_icmBootHandoff.magic       = ICM_BOOT_HANDOFF_MAGIC;
    g_icmBootHandoff.magicInv    = ICM_BOOT_HANDOFF_MAGIC_INV;
    g_icmBootHandoff.xorChecksum = handoffChecksum(g_icmBootHandoff);
    g_icmBootHandoff.crc32       = handoffCrc32(g_icmBootHandoff);
    handoffSaveNvs(g_icmBootHandoff);
}

void handoffZeroDisarmBoth() {
    memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
    memset(&s_bootCopy, 0, sizeof(s_bootCopy));
    Preferences p;
    if (p.begin(kHandoffNvsNs, false)) {
        p.remove(kHandoffNvsKey);
        p.end();
    }
}

void copyField(char* dst, size_t cap, const char* src) {
    memset(dst, 0, cap);
    if (src) strncpy(dst, src, cap - 1U);
}

int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= (m <= 2U) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153U * (m + (m > 2U ? static_cast<unsigned>(-3) : 9U)) + 2U) / 5U + d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

constexpr int64_t kMinPlausibleEpoch = 1704067200LL;
constexpr int64_t kMinRtcEpoch       = 1735689600LL;

volatile bool s_clockRtcSynced = false;
volatile bool s_clockTrusted   = false;

bool snapshotEpoch(const VehicleStateSnapshot& st, int64_t& out) {
    if (st.rtcHour < 0 || st.rtcMin < 0 || st.rtcYear < 2020U || st.rtcYear > 2099U ||
        st.rtcMonth < 1U || st.rtcMonth > 12U || st.rtcDay < 1U || st.rtcDay > 31U) {
        return false;
    }
    const int sec = (st.rtcSec >= 0 && st.rtcSec < 60) ? st.rtcSec : 0;
    out = daysFromCivil(st.rtcYear, st.rtcMonth, st.rtcDay) * 86400LL +
          st.rtcHour * 3600LL + st.rtcMin * 60LL + sec;
    return true;
}

void stampVisual(IcmBootHandoff& h) {
    h.transitionStyle = icmHandoffTransitionStyle();
    h.lastPwmDuty     = s_visPrepared ? s_visPwm : icmHandoffTargetPwm(200U);
    h.accentRgb       = icmHandoffAccentRgb(0x30FF60UL);
    h.visualValid     = 1U;
}

void stampReturnMenu(IcmBootHandoff& h) {
    if (s_retPrepared) {
        h.returnMenuScreen = s_retScreen;
        h.returnMenuScroll = s_retScroll;
        h.returnMenuSel    = s_retSel;
        h.returnMenuValid  = 1U;
    } else if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.returnMenuValid == 1U) {
        h.returnMenuScreen = s_bootCopy.returnMenuScreen;
        h.returnMenuScroll = s_bootCopy.returnMenuScroll;
        h.returnMenuSel    = s_bootCopy.returnMenuSel;
        h.returnMenuValid  = 1U;
    }
    if (s_returnGameId <= 4U) {
        h.returnGameId = s_returnGameId;
    } else if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.returnGameId <= 4U) {
        h.returnGameId = s_bootCopy.returnGameId;
    } else {
        h.returnGameId = 0xFFU;
    }
}

void silentBlackout() {
    g_displayHw.blackoutForReboot(icmHandoffTransitionStyle(), icmHandoffAccentRgb(0x30FF60UL));
}

bool switchBootPartitionTo(esp_partition_subtype_t subtype) {
    const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_APP, subtype, nullptr);
    if (!part) return false;
    return esp_ota_set_boot_partition(part) == ESP_OK;
}

bool isValidExternalOta1Arcade() {
    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
    if (!part) return false;
    esp_image_header_t hdr{};
    if (esp_partition_read(part, 0U, &hdr, sizeof(hdr)) != ESP_OK) return false;
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.segment_count == 0U || hdr.segment_count > 16U) {
        return false;
    }
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (hdr.chip_id != ESP_CHIP_ID_ESP32P4) return false;
  #if defined(CONFIG_ESP32P4_REV_MIN_FULL) && (CONFIG_ESP32P4_REV_MIN_FULL >= 300)
    // Reject prev3-only (max_chip_rev_full < 300) ota_1 images on postv3 ESP32-P4 silicon;
    // Arduino ESP32 postv3 elf2image stamps min_chip_rev_full=0, max_chip_rev_full=0xFFFF.
    if (hdr.max_chip_rev_full != 0U && hdr.max_chip_rev_full < 300U) return false;
  #endif
#endif
    return true;
}

} // namespace

void icmHandoffPrepareVisual(uint8_t transitionStyle, uint8_t targetPwm, uint32_t accentRgb) {
    s_visPrepared = true;
    s_visStyle    = (transitionStyle < ICM_TRANS_COUNT) ? transitionStyle : static_cast<uint8_t>(ICM_TRANS_OFF);
    s_visPwm      = (targetPwm != 0U) ? targetPwm : 200U;
    s_visAccent   = (accentRgb != 0U) ? accentRgb : 0x30FF60UL;
    icmSaveTransitionAccentNvs(s_visAccent);
}

uint8_t icmHandoffTransitionStyle() {
    if (s_visPrepared) return s_visStyle;
    if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.visualValid == 1U &&
        s_bootCopy.transitionStyle < ICM_TRANS_COUNT) {
        return s_bootCopy.transitionStyle;
    }
    return icmLoadTransitionStyleNvs();
}

uint8_t icmHandoffTargetPwm(uint8_t fallback) {
    if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.visualValid == 1U &&
        s_bootCopy.lastPwmDuty != 0U) {
        return s_bootCopy.lastPwmDuty;
    }
    return fallback;
}

uint32_t icmHandoffAccentRgb(uint32_t fallback) {
    if (s_visPrepared && s_visAccent != 0U) return s_visAccent;
    if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.visualValid == 1U &&
        s_bootCopy.accentRgb != 0U) {
        return s_bootCopy.accentRgb;
    }
    const uint32_t nvsAcc = icmLoadTransitionAccentNvs();
    return (nvsAcc != 0U) ? nvsAcc : fallback;
}

void icmHandoffPrepareReturnMenu(uint16_t screen, int16_t scrollPx, int16_t selIdx) {
    s_retPrepared = true;
    s_retScreen   = screen;
    s_retScroll   = scrollPx;
    s_retSel      = selIdx;
    if (handoffValid()) {
        g_icmBootHandoff.returnMenuScreen = screen;
        g_icmBootHandoff.returnMenuScroll = scrollPx;
        g_icmBootHandoff.returnMenuSel    = selIdx;
        g_icmBootHandoff.returnMenuValid  = 1U;
        handoffSeal();
    }
}

void icmHandoffPrepareGameConfig(const char* romName, uint8_t doomCheats, uint8_t laraCheats,
                                 uint8_t activeGameId) {
    s_gameCfgPrepared = true;
    copyField(s_gameRomName, sizeof(s_gameRomName), romName);
    s_doomCheatMask = doomCheats;
    s_laraCheatMask = laraCheats;
    if (activeGameId <= 4U) {
        s_returnGameId = activeGameId;
    }
}

void icmSilentBlackoutForReboot() {
    if (!handoffValid()) {
        memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
    }
    VehicleStateSnapshot st{};
    readSnapshot(st);
    const bool carAwake = (st.powerMode != ICM_PWR_SLEEP_OFF) || (st.ign060Word != 0U);
    g_icmBootHandoff.savedWasCarAwake = carAwake ? 1U : 0U;
    g_icmBootHandoff.savedPowerMode   = st.powerMode;
    stampVisual(g_icmBootHandoff);
    stampReturnMenu(g_icmBootHandoff);
    if (s_gameCfgPrepared) {
        copyField(g_icmBootHandoff.gameRomName, sizeof(g_icmBootHandoff.gameRomName), s_gameRomName);
        g_icmBootHandoff.doomCheatMask = s_doomCheatMask;
        g_icmBootHandoff.laraCheatMask = s_laraCheatMask;
    }
    handoffSeal();
    silentBlackout();
}

void icmHandoffPreserveForTech2Boot() {
    if (esp_reset_reason() == ESP_RST_SW && handoffValid()) {
        s_bootCopy = g_icmBootHandoff;
    } else {
        memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
    }
    g_icmBootHandoff.targetMode              = ICM_BOOT_NORMAL;
    g_icmBootHandoff.returningFromStandalone = 1U;
    stampReturnMenu(g_icmBootHandoff);
    handoffSeal();
}

void icmHandoffColdBootSanitize() {
    // Cancel bootloader OTA rollback immediately so neither ota_0 nor ota_1 can ever enter ESP_OTA_IMG_ABORTED
    esp_ota_mark_app_valid_cancel_rollback();

    const esp_partition_t* runPart = esp_ota_get_running_partition();
    const bool runningOta1 = (runPart != nullptr && runPart->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1);
    const esp_reset_reason_t reason = esp_reset_reason();

    if (reason != ESP_RST_SW) {
        // Cold power-on / brownout / panic / watchdog: disarm NVS + RTC_NOINIT immediately.
        // If we booted in ota_1 (GunkArcade_GPL), bounce straight back to ota_0 (GunkDiag).
        handoffZeroDisarmBoth();
        if (runningOta1 && switchBootPartitionTo(ESP_PARTITION_SUBTYPE_APP_OTA_0)) {
            esp_restart();
        }
        return;
    }

    // Authoritative NVS snapshot FIRST (eliminates cross-binary .rtc_noinit linker offset drift!)
    IcmBootHandoff nvsH{};
    if (handoffLoadNvs(nvsH)) {
        g_icmBootHandoff = nvsH;
        return;
    }
    if (runningOta1) {
        // Software reset into ota_1 with no valid NVS handoff -> return immediately to ota_0
        handoffZeroDisarmBoth();
        if (switchBootPartitionTo(ESP_PARTITION_SUBTYPE_APP_OTA_0)) {
            esp_restart();
        }
        return;
    }
    if (!handoffStructValid(g_icmBootHandoff)) {
        handoffZeroDisarmBoth();
    }
}

uint8_t icmHandoffConsumeStandaloneTarget() {
    const bool swReset = (esp_reset_reason() == ESP_RST_SW);
    if (!swReset) {
        handoffZeroDisarmBoth();
        return ICM_BOOT_NORMAL;
    }
    // Snapshot & validate NVS into a local stack copy FIRST (authoritative across app0 <-> app1)
    IcmBootHandoff localSnap{};
    if (!handoffLoadNvs(localSnap)) {
        if (!handoffStructValid(g_icmBootHandoff)) {
            handoffZeroDisarmBoth();
            return ICM_BOOT_NORMAL;
        }
        localSnap = g_icmBootHandoff;
    }
    s_bootCopy       = localSnap;
    g_icmBootHandoff = localSnap;
    const uint8_t target = localSnap.targetMode;
    if (target == ICM_BOOT_NORMAL || target > ICM_BOOT_TARGET_MAX) {
        return ICM_BOOT_NORMAL;
    }
    // Immediately disarm targetMode in BOTH NVS and RTC_NOINIT BEFORE launching the game/app
    // so a crash inside a game can NEVER boot-loop!
    g_icmBootHandoff.targetMode              = ICM_BOOT_NORMAL;
    g_icmBootHandoff.returningFromStandalone = 1U;
    handoffSeal();
    return target;
}

bool icmHandoffConsumeReturn(bool& wasCarAwake, uint8_t& powerMode,
                             uint16_t* outMenuScreen,
                             int16_t* outMenuScroll,
                             int16_t* outMenuSel,
                             bool* outMenuValid) {
    wasCarAwake = false;
    powerMode   = ICM_PWR_SLEEP_OFF;
    if (outMenuScreen) *outMenuScreen = 0U;
    if (outMenuScroll) *outMenuScroll = 0;
    if (outMenuSel)    *outMenuSel    = 0;
    if (outMenuValid)  *outMenuValid  = false;

    const bool swReset = (esp_reset_reason() == ESP_RST_SW);
    IcmBootHandoff nvsH{};
    if (swReset && handoffLoadNvs(nvsH)) {
        g_icmBootHandoff = nvsH;
    }
    if (!swReset || !handoffStructValid(g_icmBootHandoff) ||
        g_icmBootHandoff.returningFromStandalone == 0U) {
        return false;
    }
    s_bootCopy  = g_icmBootHandoff;
    wasCarAwake = (g_icmBootHandoff.savedWasCarAwake != 0U);
    powerMode   = g_icmBootHandoff.savedPowerMode;
    if (g_icmBootHandoff.returnMenuValid == 1U) {
        if (outMenuScreen) *outMenuScreen = g_icmBootHandoff.returnMenuScreen;
        if (outMenuScroll) *outMenuScroll = g_icmBootHandoff.returnMenuScroll;
        if (outMenuSel)    *outMenuSel    = g_icmBootHandoff.returnMenuSel;
        if (outMenuValid)  *outMenuValid  = true;
    }
    g_icmBootHandoff.returningFromStandalone = 0U;
    g_icmBootHandoff.returnMenuValid         = 0U;
    handoffSeal();
    return true;
}

const IcmBootHandoff& icmHandoffCurrent() {
    return s_bootCopy;
}

bool icmHandoffApplySavedTime() {
    if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.savedTimeValid == 1U &&
        s_bootCopy.savedEpochSec >= kMinPlausibleEpoch) {
        timeval tv{};
        tv.tv_sec  = static_cast<time_t>(s_bootCopy.savedEpochSec);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
        s_clockTrusted = true;
        return true;
    }
    return static_cast<int64_t>(time(nullptr)) >= kMinPlausibleEpoch;
}

void icmLaunchStandalone(uint8_t target, const char* wisModel, const char* wisYear, const char* wisDocId) {
    if (target == ICM_BOOT_NORMAL || target > ICM_BOOT_TARGET_MAX) return;

#if GUNKDIAG_DUAL_OTA_GPL
    const bool preIsAnyArcadeGame =
        (target == ICM_BOOT_GAME_CUBEBOY) ||
        (target == ICM_BOOT_GAME_DOOM) ||
        (target == ICM_BOOT_GAME_OPENLARA) ||
        (target == ICM_BOOT_GAME_MICROTHEFT);
    const bool preBuiltInRunner =
        (target == ICM_BOOT_GAME_CUBEBOY    && (ICM_ENABLE_CUBEBOY != 0)) ||
        (target == ICM_BOOT_GAME_DOOM       && (ICM_ENABLE_DOOM != 0)) ||
        (target == ICM_BOOT_GAME_OPENLARA   && (ICM_ENABLE_OPENLARA != 0)) ||
        (target == ICM_BOOT_GAME_MICROTHEFT && (ICM_ENABLE_MICROTHEFT != 0));
    if (!preBuiltInRunner && preIsAnyArcadeGame) {
        if (!isValidExternalOta1Arcade() || !switchBootPartitionTo(ESP_PARTITION_SUBTYPE_APP_OTA_1)) {
            handoffZeroDisarmBoth();
            const esp_partition_t* curPart = esp_ota_get_running_partition();
            if (curPart) (void)esp_ota_set_boot_partition(curPart);
            Serial.println("[BOOT_ERR] ARCADE APP1 NOT FLASHED AT 0x650000");
            if (icm2UiPostNonFaultToast) {
                icm2UiPostNonFaultToast("ARCADE APP1 NOT FLASHED AT 0x650000");
            }
            return;
        }
    }
#endif

    VehicleStateSnapshot st{};
    readSnapshot(st);
    const bool carAwake = (st.powerMode != ICM_PWR_SLEEP_OFF) || (st.ign060Word != 0U);
    int64_t epoch = 0;
    bool timeValid = snapshotEpoch(st, epoch);
    if (!timeValid && s_clockTrusted && static_cast<int64_t>(time(nullptr)) >= kMinPlausibleEpoch) {
        epoch     = static_cast<int64_t>(time(nullptr));
        timeValid = true;
    }

    silentBlackout();

    // Disconnect BLE BEFORE unmounting SD_MMC so GAP terminate flushes cleanly over SDIO Slot 1!
    gunkdongBleClientDisconnectForReboot();

    setSdLoggingMode(LOG_OFF);
    requestSdFlush();
    for (uint8_t i = 0; i < 40U && getSdLoggingMode() != LOG_OFF; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelay(pdMS_TO_TICKS(120));
    {
        Spi2Guard guard(true);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        boardHalAllowSdUnmountForReboot();
#endif
        boardHalUnmountSd();
    }

    memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
    g_icmBootHandoff.targetMode              = target;
    g_icmBootHandoff.returningFromStandalone = 0U;
    g_icmBootHandoff.savedWasCarAwake        = carAwake ? 1U : 0U;
    g_icmBootHandoff.savedPowerMode          = st.powerMode;
    copyField(g_icmBootHandoff.wisJumpModel, sizeof(g_icmBootHandoff.wisJumpModel), wisModel);
    copyField(g_icmBootHandoff.wisJumpYear, sizeof(g_icmBootHandoff.wisJumpYear), wisYear);
    copyField(g_icmBootHandoff.wisJumpDocId, sizeof(g_icmBootHandoff.wisJumpDocId), wisDocId);
    g_icmBootHandoff.savedEpochSec           = timeValid ? epoch : 0;
    g_icmBootHandoff.savedTimeValid          = timeValid ? 1U : 0U;
    stampVisual(g_icmBootHandoff);
    if (target == ICM_BOOT_GAME_CUBEBOY)         s_returnGameId = 0U;
    else if (target == ICM_BOOT_GAME_DOOM)       s_returnGameId = 1U;
    else if (target == ICM_BOOT_GAME_OPENLARA)   s_returnGameId = 2U;
    else if (target == ICM_BOOT_GAME_MICROTHEFT) s_returnGameId = 3U;
    stampReturnMenu(g_icmBootHandoff);
    if (s_gameCfgPrepared) {
        copyField(g_icmBootHandoff.gameRomName, sizeof(g_icmBootHandoff.gameRomName), s_gameRomName);
        g_icmBootHandoff.doomCheatMask = s_doomCheatMask;
        g_icmBootHandoff.laraCheatMask = s_laraCheatMask;
    }
    handoffSeal();
    if (flashFlightNoteIntentionalReboot) {
        flashFlightNoteIntentionalReboot();
    }

#if GUNKDIAG_DUAL_OTA_GPL
    bool isAnyArcadeGame =
        (target == ICM_BOOT_GAME_CUBEBOY) ||
        (target == ICM_BOOT_GAME_DOOM) ||
        (target == ICM_BOOT_GAME_OPENLARA) ||
        (target == ICM_BOOT_GAME_MICROTHEFT);
    bool builtInRunner =
        (target == ICM_BOOT_GAME_CUBEBOY    && (ICM_ENABLE_CUBEBOY != 0)) ||
        (target == ICM_BOOT_GAME_DOOM       && (ICM_ENABLE_DOOM != 0)) ||
        (target == ICM_BOOT_GAME_OPENLARA   && (ICM_ENABLE_OPENLARA != 0)) ||
        (target == ICM_BOOT_GAME_MICROTHEFT && (ICM_ENABLE_MICROTHEFT != 0));
    if (!builtInRunner && isAnyArcadeGame) {
        if (!isValidExternalOta1Arcade() || !switchBootPartitionTo(ESP_PARTITION_SUBTYPE_APP_OTA_1)) {
            handoffZeroDisarmBoth();
            const esp_partition_t* curPart = esp_ota_get_running_partition();
            if (curPart) (void)esp_ota_set_boot_partition(curPart);
            return;
        }
    } else {
        const esp_partition_t* curPart = esp_ota_get_running_partition();
        if (curPart) (void)esp_ota_set_boot_partition(curPart);
    }
#endif

    gunkdongBleClientDisconnectForReboot();
    {
        Spi2Guard guard(true);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        boardHalAllowSdUnmountForReboot();
#endif
        boardHalUnmountSd();
    }
    icmPrepareUart1ForAppRestart();
    Serial.flush();
    delay(20);
    ESP.restart();
}

void icmHandoffUpdateLivePower(bool wasCarAwake, uint8_t powerMode) {
    if (!handoffValid()) {
        memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
    }
    g_icmBootHandoff.savedWasCarAwake = wasCarAwake ? 1U : 0U;
    g_icmBootHandoff.savedPowerMode   = powerMode;
    s_bootCopy.savedWasCarAwake       = g_icmBootHandoff.savedWasCarAwake;
    s_bootCopy.savedPowerMode         = g_icmBootHandoff.savedPowerMode;
    stampReturnMenu(g_icmBootHandoff);
    handoffSeal();
}

void icmExitToIcm67WithPower(bool wasCarAwake, uint8_t powerMode) {
    icmHandoffUpdateLivePower(wasCarAwake, powerMode);
    icmExitStandaloneToIcm67();
}

void icmExitStandaloneToIcm67() {
    silentBlackout();
    gunkdongBleClientDisconnectForReboot();
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    boardHalAllowSdUnmountForReboot();
#endif
    boardHalUnmountSd();
    if (!handoffValid()) {
        if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC) {
            g_icmBootHandoff = s_bootCopy;
        } else {
            memset(&g_icmBootHandoff, 0, sizeof(g_icmBootHandoff));
            g_icmBootHandoff.savedWasCarAwake = s_bootCopy.savedWasCarAwake;
            g_icmBootHandoff.savedPowerMode   = s_bootCopy.savedPowerMode;
        }
    }
    g_icmBootHandoff.targetMode              = ICM_BOOT_NORMAL;
    g_icmBootHandoff.returningFromStandalone = 1U;
    stampVisual(g_icmBootHandoff);
    stampReturnMenu(g_icmBootHandoff);
    if (s_gameCfgPrepared) {
        copyField(g_icmBootHandoff.gameRomName, sizeof(g_icmBootHandoff.gameRomName), s_gameRomName);
        g_icmBootHandoff.doomCheatMask = s_doomCheatMask;
        g_icmBootHandoff.laraCheatMask = s_laraCheatMask;
    }
    handoffSeal();
    if (flashFlightNoteIntentionalReboot) {
        flashFlightNoteIntentionalReboot();
    }
#if GUNKDIAG_DUAL_OTA_GPL
    (void)switchBootPartitionTo(ESP_PARTITION_SUBTYPE_APP_OTA_0);
#endif
    gunkdongBleClientDisconnectForReboot();
    {
        Spi2Guard guard(true);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        boardHalAllowSdUnmountForReboot();
#endif
        boardHalUnmountSd();
    }
    icmPrepareUart1ForAppRestart();
    Serial.flush();
    delay(20);
    ESP.restart();
}

bool icmClockApplyRtc(uint16_t year, uint8_t month, uint8_t day,
                      uint8_t hour, uint8_t minute, uint8_t second, uint8_t rtcStat) {
    if (rtcStat < 1U || year < 2025U || year > 2099U || month < 1U || month > 12U ||
        day < 1U || day > 31U || hour > 23U || minute > 59U || second > 59U) {
        return false;
    }
    const int64_t epoch = daysFromCivil(year, month, day) * 86400LL +
                          hour * 3600LL + minute * 60LL + second;
    if (epoch < kMinRtcEpoch) return false;
    const int64_t nowEpoch = static_cast<int64_t>(time(nullptr));
    const int64_t drift    = (nowEpoch > epoch) ? (nowEpoch - epoch) : (epoch - nowEpoch);
    if (!s_clockRtcSynced || drift > 2) {
        timeval tv{};
        tv.tv_sec  = static_cast<time_t>(epoch);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
    }
    s_clockRtcSynced = true;
    s_clockTrusted   = true;
    return true;
}

bool icmClockRtcSynced() {
    return s_clockRtcSynced;
}

void icmClockSeedEarlyBoot() {
    if (static_cast<int64_t>(time(nullptr)) >= kMinPlausibleEpoch) {
        s_clockTrusted = true;
        return;
    }
    if (s_bootCopy.magic == ICM_BOOT_HANDOFF_MAGIC && s_bootCopy.savedTimeValid == 1U &&
        s_bootCopy.savedEpochSec >= kMinPlausibleEpoch) {
        timeval tv{};
        tv.tv_sec  = static_cast<time_t>(s_bootCopy.savedEpochSec);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
        s_clockTrusted = true;
        return;
    }
    static const char kMon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* bd = __DATE__;
    const char* bt = __TIME__;
    unsigned mon = 1U;
    for (unsigned i = 0U; i < 12U; i++) {
        if (strncmp(bd, kMon + i * 3U, 3) == 0) { mon = i + 1U; break; }
    }
    const unsigned day  = static_cast<unsigned>(atoi(bd + 4));
    const int      year = atoi(bd + 7);
    const int64_t  epoch = daysFromCivil(year, mon, (day >= 1U && day <= 31U) ? day : 1U) * 86400LL +
                           atoi(bt) * 3600LL + atoi(bt + 3) * 60LL + atoi(bt + 6);
    if (epoch >= kMinPlausibleEpoch) {
        timeval tv{};
        tv.tv_sec  = static_cast<time_t>(epoch);
        tv.tv_usec = 0;
        settimeofday(&tv, nullptr);
    }
}
