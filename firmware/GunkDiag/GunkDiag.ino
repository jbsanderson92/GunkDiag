/*
 * GunkDiag(TM) Handheld OBD-II Diagnostic, Flasher & Saab Matte ICM67 Firmware
 * Targets:
 *   1. Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (ST7796 SPI2 DMA + FT6336 + AXP2101 + SDIO 4-bit)
 *   2. ESP32-S3 ES3C35P (ST77922 QSPI + ST7123 + SDMMC 4-bit)
 * Paired over USB-C Host with GunkDong(TM) (0x303A:0x1001 COBS_NATIVE).
 *
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include <Arduino.h>
#include <Preferences.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <string.h>

#include "build_profile.h"
#include "board_hal.h"
#include "gunkdong_usb_host.h"
#include "user_config.h"
#include "shared_protocol.h"
#include "icm_link.h"
#include "shared_state.h"
#include "psram_ring.h"
#include "sd_logger.h"
#include "can_log_filter.h"
#include "usb_slcan_cli.h"
#include "display_hw.h"
#include "touch_nav.h"
#include "icm2_ui.h"
#include "dtc_decoder.h"
#include "err_notify.h"
#include "error_log.h"
#include "tech2_mode.h"
#include "flasher/flasher_transport.h"
#include "saab_diag/saab_diag_engine.h"
#include "boot_handoff.h"
#include "sd_auto_organizer.h"
#include "games/game_boot.h"
#include "sas_card_helper.h"
#include "diag_launch_guard.h"
#include "saab_diag/saab_diag_standalone.h"
#include "led_enable_standalone.h"
#include "sd_card_suite.h"
#include "sec_nvs_provision.h"
#include "sec_vault.h"
#include "backup_store.h"
#include "powerloss_recovery.h"
#include "setup_emu_access.h"
#include "gunkdong_ble_client.h"
#include "gunkdong_blkx_host.h"
#include "flash_flight_recorder.h"
#include "tcm_mod/tcm_mod_standalone.h"
#include "audio_engine.h"

extern void icm2UiPostNonFaultToast(const char* msg);
volatile int16_t g_dongleMcuTempC10 = -999;

// =============================================================================
// Honest P-Bus / I-Bus link states fed by GunkDong USB-C Host heartbeats
// =============================================================================
namespace {
struct IcmBusLinkTrack {
    volatile uint8_t  state       = ICM_LINK_ST_NO_C6;
    volatile uint32_t lastHbMs    = 0U;
    volatile uint8_t  statusFlags = 0U;
    volatile uint8_t  linkFlags   = 0U;
    volatile uint8_t  tec         = 0U;
    volatile bool     seen        = false;
};
IcmBusLinkTrack s_linkP{};
IcmBusLinkTrack s_linkI{};
volatile bool   s_busDiagPollReq = false;

void linkRecompute(IcmBusLinkTrack& t, bool bridgeOnline) {
    t.state = icm_compute_bus_link_state(bridgeOnline && t.seen, t.statusFlags, t.linkFlags, t.tec);
}
} // namespace

void icmS3LinkOnHeartbeat(uint8_t srcNode, const IcmHeartbeatPayload& hb, uint8_t payloadLen, uint32_t nowMs) {
    IcmBusLinkTrack* t = (srcNode == ICM_NODE_C6_PBUS_HPD) ? &s_linkP
                       : (srcNode == ICM_NODE_C6_IBUS_RTC) ? &s_linkI : nullptr;
    if (!t) return;
    t->seen        = true;
    t->lastHbMs    = (nowMs != 0U) ? nowMs : 1U;
    t->statusFlags = hb.status_flags;
    t->linkFlags   = (payloadLen >= sizeof(IcmHeartbeatPayload)) ? hb.link_flags : 0U;
    t->tec         = hb.twai_tx_err;
    linkRecompute(*t, true);
}

void icmS3LinkService(uint32_t nowMs, bool c1Online, bool c2Online) {
    const bool pFresh = s_linkP.seen && (icm_elapsed_ms(nowMs, s_linkP.lastHbMs) <= VehicleStateSnapshot::ICM_NODE_LINK_TIMEOUT_MS);
    const bool iFresh = s_linkI.seen && (icm_elapsed_ms(nowMs, s_linkI.lastHbMs) <= VehicleStateSnapshot::ICM_NODE_LINK_TIMEOUT_MS);
    linkRecompute(s_linkP, c1Online && pFresh);
    linkRecompute(s_linkI, c2Online && iFresh);
}

uint8_t icmS3BusLinkState(uint8_t busId) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool linkReady = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    if (!linkReady) {
        return ICM_LINK_ST_NO_C6;
    }
    const bool isP = (busId == ICM_BUS_PBUS);
    const IcmBusLinkTrack& legacy = isP ? s_linkP : s_linkI;
    if (legacy.seen) {
        return legacy.state;   // legacy ICM C6 node heartbeats (when present) stay authoritative
    }
    // GunkDong USB-C / BLE: bus-off / controller error -> ERR, live TX/RX -> LIVE, else QUIET
    const uint8_t errFlags = isP ? ls.pbusErrFlags : ls.ibusErrFlags;
    if (errFlags != 0U) {
        return ICM_LINK_ST_ERR;
    }
    const uint32_t now   = millis();
    const uint32_t until = isP ? ls.pbusActiveUntilMs : ls.ibusActiveUntilMs;
    const bool active    = (isP ? ls.pbusActive : ls.ibusActive) ||
                           (until != 0U && static_cast<int32_t>(until - now) > 0);
    return active ? ICM_LINK_ST_LIVE : ICM_LINK_ST_QUIET;
}

void icmS3RequestBusDiagPoll() {
    s_busDiagPollReq = true;
}

bool icmS3TakeBusDiagPollRequest() {
    const bool r = s_busDiagPollReq;
    s_busDiagPollReq = false;
    return r;
}

namespace {

IcmLinkPort          g_c6Port;
IcmRouter            g_router;
RuntimeVehicleCfg    g_vehicleCfg;
bool                 g_inTech2Mode = false;
VehicleStateSnapshot g_core0Snap;

bool                 g_core0WasCarAwake  = false;
uint32_t             g_logStartUartDrops = 0;
EXT_RAM_BSS_ATTR IcmCanLogBatchPayload s_uartBatchTmp;
EXT_RAM_BSS_ATTR SdLoggerStats         s_uartSdStatsTmp;

uint16_t g_lastDirectPbusRpm   = 0;
uint32_t g_lastDirectPbusRpmMs = 0;
uint16_t g_lastDirectIbusRpm   = 0;
uint32_t g_lastDirectIbusRpmMs = 0;

// Fuel flow, trip persistence & DTE model state (Core 0)
uint32_t g_mpgLastUpdateMs    = 0;
uint32_t g_mpgLastFuelMl      = 0;
bool     g_mpgFuelSynced      = false;
uint32_t g_lastFuelPulseMs    = 0;
float    g_lastPulseGph       = 0.0f;
float    g_fuelFlowGph        = 0.0f;
float    g_instMpgFilt        = 0.0f;
bool     g_instMpgInit        = false;
bool     g_haveRealCanFuelMl  = false;
uint32_t g_rpmRunningSinceMs  = 0;
float    g_recentMiles        = 0.0f;
float    g_recentGal          = 0.0f;
float    g_dampedTankGal      = 0.0f;
bool     g_tankInit           = false;
uint32_t g_refuelHighSinceMs  = 0;
uint32_t g_lastTripSaveMs     = 0;
float    g_lastSavedTripMiles = 0.0f;

struct PersistedTripStateV1 {
    uint32_t magic;
    float    tripMiles;
    float    tripFuelGal;
    float    tripHours;
    float    recentMiles;
    float    recentGal;
    float    dampedTankGal;
    uint8_t  crc8;
};
constexpr uint32_t kTripMagicV1 = 0x53545250UL; // 'STRP'

void loadTripStateNvs(VehicleStateSnapshot& snap) {
    Preferences p;
    if (!p.begin("icm2_trp", true)) return;
    PersistedTripStateV1 t{};
    const size_t n = p.getBytes("trp", &t, sizeof(t));
    p.end();
    if (n != sizeof(PersistedTripStateV1) || t.magic != kTripMagicV1) return;
    const uint8_t crc = icm_crc8_j1850(reinterpret_cast<const uint8_t*>(&t), sizeof(t) - 1U);
    if (crc != t.crc8) return;
    if (isfinite(t.tripMiles) && t.tripMiles >= 0.0f && t.tripMiles < 100000.0f) {
        snap.tripMiles       = t.tripMiles;
        g_lastSavedTripMiles = t.tripMiles;
    }
    if (isfinite(t.tripFuelGal) && t.tripFuelGal >= 0.0f && t.tripFuelGal < 50000.0f) {
        snap.tripFuelGal = t.tripFuelGal;
    }
    if (isfinite(t.recentMiles) && t.recentMiles >= 0.0f && isfinite(t.recentGal) && t.recentGal >= 0.0f) {
        g_recentMiles = t.recentMiles;
        g_recentGal   = t.recentGal;
    }
    if (isfinite(t.dampedTankGal) && t.dampedTankGal > 0.0f && t.dampedTankGal <= (SAAB_93_TANK_GAL + 2.0f)) {
        g_dampedTankGal = t.dampedTankGal;
        g_tankInit      = true;
    }
    snap.avgMpg = (snap.tripMiles >= 0.05f && snap.tripFuelGal >= 0.002f)
                      ? constrain(snap.tripMiles / snap.tripFuelGal, 0.0f, 99.9f)
                      : 0.0f;
}

void saveTripStateNvs(const VehicleStateSnapshot& snap, uint32_t nowMs) {
    PersistedTripStateV1 t{};
    t.magic         = kTripMagicV1;
    t.tripMiles     = snap.tripMiles;
    t.tripFuelGal   = snap.tripFuelGal;
    t.tripHours     = 0.0f;
    t.recentMiles   = g_recentMiles;
    t.recentGal     = g_recentGal;
    t.dampedTankGal = g_tankInit ? g_dampedTankGal : 0.0f;
    t.crc8          = icm_crc8_j1850(reinterpret_cast<const uint8_t*>(&t), sizeof(t) - 1U);
    Preferences p;
    if (p.begin("icm2_trp", false)) {
        p.putBytes("trp", &t, sizeof(t));
        p.end();
        g_lastTripSaveMs     = nowMs;
        g_lastSavedTripMiles = snap.tripMiles;
    }
}

bool     g_boostPullActive = false;
uint32_t g_boostLowSinceMs = 0;

uint16_t g_lastT8ErrSeq    = 0;
IcmUiBusModePayload g_uiBusMode{ ICM_UIBUS_SCREEN_AWAKE | ICM_UIBUS_NEED_PBUS_SUMMARY, 0U, 0U, 0U };
uint32_t g_lastIbusRxActMs = 0;
uint32_t g_lastPbusRxActMs = 0;
uint32_t g_prevC2HbRxFrames= 0;
uint32_t g_prevC1HbRxFrames= 0;
uint32_t g_prevC2UptimeMs  = 0;
uint32_t g_prevC1UptimeMs  = 0;
volatile bool g_uartQuiescingForReboot = false;

void updateParkedTelemetryTrack(VehicleStateSnapshot& snap, uint16_t speedKph10, uint32_t nowMs) {
    const uint32_t stamp = (nowMs == 0U) ? 1U : nowMs;
    snap.lastTelemMs = stamp;
    if (speedKph10 == 0U) {
        if (snap.zeroSpeedSinceMs == 0U) {
            snap.zeroSpeedSinceMs = stamp; 
        }
    } else {
        snap.zeroSpeedSinceMs = 0U;
    }
}

uint16_t g_spdAcceptedKph10 = 0;
uint16_t g_spdCandKph10     = 0;
uint8_t  g_spdRejectStreak  = 0;
uint32_t g_spdLastSampleMs  = 0;

uint16_t filterSpeedKph10(uint16_t raw, bool busLive, uint32_t nowMs) {
    constexpr uint16_t kMaxKph10  = 2736U;
    constexpr int      kJumpKph10 = 402;
    if (!busLive) {
        g_spdAcceptedKph10 = 0U;
        g_spdRejectStreak  = 0U;
        g_spdLastSampleMs  = 0U;
        return 0U;
    }
    const bool stale = (g_spdLastSampleMs == 0U) || ((nowMs - g_spdLastSampleMs) > 1500UL);
    g_spdLastSampleMs = nowMs;
    if (raw > kMaxKph10) {
        return stale ? 0U : g_spdAcceptedKph10;
    }
    const int diff = static_cast<int>(raw) - static_cast<int>(g_spdAcceptedKph10);
    if (stale || (diff <= kJumpKph10 && diff >= -kJumpKph10)) {
        g_spdAcceptedKph10 = raw;
        g_spdRejectStreak  = 0U;
    } else {
        const int cd = static_cast<int>(raw) - static_cast<int>(g_spdCandKph10);
        g_spdRejectStreak = (g_spdRejectStreak > 0U && cd <= kJumpKph10 && cd >= -kJumpKph10)
                                ? static_cast<uint8_t>(g_spdRejectStreak + 1U) : 1U;
        if (g_spdRejectStreak >= 3U) {
            g_spdAcceptedKph10 = raw;
            g_spdRejectStreak  = 0U;
        }
    }
    g_spdCandKph10 = raw;
    return g_spdAcceptedKph10;
}

void updateMpgModel(VehicleStateSnapshot& st, uint32_t nowMs) {
    if (g_mpgLastUpdateMs == 0U) {
        g_mpgLastUpdateMs = nowMs;
        g_mpgLastFuelMl   = st.usedFuelMl;
        g_mpgFuelSynced   = true;
        return;
    }
    const uint32_t dtMs = nowMs - g_mpgLastUpdateMs;
    if (dtMs == 0U) return;
    g_mpgLastUpdateMs = nowMs;

    st.speedKph10 = filterSpeedKph10(st.speedKph10, st.pbusOk || st.ibusOk, nowMs);
    st.speedMph   = static_cast<float>(st.speedKph10) * 0.0621371f;

    if (dtMs > 1500UL) {
        g_mpgLastFuelMl   = st.usedFuelMl;
        g_mpgFuelSynced   = true;
        g_lastFuelPulseMs = nowMs;
        return;
    }

    const float dtSec = static_cast<float>(dtMs) * 0.001f;
    float dMiles = 0.0f;
    if (st.speedMph >= 0.5f) {
        dMiles = (st.speedMph * dtSec) / 3600.0f;
        st.tripMiles += dMiles;
    }

    if (st.rpm > 450U) {
        if (g_rpmRunningSinceMs == 0U) g_rpmRunningSinceMs = nowMs;
    } else {
        g_rpmRunningSinceMs = 0U;
    }

    float dGal = 0.0f;
    if (!g_mpgFuelSynced || st.usedFuelMl < g_mpgLastFuelMl) {
        g_mpgLastFuelMl   = st.usedFuelMl;
        g_mpgFuelSynced   = true;
        g_lastFuelPulseMs = nowMs;
    } else {
        const uint32_t dMl = st.usedFuelMl - g_mpgLastFuelMl;
        g_mpgLastFuelMl = st.usedFuelMl;
        if (dMl > 0U && dMl <= 80U) {
            g_haveRealCanFuelMl = true;
            dGal = static_cast<float>(dMl) / 3785.411784f;
            st.tripFuelGal += dGal;

            const uint32_t pulseMs = (g_lastFuelPulseMs != 0U) ? (nowMs - g_lastFuelPulseMs) : dtMs;
            g_lastFuelPulseMs = nowMs;
            const float dtPulseSec = max(0.05f, static_cast<float>(pulseMs) * 0.001f);
            g_lastPulseGph = (dGal * 3600.0f) / dtPulseSec;
            g_fuelFlowGph  = g_lastPulseGph;
        } else if (g_haveRealCanFuelMl) {
            const uint32_t elapsedSincePulseMs = (g_lastFuelPulseMs != 0U) ? (nowMs - g_lastFuelPulseMs) : 0U;
            if (st.rpm == 0U || (st.speedMph > 3.0f && elapsedSincePulseMs >= 3000UL) ||
                (st.speedMph > 4.0f && st.boostPsi <= -8.5f && st.rpm > 1250U && elapsedSincePulseMs >= 800UL)) {
                g_fuelFlowGph = 0.0f;
            } else if (elapsedSincePulseMs > 100UL) {
                constexpr float kOneTickGal = 2.6f / 3785.411784f;
                const float boundGph = (kOneTickGal * 3600.0f) / (static_cast<float>(elapsedSincePulseMs) * 0.001f);
                g_fuelFlowGph = min(g_lastPulseGph, boundGph);
            }
        }
    }

    if (!g_haveRealCanFuelMl) {
        if (st.rpm == 0U) {
            g_fuelFlowGph = 0.0f;
        } else if (st.speedMph > 5.0f && st.boostPsi < -8.8f && st.rpm > 1300U) {
            g_fuelFlowGph = 0.0f;
        } else if (g_rpmRunningSinceMs != 0U && (nowMs - g_rpmRunningSinceMs) >= 10000UL) {
            const float absPsi = constrain(14.7f + st.boostPsi, 3.0f, 38.0f);
            g_fuelFlowGph = constrain(0.18f + (static_cast<float>(st.rpm) * absPsi) / 14500.0f, 0.20f, 18.0f);
            dGal = (g_fuelFlowGph * dtSec) / 3600.0f;
            st.tripFuelGal += dGal;
        }
    }

    if (dMiles > 0.0f || dGal > 0.0f) {
        const float decay = expf(-dMiles / 25.0f);
        g_recentMiles = g_recentMiles * decay + dMiles;
        g_recentGal   = g_recentGal * decay + dGal;
    }

    if (st.rpm == 0U || st.speedMph < 1.5f) {
        st.instMpg    = 0.0f;
        g_instMpgInit = false;
    } else if (st.speedMph > 3.0f && g_fuelFlowGph <= 0.015f) {
        st.instMpg    = 99.9f;
        g_instMpgFilt = 99.9f;
        g_instMpgInit = true;
    } else if (g_fuelFlowGph > 0.015f) {
        const float rawInst = constrain(st.speedMph / g_fuelFlowGph, 0.0f, 99.9f);
        const float alpha   = 1.0f - expf(-dtSec / 0.75f);
        g_instMpgFilt = g_instMpgInit ? (g_instMpgFilt + alpha * (rawInst - g_instMpgFilt)) : rawInst;
        g_instMpgInit = true;
        st.instMpg    = constrain(g_instMpgFilt, 0.0f, 99.9f);
    }

    st.avgMpg = (st.tripMiles >= 0.05f && st.tripFuelGal >= 0.002f)
                    ? constrain(st.tripMiles / st.tripFuelGal, 0.0f, 99.9f)
                    : 0.0f;

    if (st.remFuelPct >= 0) {
        const float rawTankGal = (static_cast<float>(constrain(static_cast<int>(st.remFuelPct), 0, 100)) * 0.01f) * SAAB_93_TANK_GAL;
        if (!g_tankInit) {
            g_dampedTankGal = rawTankGal;
            g_tankInit      = true;
        } else if ((rawTankGal - g_dampedTankGal) > 1.5f) {
            if (g_refuelHighSinceMs == 0U) g_refuelHighSinceMs = nowMs;
            if ((nowMs - g_refuelHighSinceMs) >= 1500UL) {
                g_dampedTankGal     = rawTankGal;
                g_refuelHighSinceMs = 0U;
            }
        } else {
            g_refuelHighSinceMs = 0U;
            const float alphaTank = 1.0f - expf(-dtSec / 90.0f);
            g_dampedTankGal += alphaTank * (rawTankGal - g_dampedTankGal);
        }

        const float baseAvg    = (st.avgMpg > 6.0f) ? st.avgMpg : 23.5f;
        const float recentMpg  = (g_recentMiles >= 0.3f && g_recentGal >= 0.01f)
                                     ? constrain(g_recentMiles / g_recentGal, 6.0f, 55.0f)
                                     : baseAvg;
        const float wRecent    = constrain((g_recentMiles - 0.5f) / 4.5f, 0.0f, 0.65f);
        const float estMpg     = baseAvg * (1.0f - wRecent) + recentMpg * wRecent;
        st.rangeMiles = constrain(g_dampedTankGal * estMpg, 0.0f, 999.0f);
    } else {
        st.rangeMiles = -1.0f;
    }

    if ((st.tripMiles - g_lastSavedTripMiles) >= 0.25f &&
        (g_lastTripSaveMs == 0U || (nowMs - g_lastTripSaveMs) >= 60000UL)) {
        saveTripStateNvs(st, nowMs);
    }
}

// =============================================================================
// Clean-Room Multi-ECU Quick DTC Sweep over GunkDong USB-C Host
// =============================================================================
struct QuickDtcEcuDef {
    uint8_t     busId;
    uint16_t    reqId;
    uint16_t    respId;
    const char* tag;
    bool        tryObd03;
};

constexpr QuickDtcEcuDef kQuickDtcEcus[] = {
    // P-Bus (500 kbps)
    { ICM_BUS_PBUS, 0x7E0U, 0x7E8U, "ECM",   true  },
    { ICM_BUS_PBUS, 0x7E1U, 0x7E9U, "TCM",   true  },
    { ICM_BUS_PBUS, 0x7E2U, 0x7EAU, "ESP",   false },
    { ICM_BUS_PBUS, 0x243U, 0x643U, "CIM-P", false },
    { ICM_BUS_PBUS, 0x248U, 0x648U, "EHPS",  false },
    // I-Bus (33.333 kbps SW-CAN, preceded by 12V HVWU)
    { ICM_BUS_IBUS, 0x241U, 0x641U, "MIU",   false },
    { ICM_BUS_IBUS, 0x242U, 0x642U, "BCM",   false },
    { ICM_BUS_IBUS, 0x244U, 0x644U, "ACC",   false },
    { ICM_BUS_IBUS, 0x245U, 0x645U, "CIM",   false },
    { ICM_BUS_IBUS, 0x247U, 0x647U, "ICM",   false },
    { ICM_BUS_IBUS, 0x249U, 0x649U, "REC",   false },
    { ICM_BUS_IBUS, 0x24CU, 0x64CU, "SDM",   false },
    { ICM_BUS_IBUS, 0x24FU, 0x64FU, "UEC",   false },
    { ICM_BUS_IBUS, 0x251U, 0x651U, "DDM",   false },
    { ICM_BUS_IBUS, 0x252U, 0x652U, "PDM",   false },
    { ICM_BUS_IBUS, 0x254U, 0x654U, "SPA",   false },
    { ICM_BUS_IBUS, 0x258U, 0x658U, "SLM",   false },
    { ICM_BUS_IBUS, 0x25EU, 0x65EU, "AHM",   false }
};

volatile bool    s_qdtcWorkerActive = false;
IcmDiagCmdPayload s_qdtcJob{};

bool qdtcTransceiveIsotp(bool useBlkxBle, uint8_t gdBus, uint16_t reqId, uint16_t respId,
                         const uint8_t* txPdu, uint16_t txLen,
                         uint8_t* rxBuf, uint16_t rxCap, uint16_t& outRxLen,
                         uint16_t p2Ms, uint8_t* outNrc = nullptr) {
    outRxLen = 0U;
    if (outNrc) *outNrc = 0U;
    if (useBlkxBle && gdBlkxHostIsVerified()) {
        GdBlkxIsoParams bp{};
        bp.bus      = gdBus;
        bp.txId     = reqId;
        bp.rxId     = respId;
        bp.funcId   = 0x101U;
        bp.p2Ms     = p2Ms;
        bp.p2StarMs = 2200UL;
        bp.padByte  = 0x00U;
        GdBlkxIsoResult br{};
        const bool ok = gdBlkxIsotpRequest(bp, txPdu, txLen, rxBuf, rxCap, br);
        if (outNrc) *outNrc = br.nrc;
        if (ok && br.status == GD_BLKX_OK && br.respLen >= 1U) {
            outRxLen = br.respLen;
            return true;
        }
        if (br.status == GD_BLKX_ERR_NRC) {
            if (rxCap >= 3U && rxBuf) {
                rxBuf[0] = 0x7FU;
                rxBuf[1] = txPdu[0];
                rxBuf[2] = br.nrc;
                outRxLen = 3U;
            }
            return true;
        }
        return false;
    }
    return g_dongle.transceiveHwIsotp(gdBus, reqId, respId, txPdu, txLen,
                                      rxBuf, rxCap, outRxLen, p2Ms, true, outNrc);
}

struct QdtcRawTuple {
    uint16_t raw;
    uint8_t  ft;
    uint8_t  st;
};

static bool qdtcReadGmlanA9Usb(uint8_t gdBus, uint16_t reqId, uint16_t respId, uint8_t stMask,
                               QdtcRawTuple* outList, size_t maxOut, size_t& outCnt,
                               bool& outHeard, uint8_t& outNrc) {
    outCnt   = 0U;
    outHeard = false;
    outNrc   = 0U;

    const bool isPbus = (gdBus == GD_BUS_PBUS_500K);
    const SaabDiag::BusType sBus = isPbus ? SaabDiag::BusType::PBUS_500K : SaabDiag::BusType::IBUS_33K3;
    uint16_t uudtId = 0U;
    if (reqId >= 0x7E0U && reqId <= 0x7E7U)      uudtId = static_cast<uint16_t>(reqId - 0x1F8U);
    else if (reqId >= 0x240U && reqId <= 0x25FU) uudtId = static_cast<uint16_t>(reqId + 0x300U);

    // Ensure on-dongle ISO-TP filter does not swallow respId frames from the raw stream
    (void)g_dongle.configureHwIsotp(gdBus, reqId, respId, false, true, 0x00U, false, 2000U);
    g_dongle.canFlushRx(sBus);

    const uint8_t sf[8] = { 0x03U, 0xA9U, 0x81U, stMask, 0U, 0U, 0U, 0U };
    if (!g_dongle.canSendFrame(sBus, reqId, sf, 8U)) {
        return false;
    }

    const uint32_t t0          = millis();
    const uint32_t maxDeadline = t0 + 2800UL;
    uint32_t       deadline    = t0 + (isPbus ? 240UL : 420UL);

    auto extendAtLeast = [&](uint32_t addMs) {
        const uint32_t now = millis();
        uint32_t cand = now + addMs;
        if (static_cast<int32_t>(cand - maxDeadline) > 0) cand = maxDeadline;
        if (static_cast<int32_t>(cand - deadline) > 0)    deadline = cand;
    };
    auto pushTuple = [&](uint16_t raw, uint8_t ft, uint8_t st) {
        if (raw == 0x0000U || outCnt >= maxOut) return;
        for (size_t k = 0U; k < outCnt; ++k) {
            if (outList[k].raw == raw && outList[k].ft == ft) {
                outList[k].st = st;
                return;
            }
        }
        outList[outCnt++] = { raw, ft, st };
    };

    uint8_t  usdtBuf[260]{};
    uint16_t usdtExp = 0U, usdtLen = 0U;
    uint8_t  usdtSeq = 1U;
    bool     usdtCollecting = false;

    while (static_cast<int32_t>(deadline - millis()) > 0) {
        uint16_t cid = 0U;
        uint8_t  f[8]{};
        uint8_t  dlc = 0U;
        const uint32_t rem = static_cast<uint32_t>(deadline - millis());
        if (!g_dongle.canReceiveFrame(sBus, cid, f, dlc, (rem > 16U) ? 16U : rem)) continue;
        if (dlc == 0U) continue;

        // 1. GMLAN UUDT reply on 0x5E8..0x5EF or 0x540..0x55F: [0x81, dtcHi, dtcLo, ft, st, ...]
        if (uudtId != 0U && cid == uudtId && dlc >= 3U && f[0] == 0x81U) {
            outHeard = true;
            const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(f[1]) << 8) | f[2]);
            if (raw == 0x0000U) {
                break; // End-of-DTC sentinel frame
            }
            if (dlc >= 5U) {
                pushTuple(raw, f[3], f[4]);
            }
            extendAtLeast(isPbus ? 220UL : 380UL);
            continue;
        }

        // 2. GMLAN USDT reply on 0x7E8..0x7EF or 0x640..0x65F
        if (cid == respId) {
            const uint8_t pci = f[0] & 0xF0U;
            if (pci == 0x00U) {
                const uint8_t sfl = f[0] & 0x0FU;
                if (sfl == 0U || sfl > 7U || (sfl + 1U) > dlc) continue;
                if (sfl >= 3U && f[1] == 0x7FU && f[2] == 0xA9U) {
                    outHeard = true;
                    if (f[3] == 0x78U) {
                        extendAtLeast(1500UL);
                        continue;
                    }
                    outNrc = f[3];
                    break;
                }
                if (f[1] == 0xE9U) {
                    outHeard = true;
                    const uint8_t startPos = (sfl >= 2U && f[2] == 0x81U) ? 3U : 2U;
                    for (uint8_t pos = startPos; (pos + 3U) <= sfl; pos += 4U) {
                        const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(f[pos]) << 8) | f[pos + 1U]);
                        pushTuple(raw, f[pos + 2U], f[pos + 3U]);
                    }
                    extendAtLeast(180UL);
                }
            } else if (pci == 0x10U && dlc >= 8U && f[2] == 0xE9U) {
                outHeard = true;
                usdtExp = static_cast<uint16_t>(((static_cast<uint16_t>(f[0] & 0x0FU)) << 8) | f[1]);
                if (usdtExp <= sizeof(usdtBuf) && usdtExp >= 6U) {
                    memcpy(usdtBuf, &f[2], 6U);
                    usdtLen = 6U;
                    usdtSeq = 1U;
                    usdtCollecting = true;
                    const uint8_t fc[8] = { 0x30U, 0x00U, static_cast<uint8_t>(isPbus ? 0x02U : 0x05U), 0U, 0U, 0U, 0U, 0U };
                    (void)g_dongle.canSendFrame(sBus, reqId, fc, 8U);
                    extendAtLeast(600UL);
                }
            } else if (pci == 0x20U && usdtCollecting) {
                if ((f[0] & 0x0FU) != usdtSeq) {
                    usdtCollecting = false;
                    continue;
                }
                usdtSeq = static_cast<uint8_t>((usdtSeq + 1U) & 0x0FU);
                const uint16_t need = static_cast<uint16_t>(usdtExp - usdtLen);
                const uint8_t  avail = static_cast<uint8_t>(dlc - 1U);
                const uint8_t   take  = (need < avail) ? static_cast<uint8_t>(need) : avail;
                memcpy(&usdtBuf[usdtLen], &f[1], take);
                usdtLen = static_cast<uint16_t>(usdtLen + take);
                extendAtLeast(250UL);
                if (usdtLen >= usdtExp) {
                    usdtCollecting = false;
                    const uint16_t startPos = (usdtLen >= 2U && usdtBuf[1] == 0x81U) ? 2U : 1U;
                    for (uint16_t pos = startPos; (pos + 4U) <= usdtLen; pos += 4U) {
                        const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(usdtBuf[pos]) << 8) | usdtBuf[pos + 1U]);
                        pushTuple(raw, usdtBuf[pos + 2U], usdtBuf[pos + 3U]);
                    }
                    break;
                }
            }
        }
    }
    return outHeard;
}

void taskQuickDtcWorker(void* param) {
    (void)param;
    const IcmDiagCmdPayload job = s_qdtcJob;
    const bool doClear = (job.cmd == ICM_DIAG_CLEAR_ALL);
    const uint8_t stMask = (job.status_mask != 0U) ? job.status_mask : 0x1AU;

    uint8_t heardP = 0U;
    uint8_t heardI = 0U;
    uint8_t opRes  = 0U;

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool linkReady = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    const bool elmPhoneLock = !ls.usbAttached && ls.bleConnected &&
                              ((ls.hbFlags & GD_HB_FLG_ELM_BLE_MODE) != 0U);
    if (!linkReady) {
        opRes = 2U;
        icm2_notify_error(ERR_SRC_C6_LINK, 0xA9U, "CONNECT GUNKDONG USB-C OR BLE", true);
    } else if (elmPhoneLock) {
        opRes = 2U;   // 0xFFF0 ELM327 phone owns the dongle's CAN routing (read-only for us)
    } else if (!ls.pbusActive && !ls.ibusActive && ls.vehProfile == VEH_DISCONNECTED) {
        opRes = 3U;   // Desk / ignition-off with no vehicle on OBD bus: do NOT latch a hardware I-Bus fault!
        icm2UiPostNonFaultToast("NOT CONNECTED TO CAR");
    } else if (doClear && g_core0Snap.rpm != 0U) {
        opRes = 1U;
    } else {
        const bool useBlkxBle = g_dongle.isBleLinkActive() && ((ls.capFlags & GD_CAP_BLKX) != 0U);
        if (useBlkxBle && !gdBlkxHostIsVerified()) {
            (void)gdBlkxHostHello(true);
        }

        if (!g_dongle.isBleLinkActive()) {
            if ((job.bus_mask & 0x01U) != 0U) (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
            if ((job.bus_mask & 0x02U) != 0U) (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
        }
        if ((job.bus_mask & 0x02U) != 0U) {
            (void)g_dongle.pulseHvwu(100U);
            vTaskDelay(pdMS_TO_TICKS(60));
        }

        uint8_t rxBuf[256];
        for (size_t i = 0U; i < (sizeof(kQuickDtcEcus) / sizeof(kQuickDtcEcus[0])); ++i) {
            const QuickDtcEcuDef& ecu = kQuickDtcEcus[i];
            if (ecu.busId == ICM_BUS_PBUS && (job.bus_mask & 0x01U) == 0U) continue;
            if (ecu.busId == ICM_BUS_IBUS && (job.bus_mask & 0x02U) == 0U) continue;

            const uint8_t gdBus = (ecu.busId == ICM_BUS_PBUS) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;

            if (doClear) {
                if (g_core0Snap.rpm != 0U) {
                    opRes = 1U;
                    break;
                }
                uint16_t rxLen = 0U;
                uint8_t  nrc   = 0U;
                bool     cleared = false;
                const uint8_t reqA4[1] = { 0xA4U };
                if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, reqA4, 1U,
                                        rxBuf, sizeof(rxBuf), rxLen, 180U, &nrc) && rxLen >= 1U) {
                    cleared = true;
                    if (nrc == 0x11U) {
                        const uint8_t req14[3] = { 0x14U, 0xFFU, 0x00U };
                        rxLen = 0U;
                        (void)qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, req14, 3U,
                                                  rxBuf, sizeof(rxBuf), rxLen, 180U);
                    }
                }
                if (ecu.tryObd03) {
                    const uint8_t req04[1] = { 0x04U };
                    rxLen = 0U;
                    if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, req04, 1U,
                                            rxBuf, sizeof(rxBuf), rxLen, 160U) && rxLen >= 1U) {
                        cleared = true;
                    }
                }
                if (cleared) {
                    if (ecu.busId == ICM_BUS_PBUS) heardP++;
                    else                           heardI++;
                }
            } else {
                uint16_t rxLen    = 0U;
                uint8_t  nrc      = 0U;
                bool     ecuHeard = false;
                bool     runFallback18 = false;
                if (!g_dongle.isBleLinkActive()) {
                    QdtcRawTuple found[32]{};
                    size_t foundCnt = 0U;
                    if (qdtcReadGmlanA9Usb(gdBus, ecu.reqId, ecu.respId, stMask, found, 32U, foundCnt, ecuHeard, nrc)) {
                        for (size_t k = 0U; k < foundCnt; ++k) {
                            IcmDiagDtcPayload d{};
                            d.bus_id = ecu.busId;
                            strncpy(d.ecu_tag, ecu.tag, sizeof(d.ecu_tag) - 1U);
                            d.ecu_tag[sizeof(d.ecu_tag) - 1U] = '\0';
                            d.req_id       = ecu.reqId;
                            d.dtc_raw      = found[k].raw;
                            d.failure_type = found[k].ft;
                            d.status       = found[k].st;
                            dtcStoreAdd(d);
                        }
                        if (nrc == 0x11U) runFallback18 = true;
                    }
                } else {
                    const uint8_t reqA9[3] = { 0xA9U, 0x81U, stMask };
                    if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, reqA9, 3U,
                                            rxBuf, sizeof(rxBuf), rxLen, 320U, &nrc) && rxLen >= 1U) {
                        ecuHeard = true;
                        if (rxBuf[0] == 0xE9U) {
                            const uint16_t startPos = (rxLen >= 2U && rxBuf[1] == 0x81U) ? 2U : 1U;
                            for (uint16_t pos = startPos; (pos + 4U) <= rxLen; pos += 4U) {
                                const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8) | rxBuf[pos + 1U]);
                                if (raw == 0x0000U) continue;
                                IcmDiagDtcPayload d{};
                                d.bus_id = ecu.busId;
                                strncpy(d.ecu_tag, ecu.tag, sizeof(d.ecu_tag) - 1U);
                                d.ecu_tag[sizeof(d.ecu_tag) - 1U] = '\0';
                                d.req_id       = ecu.reqId;
                                d.dtc_raw      = raw;
                                d.failure_type = rxBuf[pos + 2U];
                                d.status       = rxBuf[pos + 3U];
                                dtcStoreAdd(d);
                            }
                        } else if (nrc == 0x11U) {
                            runFallback18 = true;
                        }
                    }
                }
                if (runFallback18) {
                    if (true) {
                        // KWP2000 $18 / UDS $19 fallback via single C6-local ISO-TP round-trip
                        const uint8_t req18[4] = { 0x18U, 0x00U, 0xFFU, 0x00U };
                        rxLen = 0U;
                        nrc   = 0U;
                        if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, req18, 4U,
                                                rxBuf, sizeof(rxBuf), rxLen, 180U, &nrc) && rxLen >= 2U && rxBuf[0] == 0x58U) {
                            for (uint16_t pos = 2U; (pos + 3U) <= rxLen; pos += 3U) {
                                const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8) | rxBuf[pos + 1U]);
                                if (raw == 0x0000U) continue;
                                IcmDiagDtcPayload d{};
                                d.bus_id = ecu.busId;
                                strncpy(d.ecu_tag, ecu.tag, sizeof(d.ecu_tag) - 1U);
                                d.ecu_tag[sizeof(d.ecu_tag) - 1U] = '\0';
                                d.req_id       = ecu.reqId;
                                d.dtc_raw      = raw;
                                d.failure_type = 0x00U;
                                d.status       = rxBuf[pos + 2U];
                                dtcStoreAdd(d);
                            }
                        } else if (nrc == 0x11U) {
                            const uint8_t req19[3] = { 0x19U, 0x02U, stMask };
                            rxLen = 0U;
                            if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, req19, 3U,
                                                    rxBuf, sizeof(rxBuf), rxLen, 180U) && rxLen >= 3U && rxBuf[0] == 0x59U) {
                                for (uint16_t pos = 3U; (pos + 4U) <= rxLen; pos += 4U) {
                                    const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8) | rxBuf[pos + 1U]);
                                    if (raw == 0x0000U) continue;
                                    IcmDiagDtcPayload d{};
                                    d.bus_id = ecu.busId;
                                    strncpy(d.ecu_tag, ecu.tag, sizeof(d.ecu_tag) - 1U);
                                    d.ecu_tag[sizeof(d.ecu_tag) - 1U] = '\0';
                                    d.req_id       = ecu.reqId;
                                    d.dtc_raw      = raw;
                                    d.failure_type = rxBuf[pos + 2U];
                                    d.status       = rxBuf[pos + 3U];
                                    dtcStoreAdd(d);
                                }
                            }
                        }
                    }
                }
                if (ecu.tryObd03) {
                    rxLen = 0U;
                    const uint8_t req03[1] = { 0x03U };
                    if (qdtcTransceiveIsotp(useBlkxBle, gdBus, ecu.reqId, ecu.respId, req03, 1U,
                                            rxBuf, sizeof(rxBuf), rxLen, 180U) && rxLen >= 2U) {
                        ecuHeard = true;
                        if (rxBuf[0] == 0x43U) {
                            for (uint16_t pos = 2U; (pos + 2U) <= rxLen; pos += 2U) {
                                const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8) | rxBuf[pos + 1U]);
                                if (raw == 0x0000U) continue;
                                IcmDiagDtcPayload d{};
                                d.bus_id = ecu.busId;
                                strncpy(d.ecu_tag, ecu.tag, sizeof(d.ecu_tag) - 1U);
                                d.ecu_tag[sizeof(d.ecu_tag) - 1U] = '\0';
                                d.req_id       = ecu.reqId;
                                d.dtc_raw      = raw;
                                d.failure_type = 0x00U;
                                d.status       = 0xFFU;
                                dtcStoreAdd(d);
                            }
                        }
                    }
                }
                if (ecuHeard) {
                    if (ecu.busId == ICM_BUS_PBUS) heardP++;
                    else                           heardI++;
                    g_core0Snap.dtcEcusHeardP = heardP;
                    g_core0Snap.dtcEcusHeardI = heardI;
                    g_core0Snap.dtcCount      = static_cast<uint8_t>(min<size_t>(255U, dtcStoreCount()));
                }
            }
            vTaskDelay(pdMS_TO_TICKS(useBlkxBle ? 2 : 8));
        }

        if (doClear && opRes == 0U) {
            dtcStoreClearAll();
            g_core0Snap.dtcCount = 0U;
        } else if (!doClear) {
            g_core0Snap.dtcCount = static_cast<uint8_t>(min<size_t>(255U, dtcStoreCount()));
            if ((static_cast<uint16_t>(heardP) + static_cast<uint16_t>(heardI)) > 0U) {
                requestDtcCsvExport();
            } else {
                opRes = 2U;
                icm2_notify_error(ERR_SRC_CAN_BUS, 0xA9U, "NO ECU RESPONSE", true);
            }
        }
    }

    g_core0Snap.dtcEcusHeardP   = heardP;
    g_core0Snap.dtcEcusHeardI   = heardI;
    g_core0Snap.dtcLastOpResult = opRes;
    g_core0Snap.dtcScanRunning  = false;
    g_core0Snap.dtcClearRunning = false;
    g_core0Snap.dtcOpEndMs      = 0U;
    writeSnapshot(g_core0Snap);
    s_qdtcWorkerActive = false;
    vTaskDelete(nullptr);
}

void pushCanRecord(uint8_t busId, const CanLogRecord& rec) {
    if (busId == ICM_BUS_IBUS) {
        g_ibusRing.push(rec);
    } else {
        g_pbusRing.push(rec);
    }
    if ((rec.flags & ICM_CAN_FLAG_SYNTH_TEST) == 0U) {
        const uint32_t nowMs = millis();
        if (busId == ICM_BUS_PBUS && rec.can_id == 0x110U && rec.dlc >= 3U && (rec.data[0] & 0x80U) != 0U) {
            const uint16_t r = static_cast<uint16_t>((static_cast<uint16_t>(rec.data[1]) << 8) | rec.data[2]);
            if (r <= 8500U) {
                g_lastDirectPbusRpm   = r;
                g_lastDirectPbusRpmMs = nowMs;
            }
        } else if (rec.can_id == 0x108U && rec.dlc >= 3U) {
            const uint16_t r = static_cast<uint16_t>((static_cast<uint16_t>(rec.data[1]) << 8) | rec.data[2]);
            if (r <= 8500U) {
                if (busId == ICM_BUS_PBUS) {
                    g_lastDirectPbusRpm   = r;
                    g_lastDirectPbusRpmMs = nowMs;
                } else {
                    g_lastDirectIbusRpm   = r;
                    g_lastDirectIbusRpmMs = nowMs;
                }
            }
        }
        canLogFilterTapLiveFrame(rec);
        usbSlcanOnCanRecord(rec);
        flasherOnCanRecord(rec);
        saabDiagOnCanRecord(rec);
        tcmModOnCanRecord(rec);
    }
}

void onLocalPacket(const IcmPacketHeader& hdr, const uint8_t* payload, void* ctx) {
    (void)ctx;
    const uint32_t nowMs = millis();
    const bool wasC2     = g_core0Snap.c2LinkOk;
    const bool wasC1     = g_core0Snap.c1LinkOk;

    if (hdr.src_node == ICM_NODE_C6_IBUS_RTC) {
        g_core0Snap.c2LinkOk   = true;
        g_core0Snap.c2LastRxMs = nowMs;
    } else if (hdr.src_node == ICM_NODE_C6_PBUS_HPD) {
        g_core0Snap.c1LinkOk   = true;
        g_core0Snap.c1LastRxMs = nowMs;
    }

    switch (hdr.msg_type) {
        case ICM_MSG_HEARTBEAT:
            if (hdr.payload_len >= 5U) {
                IcmHeartbeatPayload hb{};
                const size_t copyLen = min<size_t>(hdr.payload_len, sizeof(hb));
                memcpy(&hb, payload, copyLen);
                icmS3LinkOnHeartbeat(hdr.src_node, hb, hdr.payload_len, nowMs);
                if (hdr.src_node == ICM_NODE_C6_IBUS_RTC) {
                    if (hb.uptime_ms < g_prevC2UptimeMs || !wasC2) {
                        g_core0Snap.c2BootSeq++;
                    }
                    g_prevC2UptimeMs        = hb.uptime_ms;
                    g_core0Snap.c2LinkOk    = true;
                    g_core0Snap.c2LastRxMs  = nowMs;
                    if (hb.rx_frames > g_prevC2HbRxFrames) g_lastIbusRxActMs = nowMs;
                    g_prevC2HbRxFrames      = hb.rx_frames;
                    g_core0Snap.c2RxFrames  = hb.rx_frames;
                    g_core0Snap.c2CrcErrors = hb.crc_errors;
                    g_core0Snap.ibusOk      = ((hb.status_flags & ICM_HB_FLG_BUS_OK) != 0U) ||
                                              (g_lastIbusRxActMs != 0U && icm_elapsed_ms(nowMs, g_lastIbusRxActMs) <= 2500UL);
                } else if (hdr.src_node == ICM_NODE_C6_PBUS_HPD) {
                    if (hb.uptime_ms < g_prevC1UptimeMs || !wasC1) {
                        g_core0Snap.c1BootSeq++;
                    }
                    g_prevC1UptimeMs        = hb.uptime_ms;
                    g_core0Snap.c1LinkOk    = true;
                    g_core0Snap.c1LastRxMs  = nowMs;
                    if (hb.rx_frames > g_prevC1HbRxFrames) g_lastPbusRxActMs = nowMs;
                    g_prevC1HbRxFrames      = hb.rx_frames;
                    g_core0Snap.c1RxFrames  = hb.rx_frames;
                    g_core0Snap.c1CrcErrors = hb.crc_errors;
                    g_core0Snap.pbusOk      = ((hb.status_flags & ICM_HB_FLG_BUS_OK) != 0U) ||
                                              (g_lastPbusRxActMs != 0U && icm_elapsed_ms(nowMs, g_lastPbusRxActMs) <= 2500UL);
                }
            }
            break;

        case ICM_MSG_BUS_DIAG:
            if (hdr.payload_len == sizeof(IcmBusDiagPayload)) {
                IcmBusDiagPayload bd{};
                memcpy(&bd, payload, sizeof(bd));
                if (hdr.src_node == ICM_NODE_C6_IBUS_RTC) {
                    g_core0Snap.c2BusDiag      = bd;
                    g_core0Snap.c2BusDiagValid = true;
                    g_core0Snap.c2RxFrames     = bd.can_rx_frames;
                } else if (hdr.src_node == ICM_NODE_C6_PBUS_HPD) {
                    g_core0Snap.c1BusDiag      = bd;
                    g_core0Snap.c1BusDiagValid = true;
                    g_core0Snap.c1RxFrames     = bd.can_rx_frames;
                }
                usbSlcanOnBusDiag(hdr.src_node, bd);
            }
            break;

        case ICM_MSG_CAN_TX_ACK:
            if (hdr.payload_len == sizeof(IcmCanTxAckPayload)) {
                IcmCanTxAckPayload ack{};
                memcpy(&ack, payload, sizeof(ack));
                flasherOnCanTxAck(ack);
                saabDiagOnCanTxAck(ack);
            }
            break;

        case ICM_MSG_CAN_BITRATE:
            flasherOnBitrateReply(payload, hdr.payload_len);
            saabDiagOnBitrateReply(payload, hdr.payload_len);
            break;

        case ICM_MSG_PING_RESP:
            if (hdr.payload_len >= 12U) {
                IcmPingRespPayload pr{};
                const size_t copyLen = min<size_t>(hdr.payload_len, sizeof(pr));
                memcpy(&pr, payload, copyLen);
                usbSlcanOnPingResp(hdr.src_node, pr);
            }
            break;

        case ICM_MSG_CAN_LOG_BATCH:
            if (hdr.payload_len >= 6U) {
                memcpy(&s_uartBatchTmp, payload, hdr.payload_len > sizeof(s_uartBatchTmp) ? sizeof(s_uartBatchTmp) : hdr.payload_len);
                const uint8_t cnt = (s_uartBatchTmp.count > ICM_CAN_BATCH_MAX_RECORDS) ? ICM_CAN_BATCH_MAX_RECORDS : s_uartBatchTmp.count;
                uint16_t synthCount  = 0U;
                uint16_t realRxCount = 0U;
                for (uint8_t i = 0; i < cnt; i++) {
                    CanLogRecord rec{};
                    rec.ts_ms  = s_uartBatchTmp.base_ts_ms + s_uartBatchTmp.records[i].dt_ms;
                    rec.can_id = ICM_UNPACK_CAN_ID(s_uartBatchTmp.records[i].id_dlc_flags);
                    rec.bus_id = s_uartBatchTmp.bus_id;
                    rec.dlc    = ICM_UNPACK_CAN_DLC(s_uartBatchTmp.records[i].id_dlc_flags);
                    if (rec.dlc > 8U) rec.dlc = 8U;
                    rec.flags  = ICM_UNPACK_SELF_TX(s_uartBatchTmp.records[i].id_dlc_flags) ? ICM_CAN_FLAG_SELF_TX : ICM_CAN_FLAG_NONE;
                    memcpy(rec.data, s_uartBatchTmp.records[i].data, 8U);
                    if (rec.can_id == 0x7FEU && rec.dlc == 8U &&
                        rec.data[0] == 'S' && rec.data[1] == 'E' && rec.data[2] == 'L' && rec.data[3] == 'F') {
                        rec.flags |= ICM_CAN_FLAG_SYNTH_TEST;
                        synthCount++;
                    } else if ((rec.flags & ICM_CAN_FLAG_SELF_TX) == 0U) {
                        realRxCount++;
                    }
                    pushCanRecord(s_uartBatchTmp.bus_id, rec);
                }
                if (realRxCount > 0U) {
                    if (s_uartBatchTmp.bus_id == ICM_BUS_IBUS) {
                        g_lastIbusRxActMs  = nowMs;
                        g_core0Snap.ibusOk = true;
                    } else if (s_uartBatchTmp.bus_id == ICM_BUS_PBUS) {
                        g_lastPbusRxActMs  = nowMs;
                        g_core0Snap.pbusOk = true;
                    }
                }
                if (synthCount > 0U) {
                    usbSlcanOnSynthFrame(synthCount);
                }
            }
            break;

        case ICM_MSG_CAN_FRAME:
            if (hdr.payload_len == sizeof(IcmCanFramePayload)) {
                IcmCanFramePayload f{};
                memcpy(&f, payload, sizeof(f));
                CanLogRecord rec{};
                rec.ts_ms  = f.ts_ms;
                rec.can_id = f.can_id;
                rec.bus_id = f.bus_id;
                rec.dlc    = (f.dlc > 8U) ? 8U : f.dlc;
                rec.flags  = f.frame_flags;
                memcpy(rec.data, f.data, 8U);
                pushCanRecord(f.bus_id, rec);
                if ((rec.flags & (ICM_CAN_FLAG_SELF_TX | ICM_CAN_FLAG_SYNTH_TEST)) == 0U) {
                    if (f.bus_id == ICM_BUS_IBUS) {
                        g_lastIbusRxActMs  = nowMs;
                        g_core0Snap.ibusOk = true;
                    } else if (f.bus_id == ICM_BUS_PBUS) {
                        g_lastPbusRxActMs  = nowMs;
                        g_core0Snap.pbusOk = true;
                    }
                }
            }
            break;

        case ICM_MSG_TELEM_FULL:
            if (hdr.payload_len >= 44U) {
                IcmTelemFullPayload t{};
                t.iat_c = -99;
                const size_t copyLen = min<size_t>(hdr.payload_len, sizeof(t));
                memcpy(&t, payload, copyLen);
                g_core0Snap.c2LinkOk   = true;
                g_core0Snap.c2LastRxMs = nowMs;
                g_core0Snap.c1LinkOk   = (t.c6_1_link_ok != 0U);
                if (t.c6_1_link_ok != 0U) g_core0Snap.c1LastRxMs = nowMs;
                if (t.pbus_ok != 0U) g_lastPbusRxActMs = nowMs;
                if (t.ibus_ok != 0U) g_lastIbusRxActMs = nowMs;
                g_core0Snap.pbusOk = g_core0Snap.c1LinkOk &&
                                     ((t.pbus_ok != 0U) ||
                                      (g_lastPbusRxActMs != 0U && icm_elapsed_ms(nowMs, g_lastPbusRxActMs) <= 2500UL));
                g_core0Snap.ibusOk = g_core0Snap.c2LinkOk &&
                                     ((t.ibus_ok != 0U) ||
                                      (g_lastIbusRxActMs != 0U && icm_elapsed_ms(nowMs, g_lastIbusRxActMs) <= 2500UL));
                if (t.rpm > 0U) {
                    g_core0Snap.rpm = t.rpm;
                } else if (g_lastDirectPbusRpmMs != 0U && icm_elapsed_ms(nowMs, g_lastDirectPbusRpmMs) <= 600UL) {
                    g_core0Snap.rpm = g_lastDirectPbusRpm;
                } else if (g_lastDirectIbusRpmMs != 0U && icm_elapsed_ms(nowMs, g_lastDirectIbusRpmMs) <= 1000UL) {
                    g_core0Snap.rpm = g_lastDirectIbusRpm;
                } else {
                    g_core0Snap.rpm = 0U;
                }
                g_core0Snap.speedKph10 = t.speed_kph10;
                if (t.pbus_ok != 0U || t.ibus_ok != 0U) {
                    updateParkedTelemetryTrack(g_core0Snap, t.speed_kph10, nowMs);
                }
                g_core0Snap.coolantC      = t.coolant_c;
                g_core0Snap.ambientC      = t.ambient_c;
                g_core0Snap.atfC          = t.atf_c;
                g_core0Snap.iatC          = t.iat_c;
                g_core0Snap.iatValid      = (t.ext_flags & ICM_EXT_IAT_VALID) != 0U;
                g_core0Snap.reverseActive = (t.ext_flags & ICM_EXT_REVERSE_ACTIVE) != 0U;
                g_core0Snap.scanBusy      = (t.ext_flags & ICM_EXT_SCAN_BUSY) != 0U;
                g_core0Snap.remFuelPct    = t.rem_fuel_pct;
                g_core0Snap.usedFuelMl    = t.used_fuel_ml;
                g_core0Snap.boostPct      = t.boost_pct;
                if (t.boost_pct > g_core0Snap.peakBoostPct) {
                    g_core0Snap.peakBoostPct = t.boost_pct;
                }
                g_core0Snap.boostPsi = (hdr.payload_len >= 46U)
                                           ? (static_cast<float>(t.boost_psi_x10) * 0.1f)
                                           : (static_cast<float>(t.boost_pct) * 0.25f);
                if (!g_boostPullActive) {
                    if (g_core0Snap.boostPsi >= BOOST_PULL_START_PSI) {
                        g_boostPullActive        = true;
                        g_boostLowSinceMs        = 0U;
                        g_core0Snap.peakBoostPsi = g_core0Snap.boostPsi;
                    }
                } else {
                    if (g_core0Snap.boostPsi > g_core0Snap.peakBoostPsi) {
                        g_core0Snap.peakBoostPsi = g_core0Snap.boostPsi;
                    }
                    if (g_core0Snap.boostPsi <= BOOST_PULL_END_PSI) {
                        if (g_boostLowSinceMs == 0U) {
                            g_boostLowSinceMs = nowMs;
                        } else if ((nowMs - g_boostLowSinceMs) >= BOOST_PULL_HOLD_MS) {
                            g_boostPullActive = false;
                            g_boostLowSinceMs = 0U;
                        }
                    } else {
                        g_boostLowSinceMs = 0U;
                    }
                }
                g_core0Snap.doorMask     = t.door_mask;
                g_core0Snap.gearPrndm    = t.gear_prndm;
                g_core0Snap.instBrt      = t.inst_brt;
                g_core0Snap.rtcYear      = t.rtc_year;
                g_core0Snap.rtcMonth     = t.rtc_month;
                g_core0Snap.rtcDay       = t.rtc_day;
                g_core0Snap.rtcHour      = t.rtc_hour;
                g_core0Snap.rtcMin       = t.rtc_min;
                g_core0Snap.rtcSec       = t.rtc_sec;
                g_core0Snap.rtcStat      = t.rtc_stat;
                g_core0Snap.ign060Word   = t.ign_060_word;
                g_core0Snap.batteryMv    = t.battery_mv;
                g_core0Snap.powerMode    = (t.ign_060_word != 0U) ? ICM_PWR_IGN_ON : ICM_PWR_SLEEP_OFF;
                g_core0Snap.keyOutRemSec = t.key_out_rem_sec;
                g_core0Snap.dtcCount     = (dtcStoreCount() > 0U)
                                               ? static_cast<uint8_t>(min<size_t>(255U, dtcStoreCount()))
                                               : t.dtc_count;
                g_core0Snap.statusBits   = t.status_bits;
                g_core0Snap.telltaleBits = t.telltale_bits;
                g_core0Snap.dashFbFlags  = t.dash_fb_flags;
                g_core0Snap.crankStatus  = t.crank_status;
                g_core0Snap.nightPanel   = (t.status_bits & ICM_TEL_NIGHT_PANEL) != 0U;
                g_core0Snap.espOffActive = (t.status_bits & ICM_TEL_ESP_OFF_ACTIVE) != 0U;
                g_core0Snap.ptMode       = getUsbPassthroughMode();
                updateSdRtcStamp(t.rtc_year, t.rtc_month, t.rtc_day, t.rtc_hour, t.rtc_min, t.rtc_sec);
                updateMpgModel(g_core0Snap, nowMs);
                const bool awake = (t.ign_060_word != 0U);
                if (awake) {
                    g_core0WasCarAwake = true;
                    notifySdBusAwake();
                } else if (g_core0WasCarAwake) {
                    g_core0WasCarAwake = false;
                    saveTripStateNvs(g_core0Snap, nowMs);
                }
            }
            break;

        case ICM_MSG_TELEM_T8_LIVE:
            if (hdr.payload_len == sizeof(IcmTelemT8LivePayload)) {
                IcmTelemT8LivePayload t8{};
                memcpy(&t8, payload, sizeof(t8));
                g_core0Snap.t8LiveFlags = t8.flags;
                g_core0Snap.t8IgnDegX10 = t8.ign_deg_x10;
                memcpy(g_core0Snap.t8KnkCnt, t8.knk_cnt, sizeof(t8.knk_cnt));
                memcpy(g_core0Snap.t8MissfCnt, t8.missf_cnt, sizeof(t8.missf_cnt));
                if ((t8.flags & ICM_T8_LIVE_POLL_ERR) != 0U && t8.err_seq != g_lastT8ErrSeq) {
                    g_lastT8ErrSeq = t8.err_seq;
                    char errTxt[36];
                    if (t8.last_nrc != 0U) {
                        snprintf(errTxt, sizeof(errTxt), "0x7E8 NRC 0x%02X", static_cast<unsigned>(t8.last_nrc));
                    } else {
                        snprintf(errTxt, sizeof(errTxt), "0x7E8 TIMEOUT");
                    }
                    icm2_notify_error(ERR_SRC_T8_POLL, t8.last_nrc, errTxt);
                }
            }
            break;

        case ICM_MSG_VIN:
            if (hdr.payload_len == sizeof(IcmVinPayload)) {
                IcmVinPayload v{};
                memcpy(&v, payload, sizeof(v));
                memcpy(g_core0Snap.vin, v.vin, 18U);
                saabDiagOnBroadcastVin(v.vin);
            }
            break;

        case ICM_MSG_LOG_FLUSH:
            requestSdFlush();
            break;

        default:
            break;
    }

    if ((!wasC2 && g_core0Snap.c2LinkOk) || (!wasC1 && g_core0Snap.c1LinkOk)) {
        writeSnapshot(g_core0Snap);
    }
}


// =============================================================================
// Handheld On-Demand 9-3 Car Controls (Windows $AE, SID/Service Reset, Trunk,
// & Physical-0x245-$28 + 0x060/0x120 Push-to-Start Crank; 0x00 TX in Flash-Safe)
// =============================================================================
struct GdDashBtnEvt {
    uint8_t  kind;     // 1 = DashBtn, 2 = Custom310
    uint8_t  a;
    uint8_t  b;
    uint8_t  c;
    uint8_t  d;
    uint16_t pulseMs;
};

QueueHandle_t s_gdCarCtrlQ = nullptr;

// Passively mirrored bus state for non-destructive read-modify-write
uint8_t  s_mir310[8]        = { 0x00U, 0x00U, 0x00U, 0x42U, 0x40U, 0x00U, 0x00U, 0x00U };
uint8_t  s_mir060[3]        = { 0x80U, 0xC6U, 0x00U };
bool     s_hl370On          = false;
uint8_t  s_instBrt          = 220U;
bool     s_nightPanel       = false;

// Momentary I-Bus CLEAR / Service Reset timers
bool     s_clrPulseActive   = false;
uint32_t s_clrReleaseAtMs   = 0U;
uint32_t s_clrNextTxMs      = 0U;
bool     s_svcResetActive   = false;
uint32_t s_svcResetEndMs    = 0U;
uint32_t s_svcNextTxMs      = 0U;

// Momentary Window $AE hold state (DDM 0x243 / PDM 0x248)
bool     s_winActive        = false;
uint8_t  s_winDoorNode      = 0U;
uint8_t  s_winDir           = 0U;
uint32_t s_winExpireMs      = 0U;
uint32_t s_winLastTxMs      = 0U;
uint32_t s_winLast3eMs      = 0U;

// Momentary Trunk $AE release state
bool     s_trunkActive      = false;
uint32_t s_trunkRelAtMs     = 0U;

// Momentary P-Bus Crank state (0x245 $28 mute -> 0x060 START + 0x120 0x03 -> 0x120 0x00 + 0x245 $20)
bool     s_crankActive      = false;
uint32_t s_crankStartMs     = 0U;
uint32_t s_crankExpireMs    = 0U;
uint32_t s_crankLastTxMs    = 0U;
uint32_t s_crankLast3eMs    = 0U;
uint32_t s_crankCooldownEnd = 0U;

uint16_t gdDoorCanId(uint8_t doorNode) {
    switch (doorNode) {
        case ICM_WIN_DDM:  return 0x243U;
        case ICM_WIN_PDM:  return 0x248U;
        case ICM_WIN_RLDM: return 0x24AU;
        case ICM_WIN_RRDM: return 0x24BU;
        default:           return 0x243U;
    }
}

void gdSendWindowAeFrame(uint8_t doorNode, uint8_t dir) {
    uint8_t tx[8] = {0};
    if (dir == ICM_WIN_STOP) {
        tx[0] = 0x02U; tx[1] = 0xAEU; tx[2] = 0x00U;
    } else if (doorNode == ICM_WIN_DDM) {
        tx[0] = 0x06U; tx[1] = 0xAEU; tx[2] = 0x01U;
        tx[3] = (dir == ICM_WIN_UP) ? 0x20U : 0x80U;
        tx[5] = 0xE0U;
    } else if (doorNode == ICM_WIN_PDM) {
        tx[0] = 0x06U; tx[1] = 0xAEU; tx[2] = 0x01U;
        tx[4] = (dir == ICM_WIN_UP) ? 0x20U : 0x80U;
        tx[6] = 0xE0U;
    } else {
        const uint8_t m = (dir == ICM_WIN_UP) ? 0x01U : 0x02U;
        tx[0] = 0x06U; tx[1] = 0xAEU; tx[2] = 0x01U; tx[3] = m; tx[5] = m;
    }
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, gdDoorCanId(doorNode), tx, 8U, false);
}

void gdStopCrankNow(uint32_t nowMs, bool setCooldown) {
    if (!s_crankActive) return;
    s_crankActive = false;
    const uint8_t f120Off[1] = { 0x00U };
    const uint8_t f20Cim[8]  = { 0x01U, 0x20U, 0U, 0U, 0U, 0U, 0U, 0U };
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x120UL, f120Off, 1U, false);
    vTaskDelay(pdMS_TO_TICKS(8));
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x120UL, f120Off, 1U, false);
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x060UL, s_mir060, 3U, false);
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, f20Cim, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(15));
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, f20Cim, 8U, false);
    if (setCooldown) {
        s_crankCooldownEnd = (nowMs + 1800UL) | 1UL;
    }
    g_core0Snap.crankStatus = setCooldown ? ICM_CRANK_ST_COOLDOWN : 0U;
}

void gdStopWindowNow() {
    if (!s_winActive) return;
    const uint8_t dn = s_winDoorNode;
    s_winActive = false;
    s_winDir    = ICM_WIN_STOP;
    gdSendWindowAeFrame(dn, ICM_WIN_STOP);
    vTaskDelay(pdMS_TO_TICKS(15));
    gdSendWindowAeFrame(dn, ICM_WIN_STOP);
}

void gdEmit310Once() {
    uint8_t f[8];
    memcpy(f, s_mir310, 8U);
    f[1] &= static_cast<uint8_t>(~0x01U); // Never assert ESP bit b1[0] from handheld
    if (s_svcResetActive) f[0] |= 0x01U;
    else                  f[0] &= static_cast<uint8_t>(~0x01U);
    if (s_clrPulseActive) f[5] |= 0x80U;
    else                  f[5] &= static_cast<uint8_t>(~0x80U);
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x310UL, f, 8U, false);
}

void gdEmit460Once() {
    uint8_t f460[5] = {0};
    f460[0] = s_nightPanel ? 0x40U : 0x00U;
    f460[1] = s_hl370On ? s_instBrt : 0x00U;
    f460[2] = s_hl370On ? (s_nightPanel ? static_cast<uint8_t>(s_instBrt / 2U) : s_instBrt) : 0x00U;
    f460[3] = 0x03U;
    f460[4] = s_nightPanel ? static_cast<uint8_t>(s_instBrt / 2U) : s_instBrt;
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x460UL, f460, 5U, false);
}

void gdSnoopMirrorsFromDongle() {
    GunkSnifferLine lines[16]{};
    const size_t nI = g_dongle.copySnifferLines(lines, 16U, GD_BUS_IBUS_SWCAN);
    for (size_t i = 0U; i < nI; ++i) {
        if (lines[i].id == 0x310UL && lines[i].dlc >= 7U) {
            memcpy(s_mir310, lines[i].data, (lines[i].dlc > 8U) ? 8U : lines[i].dlc);
            s_mir310[1] &= static_cast<uint8_t>(~0x01U);
        } else if (lines[i].id == 0x370UL && lines[i].dlc >= 2U) {
            s_hl370On = (lines[i].data[1] & 0x80U) != 0U;
        } else if (lines[i].id == 0x170UL && lines[i].dlc >= 3U && lines[i].data[2] == 0xFFU) {
            if (s_svcResetActive) {
                s_svcResetActive = false;
                g_core0Snap.statusBits |= ICM_TEL_SERVICE_ACK;
                gdEmit310Once();
            }
        }
    }
    const size_t nP = g_dongle.copySnifferLines(lines, 16U, GD_BUS_PBUS_500K);
    for (size_t i = 0U; i < nP; ++i) {
        if (lines[i].id == 0x060UL && lines[i].dlc >= 3U && !s_crankActive) {
            memcpy(s_mir060, lines[i].data, 3U);
        }
    }
}

void gdServiceHandheldCarControls(uint32_t nowMs) {
    const bool exclusiveBusy = isFlashSafeActive() || flasherBusSessionActive() ||
                               saabDiagBusSessionActive() || s_qdtcWorkerActive ||
                               (getUsbPassthroughMode() != PT_OFF);
    if (exclusiveBusy || !g_dongle.isCarConnectedNow()) {
        if (s_crankActive) gdStopCrankNow(nowMs, false);
        if (s_winActive)   gdStopWindowNow();
        s_clrPulseActive = false;
        s_svcResetActive = false;
        s_trunkActive    = false;
        if (s_gdCarCtrlQ) xQueueReset(s_gdCarCtrlQ);
        return;
    }

    gdSnoopMirrorsFromDongle();

    // Drain queued Dash Button / Custom 0x310 events
    if (s_gdCarCtrlQ) {
        GdDashBtnEvt ev{};
        while (xQueueReceive(s_gdCarCtrlQ, &ev, 0) == pdTRUE) {
            if (ev.kind == 1U) {
                if (ev.a == ICM_BTN_ESP_OFF) continue;
                if (ev.a == ICM_BTN_CLEAR) {
                    if (ev.b == ICM_BTN_ACT_RELEASE && !s_clrPulseActive) continue;
                    s_clrPulseActive = true;
                    const uint32_t dur = (ev.pulseMs >= 120U && ev.pulseMs <= 2000U) ? ev.pulseMs : 280UL;
                    s_clrReleaseAtMs = (nowMs + dur) | 1UL;
                    s_clrNextTxMs    = (nowMs + 110UL) | 1UL;
                    gdEmit310Once();
                } else if (ev.a == ICM_BTN_SERVICE_RESET) {
                    s_svcResetActive = (ev.b != ICM_BTN_ACT_RELEASE);
                    s_svcResetEndMs  = (nowMs + 1500UL) | 1UL;
                    s_svcNextTxMs    = (nowMs + 180UL) | 1UL;
                    gdEmit310Once();
                } else if (ev.a == ICM_BTN_NIGHT_PANEL) {
                    if (ev.b == ICM_BTN_ACT_TOGGLE) s_nightPanel = !s_nightPanel;
                    else                            s_nightPanel = (ev.b == ICM_BTN_ACT_PRESS);
                    if (ev.c >= 16U) s_instBrt = ev.c;
                    gdEmit460Once();
                } else if (ev.a == ICM_BTN_BRT_UP || ev.a == ICM_BTN_BRT_DOWN) {
                    if (ev.b != ICM_BTN_ACT_RELEASE) {
                        if (ev.c >= 16U) s_instBrt = ev.c;
                        gdEmit460Once();
                    }
                } else if (ev.a == ICM_BTN_SELECT) {
                    if (ev.b != ICM_BTN_ACT_RELEASE) {
                        const uint8_t f740[6] = { 0x01U, 0U, 0U, 0U, 0U, 0U };
                        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x740UL, f740, 6U, false);
                    }
                } else if (ev.a == ICM_BTN_CUSTOM_MENU) {
                    if (ev.b != ICM_BTN_ACT_RELEASE) {
                        const uint8_t f740[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
                        gdEmit310Once();
                        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x740UL, f740, 6U, false);
                    }
                }
            } else if (ev.kind == 2U) {
                s_mir310[0] = static_cast<uint8_t>((s_mir310[0] & ~0x30U) | (ev.a & 0x30U));
                s_mir310[1] = static_cast<uint8_t>((s_mir310[1] & ~0x21U) | (ev.d ? 0x20U : 0x00U));
                s_mir310[6] = static_cast<uint8_t>((s_mir310[6] & 0x0FU)   | (ev.b & 0xF0U));
                gdEmit310Once();
            }
        }
    }

    // Service CLEAR pulse release
    if (s_clrPulseActive) {
        if (static_cast<int32_t>(nowMs - s_clrReleaseAtMs) >= 0) {
            s_clrPulseActive = false;
            gdEmit310Once();
        } else if (static_cast<int32_t>(nowMs - s_clrNextTxMs) >= 0) {
            s_clrNextTxMs = (nowMs + 120UL) | 1UL;
            gdEmit310Once();
        }
    }

    // Service Oil Service Reset pulse
    if (s_svcResetActive) {
        if (static_cast<int32_t>(nowMs - s_svcResetEndMs) >= 0) {
            s_svcResetActive = false;
            gdEmit310Once();
        } else if (static_cast<int32_t>(nowMs - s_svcNextTxMs) >= 0) {
            s_svcNextTxMs = (nowMs + 180UL) | 1UL;
            gdEmit310Once();
        }
    }

    // Service Trunk $AE release
    if (s_trunkActive && static_cast<int32_t>(nowMs - s_trunkRelAtMs) >= 0) {
        s_trunkActive = false;
        const uint8_t relAe[8] = { 0x02U, 0xAEU, 0x00U, 0U, 0U, 0U, 0U, 0U };
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x249UL, relAe, 8U, false);
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x242UL, relAe, 8U, false);
    }

    // Service Window $AE hold + deadman stop
    if (s_winActive) {
        if (static_cast<int32_t>(nowMs - s_winExpireMs) >= 0) {
            gdStopWindowNow();
        } else {
            if ((nowMs - s_winLast3eMs) >= 1400UL) {
                s_winLast3eMs = nowMs;
                const uint8_t tp[8] = { 0x01U, 0x3EU, 0U, 0U, 0U, 0U, 0U, 0U };
                (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, gdDoorCanId(s_winDoorNode), tp, 8U, false);
            }
            if ((nowMs - s_winLastTxMs) >= 170UL) {
                s_winLastTxMs = nowMs;
                gdSendWindowAeFrame(s_winDoorNode, s_winDir);
            }
        }
    }

    // Service P-Bus Push-to-Start Crank (25 ms cadence, instant RPM >= 400 / deadman / 5s cutoff)
    if (s_crankCooldownEnd != 0U && static_cast<int32_t>(nowMs - s_crankCooldownEnd) >= 0) {
        s_crankCooldownEnd = 0U;
        if (!s_crankActive) g_core0Snap.crankStatus = 0U;
    }
    if (s_crankActive) {
        GunkDongLiveState ls{};
        g_dongle.getLiveState(ls);
        const uint16_t effRpm = (ls.liveRpm > g_core0Snap.rpm) ? ls.liveRpm : g_core0Snap.rpm;
        const uint16_t effSpd = (ls.liveSpeedKph10 > g_core0Snap.speedKph10) ? ls.liveSpeedKph10 : g_core0Snap.speedKph10;
        if (effRpm >= 400U || effSpd > 0U ||
            static_cast<int32_t>(nowMs - s_crankExpireMs) >= 0 ||
            (nowMs - s_crankStartMs) >= 5000UL) {
            gdStopCrankNow(nowMs, true);
        } else {
            if ((nowMs - s_crankLast3eMs) >= 1300UL) {
                s_crankLast3eMs = nowMs;
                const uint8_t f3e[8] = { 0x01U, 0x3EU, 0U, 0U, 0U, 0U, 0U, 0U };
                (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, f3e, 8U, false);
            }
            if ((nowMs - s_crankLastTxMs) >= 25UL) {
                s_crankLastTxMs = nowMs;
                uint8_t f060[3] = {
                    static_cast<uint8_t>(s_mir060[0] | 0xA0U),
                    static_cast<uint8_t>((s_mir060[1] & static_cast<uint8_t>(~0x0EU)) | 0xE0U | 0x08U),
                    s_mir060[2]
                };
                const uint8_t f120[1] = { 0x03U }; // Bit0 Primary Crank | Bit1 Secondary Interlock
                (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x060UL, f060, 3U, false);
                (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x120UL, f120, 1U, false);
            }
        }
    }
}


void drainUiCommands() {
    UiOutboundCmd cmd{};
    while (g_uiCmdQueue && xQueueReceive(g_uiCmdQueue, &cmd, 0) == pdTRUE) {
        switch (cmd.type) {
            case UI_CMD_LOG_FLUSH:
                requestSdFlush();
                break;

            case UI_CMD_SD_TOGGLE:
                toggleSdLogging();
                g_logStartUartDrops = g_router.uartDrops() + g_router.seqDrops();
                break;

            case UI_CMD_SD_SET_MODE:
                setSdLoggingMode(static_cast<SdLoggingMode>(cmd.data.u8Val));
                g_logStartUartDrops = g_router.uartDrops() + g_router.seqDrops();
                break;

            case UI_CMD_RESET_TRIP:
                g_core0Snap.tripMiles    = 0.0f;
                g_core0Snap.tripFuelGal  = 0.0f;
                g_core0Snap.avgMpg       = 0.0f;
                g_core0Snap.peakBoostPct = 0U;
                g_core0Snap.peakBoostPsi = 0.0f;
                g_boostPullActive        = false;
                g_boostLowSinceMs        = 0U;
                g_recentMiles            = 0.0f;
                g_recentGal              = 0.0f;
                saveTripStateNvs(g_core0Snap, millis());
                break;

            case UI_CMD_RESET_PEAK_BOOST:
                g_core0Snap.peakBoostPct = 0U;
                g_core0Snap.peakBoostPsi = 0.0f;
                g_boostPullActive        = false;
                g_boostLowSinceMs        = 0U;
                break;

            case UI_CMD_DIAG_CMD: {
                if (flasherBusSessionActive() || saabDiagBusSessionActive() || s_qdtcWorkerActive) {
                    g_core0Snap.dtcScanRunning  = false;
                    g_core0Snap.dtcClearRunning = false;
                    g_core0Snap.dtcLastOpResult = 2U;
                    break;
                }
                if (cmd.data.diagCmd.cmd == ICM_DIAG_CLEAR_ALL && g_core0Snap.rpm != 0U) {
                    g_core0Snap.dtcScanRunning  = false;
                    g_core0Snap.dtcClearRunning = false;
                    g_core0Snap.dtcOpEndMs      = 0U;
                    g_core0Snap.dtcLastOpResult = 1U;
                    break;
                }
                const uint32_t nowMs = millis();
                g_core0Snap.dtcOpEndMs      = nowMs + 8000UL;
                g_core0Snap.dtcLastOpResult = 0U;
                if (cmd.data.diagCmd.cmd == ICM_DIAG_SCAN_ALL) {
                    dtcStoreBeginScan();
                    g_core0Snap.dtcCount        = 0U;
                    g_core0Snap.dtcEcusHeardP   = 0U;
                    g_core0Snap.dtcEcusHeardI   = 0U;
                    g_core0Snap.dtcScanRunning  = true;
                    g_core0Snap.dtcClearRunning = false;
                } else if (cmd.data.diagCmd.cmd == ICM_DIAG_CLEAR_ALL) {
                    g_core0Snap.dtcClearRunning = true;
                    g_core0Snap.dtcScanRunning  = false;
                }
                s_qdtcJob          = cmd.data.diagCmd;
                s_qdtcWorkerActive = true;
                if (xTaskCreatePinnedToCore(taskQuickDtcWorker, "Task_QuickDtc", 10240, nullptr, 10, nullptr, 0) != pdPASS) {
                    s_qdtcWorkerActive          = false;
                    g_core0Snap.dtcScanRunning  = false;
                    g_core0Snap.dtcClearRunning = false;
                    g_core0Snap.dtcOpEndMs      = 0U;
                    g_core0Snap.dtcLastOpResult = 2U;
                }
                break;
            }

            case UI_CMD_DTC_SAVE_CSV:
                requestDtcCsvExport();
                break;

            case UI_CMD_PASSTHROUGH_SET: {
                const UsbPassthroughMode pt = static_cast<UsbPassthroughMode>(cmd.data.u8Val);
                if (pt != PT_OFF && (flasherBusSessionActive() || saabDiagBusSessionActive())) break;
                setUsbPassthroughMode(pt);
                if (pt != PT_OFF) {
                    setSdLoggingMode(LOG_OFF);
                }
                break;
            }

            case UI_CMD_BUS_MODE: {
                g_uiBusMode = cmd.data.busMode;
                if (isFlashSafeActive() || getUsbPassthroughMode() != PT_OFF || s_qdtcWorkerActive ||
                    flasherBusSessionActive() || saabDiagBusSessionActive()) {
                    g_uiBusMode.mode_flags &= static_cast<uint8_t>(~ICM_UIBUS_POLL_T8_CARD7);
                }
                g_uiBusMode.seq++;
                g_router.send(ICM_NODE_BROADCAST, ICM_MSG_UI_BUS_MODE, ICM_FLAG_HIGH_PRIO,
                              &g_uiBusMode, sizeof(g_uiBusMode));
                break;
            }

            case UI_CMD_WINDOW_CTRL: {
                if (cmd.data.winCtrl.dir == ICM_WIN_STOP) {
                    gdStopWindowNow();
                    break;
                }
                if (isFlashSafeActive() || flasherBusSessionActive() || saabDiagBusSessionActive() ||
                    s_qdtcWorkerActive || getUsbPassthroughMode() != PT_OFF || !g_dongle.isCarConnectedNow()) {
                    break;
                }
                const uint32_t nowW = millis();
                const uint32_t ttl  = (cmd.data.winCtrl.hold_ttl_ms >= 150U) ? cmd.data.winCtrl.hold_ttl_ms : 420UL;
                const bool starting = (!s_winActive || s_winDoorNode != cmd.data.winCtrl.door_node || s_winDir != cmd.data.winCtrl.dir);
                s_winActive   = true;
                s_winDoorNode = cmd.data.winCtrl.door_node;
                s_winDir      = cmd.data.winCtrl.dir;
                s_winExpireMs = (nowW + ttl + 120UL) | 1UL;
                if (starting) {
                    s_winLastTxMs = nowW;
                    s_winLast3eMs = nowW;
                    gdSendWindowAeFrame(s_winDoorNode, s_winDir);
                }
                break;
            }

            case UI_CMD_TRUNK_RELEASE: {
                if (isFlashSafeActive() || flasherBusSessionActive() || saabDiagBusSessionActive() ||
                    s_qdtcWorkerActive || getUsbPassthroughMode() != PT_OFF || !g_dongle.isCarConnectedNow()) {
                    break;
                }
                GunkDongLiveState ls{};
                g_dongle.getLiveState(ls);
                if (g_core0Snap.speedKph10 > 80U || ls.liveSpeedKph10 > 80U) break;
                const uint8_t recTrunk[8] = { 0x06U, 0xAEU, 0x01U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U };
                const uint8_t bcmTrunk[8] = { 0x04U, 0xAEU, 0x02U, 0x20U, 0x20U, 0x00U, 0x00U, 0x00U };
                (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x249UL, recTrunk, 8U, false);
                (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x242UL, bcmTrunk, 8U, false);
                s_trunkActive  = true;
                s_trunkRelAtMs = (millis() + 320UL) | 1UL;
                break;
            }

            case UI_CMD_CRANK: {
                const uint32_t nowC = millis();
                if (cmd.data.crankCmd.action == ICM_CRANK_STOP) {
                    gdStopCrankNow(nowC, true);
                    break;
                }
                if (isFlashSafeActive() || flasherBusSessionActive() || saabDiagBusSessionActive() ||
                    s_qdtcWorkerActive || getUsbPassthroughMode() != PT_OFF || !g_dongle.isCarConnectedNow()) {
                    gdStopCrankNow(nowC, false);
                    break;
                }
                if (s_crankCooldownEnd != 0U && static_cast<int32_t>(nowC - s_crankCooldownEnd) < 0) {
                    break;
                }
                GunkDongLiveState ls{};
                g_dongle.getLiveState(ls);
                const uint16_t effRpm = (ls.liveRpm > g_core0Snap.rpm) ? ls.liveRpm : g_core0Snap.rpm;
                const uint16_t effSpd = (ls.liveSpeedKph10 > g_core0Snap.speedKph10) ? ls.liveSpeedKph10 : g_core0Snap.speedKph10;
                if (effRpm >= 400U || effSpd > 0U) {
                    gdStopCrankNow(nowC, true);
                    break;
                }
                const uint32_t ttl = (cmd.data.crankCmd.hold_ttl_ms >= 200U) ? cmd.data.crankCmd.hold_ttl_ms : 450UL;
                s_crankExpireMs = (nowC + ttl + 120UL) | 1UL;
                if (!s_crankActive) {
                    gdSnoopMirrorsFromDongle();
                    // Enter $10 02 session & $28 mute on physical 0x245 (CIM) ONLY — no $27 required, +15 stays ON
                    const uint8_t f10Cim[8] = { 0x02U, 0x10U, 0x02U, 0U, 0U, 0U, 0U, 0U };
                    const uint8_t f28Cim[8] = { 0x01U, 0x28U, 0U, 0U, 0U, 0U, 0U, 0U };
                    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, f10Cim, 8U, false);
                    vTaskDelay(pdMS_TO_TICKS(12));
                    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, f28Cim, 8U, false);
                    vTaskDelay(pdMS_TO_TICKS(15));
                    s_crankActive   = true;
                    s_crankStartMs  = nowC;
                    s_crankLast3eMs = nowC;
                    s_crankLastTxMs = nowC - 25UL;
                    g_core0Snap.crankStatus = ICM_CRANK_ST_ACTIVE;
                }
                break;
            }

            default:
                break;
        }
    }
}

void taskUartRxTx(void* param) {
    (void)param;
    uint32_t lastHbMs       = 0;
    uint32_t lastSnapMs     = 0;
    uint8_t  prevStreamMask = 0xFFU;

    while (true) {
        if (g_uartQuiescingForReboot) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        g_router.poll(onLocalPacket, nullptr);
        drainUiCommands();
        const uint32_t nowMs = millis();
        gdServiceHandheldCarControls(nowMs);

        flasherServiceUart(g_router);
        saabDiagServiceUart(g_router);
        g_router.serviceTx();

        GunkDongLiveState ls{};
        g_dongle.getLiveState(ls);
        const bool dongleLive = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
        const bool elmLock    = !ls.usbAttached && ls.bleConnected &&
                                ((ls.hbFlags & GD_HB_FLG_ELM_BLE_MODE) != 0U);
        if (!dongleLive || (ls.bleConnected && !ls.usbAttached)) {
            s_linkP.seen = false;
            s_linkI.seen = false;
        } else {
            if (s_linkP.seen && icm_elapsed_ms(nowMs, s_linkP.lastHbMs) > VehicleStateSnapshot::ICM_NODE_LINK_TIMEOUT_MS) {
                s_linkP.seen = false;
            }
            if (s_linkI.seen && icm_elapsed_ms(nowMs, s_linkI.lastHbMs) > VehicleStateSnapshot::ICM_NODE_LINK_TIMEOUT_MS) {
                s_linkI.seen = false;
            }
        }

        if (!dongleLive || elmLock) {
            g_core0Snap.c1LinkOk    = false;
            g_core0Snap.c2LinkOk    = false;
            g_core0Snap.pbusOk      = false;
            g_core0Snap.ibusOk      = false;
            g_core0Snap.rpm         = 0U;
            g_core0Snap.speedKph10  = 0U;
            g_core0Snap.speedMph    = 0.0f;
            g_core0Snap.batteryMv   = 0U;
            g_dongleMcuTempC10      = -999;
        } else {
            g_dongleMcuTempC10 = ls.mcuTempC10;
            uint8_t liveHealMask = 0U;
            if (ls.pbusActive) liveHealMask |= GD_ACT_PBUS;
            if (ls.ibusActive) liveHealMask |= GD_ACT_IBUS;
            if (liveHealMask != 0U) {
                g_dongle.clearBusErrorLatch(liveHealMask);
                if (g_core0Snap.dtcLastOpResult == 3U) {
                    g_core0Snap.dtcLastOpResult = 0U;
                }
            }
            if (!s_linkP.seen && !s_linkI.seen) {
                g_core0Snap.c1LinkOk = true;
                g_core0Snap.c2LinkOk = true;
                g_core0Snap.pbusOk   = ls.pbusActive || ls.pbusOnline;
                g_core0Snap.ibusOk   = ls.ibusActive || ls.ibusOnline;
            }
            if (ls.vbatMv > 0U) {
                g_core0Snap.batteryMv = ls.vbatMv;
            }
            // Mirror passive GunkDong v2.0 snooped telemetry (wired USB-C & wireless BLE heartbeat!)
            if (ls.ign060Word != 0U || !s_linkI.seen) {
                g_core0Snap.ign060Word = ls.ign060Word;
                g_core0Snap.powerMode  = (ls.ign060Word != 0U || ls.ignKeyOn) ? ICM_PWR_IGN_ON : ICM_PWR_SLEEP_OFF;
            }
            if (!s_linkP.seen) {
                g_core0Snap.rpm        = ls.liveRpm;
                g_core0Snap.speedKph10 = ls.liveSpeedKph10;
                if (ls.pbusActive || ls.ibusActive || ls.pbusOnline || ls.ibusOnline) {
                    updateParkedTelemetryTrack(g_core0Snap, ls.liveSpeedKph10, nowMs);
                }
                if (ls.coolantC > -50 && ls.coolantC < 200) g_core0Snap.coolantC = ls.coolantC;
                if (ls.ambientC > -50 && ls.ambientC < 120) g_core0Snap.ambientC = ls.ambientC;
                if (ls.fuelPct >= 0 && ls.fuelPct <= 100)   g_core0Snap.remFuelPct = ls.fuelPct;
                if (ls.gearPrndm != 0U)                     g_core0Snap.gearPrndm = ls.gearPrndm;
                g_core0Snap.doorMask = ls.doorMask;
                if (ls.snoopedVin[0] >= '0' && ls.snoopedVin[0] <= 'Z' && strlen(ls.snoopedVin) >= 11U) {
                    strncpy(g_core0Snap.vin, ls.snoopedVin, 17U);
                    g_core0Snap.vin[17] = '\0';
                }
                updateMpgModel(g_core0Snap, nowMs);
            }
        }

        icmS3LinkService(nowMs, g_core0Snap.c1LinkOk, g_core0Snap.c2LinkOk);
        if (icmS3TakeBusDiagPollRequest()) {
            g_router.send(ICM_NODE_BROADCAST, ICM_MSG_BUS_DIAG, ICM_FLAG_HIGH_PRIO, nullptr, 0U);
        }

        const SdLoggingMode lm = getSdLoggingMode();
        const bool sdOpen      = (lm != LOG_OFF) && !isSdSleepClosed();
        const bool wantPbus    = (sdOpen && (lm == LOG_PBUS || lm == LOG_BOTH)) || isUsbPbusStreamWanted() ||
                                 canLogFilterLiveStreamWanted(ICM_BUS_PBUS) ||
                                 flasherBusStreamWanted(ICM_BUS_PBUS) || saabDiagBusStreamWanted(ICM_BUS_PBUS);
        const bool wantIbus    = (sdOpen && (lm == LOG_IBUS || lm == LOG_BOTH)) || isUsbIbusStreamWanted() ||
                                 canLogFilterLiveStreamWanted(ICM_BUS_IBUS) ||
                                 flasherBusStreamWanted(ICM_BUS_IBUS) || saabDiagBusStreamWanted(ICM_BUS_IBUS);
        const bool flashSafe   = isFlashSafeActive() || flasherBusSessionActive() || saabDiagBusSessionActive();

        const uint8_t streamMask = static_cast<uint8_t>(
            (wantPbus ? static_cast<uint8_t>(ICM_HB_FLG_STREAM_PBUS) : 0U) |
            (wantIbus ? static_cast<uint8_t>(ICM_HB_FLG_STREAM_IBUS) : 0U) |
            (flashSafe ? static_cast<uint8_t>(ICM_HB_FLG_FLASH_SAFE) : 0U));

        if (streamMask != prevStreamMask || icm_elapsed_ms(nowMs, lastHbMs) >= 500UL) {
            prevStreamMask = streamMask;
            lastHbMs       = nowMs;
            IcmHeartbeatPayload hb{};
            hb.uptime_ms    = nowMs;
            hb.status_flags = (g_core0Snap.sdReady ? static_cast<uint8_t>(ICM_HB_FLG_BUS_OK) : 0x00U) |
                              static_cast<uint8_t>(ICM_HB_FLG_PEER_OK) |
                              streamMask;
            g_router.send(ICM_NODE_BROADCAST, ICM_MSG_HEARTBEAT, ICM_FLAG_HIGH_PRIO, &hb, sizeof(hb));
        }

        if (icm_elapsed_ms(nowMs, lastSnapMs) >= 20UL) {
            lastSnapMs = nowMs;
            getSdLoggerStats(s_uartSdStatsTmp);
            g_core0Snap.uartDrops      = g_router.uartDrops() + g_router.seqDrops();
            g_core0Snap.crcErrors      = g_router.crcErrors() + getSimCrcErrors();
            g_core0Snap.sdReady        = s_uartSdStatsTmp.sdReady;
            g_core0Snap.logEnabled     = s_uartSdStatsTmp.logEnabled;
            g_core0Snap.loggingMode    = s_uartSdStatsTmp.loggingMode;
            g_core0Snap.sdAlert        = s_uartSdStatsTmp.sdAlert;
            if (s_uartSdStatsTmp.loggingMode != LOG_OFF && g_core0Snap.sdAlert == SD_ALERT_NONE &&
                g_core0Snap.uartDrops > g_logStartUartDrops) {
                g_core0Snap.sdAlert = SD_ALERT_DROPS;
            }
            strncpy(g_core0Snap.sdActivePath, s_uartSdStatsTmp.sdActivePath, sizeof(g_core0Snap.sdActivePath) - 1U);
            g_core0Snap.sdActivePath[sizeof(g_core0Snap.sdActivePath) - 1U] = '\0';
            g_core0Snap.loggedIBus     = s_uartSdStatsTmp.loggedIBus;
            g_core0Snap.loggedPBus     = s_uartSdStatsTmp.loggedPBus;
            g_core0Snap.ibusBytes      = s_uartSdStatsTmp.ibusBytes;
            g_core0Snap.pbusBytes      = s_uartSdStatsTmp.pbusBytes;
            g_core0Snap.sdDrops        = s_uartSdStatsTmp.sdDrops;
            g_core0Snap.dtcSaveSeq     = s_uartSdStatsTmp.dtcSaveSeq;
            g_core0Snap.dtcLastSavedOk = s_uartSdStatsTmp.dtcLastSavedOk;
            strncpy(g_core0Snap.dtcLastFile, s_uartSdStatsTmp.dtcLastFile, sizeof(g_core0Snap.dtcLastFile) - 1U);
            g_core0Snap.dtcLastFile[sizeof(g_core0Snap.dtcLastFile) - 1U] = '\0';

            g_core0Snap.ptMode = getUsbPassthroughMode();
            getUsbPassthroughStats(g_core0Snap.ptChannelOpen, g_core0Snap.ptTxFrames, g_core0Snap.ptRxFrames);
            writeSnapshot(g_core0Snap);
        }

        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

constexpr uint32_t kUiRenderStackBytes = 36864U;
constexpr uint32_t kUiRenderStackDepth = kUiRenderStackBytes / sizeof(StackType_t);
alignas(16) static StackType_t s_uiRenderStack[kUiRenderStackDepth];
static StaticTask_t            s_uiRenderTcb;

// ---- Boot reset diagnostics (USB-Serial-JTAG / UART) ------------------------------------------
const char* gdResetReasonName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:    return "POWERON";
        case ESP_RST_EXT:        return "EXT_PIN";
        case ESP_RST_SW:         return "SW (esp_restart)";
        case ESP_RST_PANIC:      return "PANIC (exception/abort/assert)";
        case ESP_RST_INT_WDT:    return "INT_WDT";
        case ESP_RST_TASK_WDT:   return "TASK_WDT";
        case ESP_RST_WDT:        return "OTHER_WDT (RTC/MWDT)";
        case ESP_RST_DEEPSLEEP:  return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:   return "BROWNOUT";
        case ESP_RST_SDIO:       return "SDIO";
        case ESP_RST_USB:        return "USB";
        case ESP_RST_JTAG:       return "JTAG";
        case ESP_RST_EFUSE:      return "EFUSE";
        case ESP_RST_PWR_GLITCH: return "PWR_GLITCH";
        case ESP_RST_CPU_LOCKUP: return "CPU_LOCKUP";
        default:                 return "UNKNOWN";
    }
}

void gdPrintBootResetReport() {
    const esp_reset_reason_t r = esp_reset_reason();
    Serial.printf("[BOOT] esp_reset_reason()=%d %s | freeInt=%lu largestIntDma=%lu freePsram=%lu\n",
                  static_cast<int>(r), gdResetReasonName(r),
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    gunkdongBleClientPrintBootDiag(Serial);
}

// USB CDC (HWCDC) usually is not open yet when setup() prints; re-print once the host is attached.
void gdServiceBootResetReport() {
#if ARDUINO_USB_CDC_ON_BOOT
    static bool s_done = false;
    if (s_done) return;
    if (millis() > 120000UL) { s_done = true; return; }
    if (millis() >= 3000UL && Serial) {
        s_done = true;
        gdPrintBootResetReport();
    }
#endif
}

} // namespace

void icmPrepareUart1ForAppRestart() {
    setUsbPassthroughMode(PT_OFF);
    g_uartQuiescingForReboot = true;
    if (g_taskHandleUart != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

bool icmSpawnStaticUiRenderTask(const char* taskName) {
    g_taskHandleUi = xTaskCreateStaticPinnedToCore(
        taskUiRender,
        (taskName && taskName[0]) ? taskName : "Task_UiRender",
        kUiRenderStackDepth,
        nullptr,
        12,
        s_uiRenderStack,
        &s_uiRenderTcb,
        1);
    return g_taskHandleUi != nullptr;
}

void setup() {
    // Capture esp_reset_reason() + RTC_NOINIT flash flight breadcrumb BEFORE sanitizing RTC_NOINIT!
    flashFlightCaptureBootReset();

    // VERY FIRST STEP: Disarm & zero RTC_NOINIT_ATTR + NVS boot handoff on any cold power-on,
    // brownout, panic, or watchdog reset (anything != ESP_RST_SW) before reading it!
    icmHandoffColdBootSanitize();

    // Cancel any bootloader OTA rollback immediately so dual-partition switches (ota_0 <-> ota_1)
    // and standalone soft-reboots remain permanently valid across power cycles.
    esp_ota_mark_app_valid_cancel_rollback();
#if defined(CONFIG_SPIRAM_USE_MALLOC)
    heap_caps_malloc_extmem_enable(2048);
#endif

    Serial.setRxBufferSize(16384);
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif
    // Snapshot the previous boot's BLE breadcrumb (RTC_NOINIT) + hook esp_restart(), then make
    // the reset cause visible on Serial before anything else can reset us again.
    gunkdongBleClientBootDiagCapture();
    gdPrintBootResetReport();

    // Initialize handheld board HAL (I2C0 first -> AXP2101 5V batteryless USB init -> TCA9554 ->
    // un-mirrored LCD with backlight held dark at 0 -> multi-touch -> 4-bit MicroSD).
    initSharedState();
    errorLogInit();
    boardHalInit();
    flashFlightProcessBootReport();

    const uint8_t standaloneTarget = icmHandoffConsumeStandaloneTarget();
    if (standaloneTarget != ICM_BOOT_NORMAL) {
        const bool isGameOnly =
            (standaloneTarget == ICM_BOOT_GAME_CUBEBOY) ||
            (standaloneTarget == ICM_BOOT_GAME_DOOM) ||
            (standaloneTarget == ICM_BOOT_GAME_OPENLARA) ||
            (standaloneTarget == ICM_BOOT_GAME_MICROTHEFT) ||
            (standaloneTarget == ICM_BOOT_WIS) ||
            (standaloneTarget == ICM_BOOT_USB_MSC) ||
            (standaloneTarget == ICM_BOOT_WIFI_SD) ||
            (standaloneTarget == ICM_BOOT_SEC_USB) ||
            (standaloneTarget == ICM_BOOT_SETUP_EMU_USB) ||
            (standaloneTarget == ICM_BOOT_SETUP_EMU_WIFI);
        if (!isGameOnly) {
            g_dongle.begin();
            g_c6Port.begin();
            g_router.init(ICM_NODE_S3_MASTER, &g_c6Port, nullptr);
            (void)audioEngineInit();
        }
        icmClockSeedEarlyBoot();

        const bool isSaabDiagRole =
            (standaloneTarget == ICM_BOOT_SAAB_DIAG) ||
            (standaloneTarget == ICM_BOOT_MARRIAGE) ||
            (standaloneTarget == ICM_BOOT_KEYS)
            ;
        if (isSaabDiagRole) {
            SaabDiagLaunchRole role = SAAB_ROLE_DIAG;
            if (standaloneTarget == ICM_BOOT_MARRIAGE) role = SAAB_ROLE_MARRIAGE;
            else if (standaloneTarget == ICM_BOOT_KEYS) role = SAAB_ROLE_KEYS;
            saabDiagStandaloneRun(&g_c6Port, &g_router, role);
        }
        if (standaloneTarget == ICM_BOOT_USB_MSC) {
            sdCardUsbMscStandaloneRun();
        }
        if (standaloneTarget == ICM_BOOT_WIFI_SD) {
            sdCardWifiHostStandaloneRun();
        }
        if (standaloneTarget == ICM_BOOT_SEC_USB) {
            secUsbProvisionStandaloneRun();
        }
        if (standaloneTarget == ICM_BOOT_SETUP_EMU_USB) {
            setupEmuUsbStandaloneRun();
        }
        if (standaloneTarget == ICM_BOOT_SETUP_EMU_WIFI) {
            setupEmuWifiStandaloneRun();
        }
        if (standaloneTarget == ICM_BOOT_LED_ENABLE) {
            ledEnableStandaloneRun(&g_c6Port, &g_router);
        }
        if (standaloneTarget == ICM_BOOT_TCM_MOD) {
            tcmModStandaloneRun(&g_c6Port, &g_router);
        }
        standaloneDispatch(standaloneTarget, &g_c6Port, &g_router);
    }

    // Start GunkDong USB-C Host & transport shim
    g_dongle.begin();
    g_c6Port.begin();
    g_router.init(ICM_NODE_S3_MASTER, &g_c6Port, nullptr);

    // Initialize ES8311 + NS4150B non-blocking synthesizer (serves Matte UI, Wizards & Gunk68K/CANdi)
    (void)audioEngineInit();

    if (consumeTech2BootFlag()) {
        icmHandoffPreserveForTech2Boot();
        icmClockSeedEarlyBoot();
        g_inTech2Mode = true;
        g_displayHw.init();
        g_displayHw.configureRevealVisual(icmHandoffTransitionStyle(),
                                          max<uint8_t>(35U, icmHandoffTargetPwm(200U)),
                                          icmHandoffAccentRgb());
        tech2ModeSetup(&g_c6Port, &g_router);
        return;
    }

    // Normal main shell only: reserve Task_BleWorker (Core 0, prio 5) for paired-only passive BLE.
    // boot_handoff standalone apps, Tech 2, Games and USB MSC returned above and never start BLE.
    gunkdongBleClientEarlyHeapReserve();
    bool     handoffWasCarAwake = false;
    uint8_t  handoffPowerMode   = ICM_PWR_SLEEP_OFF;
    uint16_t handoffMenuScr     = 0U;
    int16_t  handoffMenuScroll  = 0;
    int16_t  handoffMenuSel     = 0;
    bool     handoffMenuValid   = false;
    const bool softReturn = icmHandoffConsumeReturn(handoffWasCarAwake, handoffPowerMode,
                                                    &handoffMenuScr, &handoffMenuScroll,
                                                    &handoffMenuSel, &handoffMenuValid);
    icmClockSeedEarlyBoot();

    initErrorSystem();
    initDtcStore();
    initPsramRings();
    initSdLogger();
    if (softReturn && boardHalEnsureSd()) {
        if (SD_MMC.exists("/READY.TXT") || SD_MMC.exists("/VAULT.BIN") || SD_MMC.exists("/DLLSEC.DLL")) {
            char nvsSummary[96] = "";
            if (secVaultBuildNvsFromSd(nvsSummary, sizeof(nvsSummary))) {
                Serial.printf("[SetUpEmu] Auto-imported SD artifacts -> sec_nvs: %s\n", nvsSummary);
                if (SD_MMC.exists("/READY.TXT")) SD_MMC.remove("/READY.TXT");
            }
        }
    }
    sasLoadRuntimeVehicleCfg(g_vehicleCfg, true);
    strncpy(g_core0Snap.vin, g_vehicleCfg.vin, 17);
    g_core0Snap.vin[17] = '\0';
    g_core0Snap.tempUnitF = icmLoadGlobalTempUnitF();
    if (softReturn) {
        g_core0WasCarAwake    = handoffWasCarAwake;
        g_core0Snap.powerMode = handoffPowerMode;
    }

    const bool dispOk = g_displayHw.init();
    if (!dispOk) {
        Serial.printf("[UI_ERR] DisplayHw::init failed (heapInt=%lu)\n",
                      static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    }
    if (boardHalSdMounted()) {
        (void)sdAutoOrganizeOnBoot(dispOk);
    }
    g_displayHw.setAutoRevealOnFirstFrame(false);
    g_displayHw.configureRevealVisual(icmHandoffTransitionStyle(),
                                      max<uint8_t>(35U, icmHandoffTargetPwm(200U)),
                                      icmHandoffAccentRgb());
    const bool sleepingCarSoftReturn = false; // Handheld never boots asleep unless explicitly requested
    icm2UiSetBootAsleep(sleepingCarSoftReturn);

    initTouchNav();
    initIcm2Ui();
    if (!softReturn && powerlossCheckBootRecovery(950UL)) {
        icm2UiEnterPowerlossRecovery();
    } else if (softReturn && handoffMenuValid) {
        icm2UiRestoreReturnMenu(handoffMenuScr, handoffMenuScroll, handoffMenuSel);
    }
    initUsbSlcanCli(&g_router);

    loadTripStateNvs(g_core0Snap);
    writeSnapshot(g_core0Snap);

    xTaskCreatePinnedToCore(taskUartRxTx,    "Task_UartRxTx",   10240, nullptr, 22, &g_taskHandleUart,  0);
    xTaskCreatePinnedToCore(taskUsbSlcanCli, "Task_UsbSlcanCli",16384, nullptr, 14, &g_taskHandleUsb,   0);
    xTaskCreatePinnedToCore(taskSdLogger,    "Task_SdLogger",   10240, nullptr,  8, &g_taskHandleSd,    0);

    const BaseType_t okTouch = xTaskCreatePinnedToCore(taskInputTouch, "Task_InputTouch", 8192, nullptr, 16, &g_taskHandleTouch, 1);
    const BaseType_t okUi    = icmSpawnStaticUiRenderTask("Task_UiRender") ? pdPASS : errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    if (okTouch != pdPASS || okUi != pdPASS || !g_displayHw.spriteReady()) {
        g_displayHw.cancelReveal();
        g_displayHw.setBacklight(220U);
    }

    // Silent Core-0 BLE client (paired-only passive auto-connect; idle until "Connect Dongle")
    gunkdongBleClientStartShell();

    Serial.printf("[GunkDiag] Ready on %s (Touch=%d UI=%d freeInt=%lu freePsram=%lu)\n", boardHalName(), (int)(okTouch == pdPASS), (int)(okUi == pdPASS), (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

void loop() {
    gdServiceBootResetReport();
    if (g_inTech2Mode) {
        tech2ModeLoop();
        return;
    }
    // Note: backupStoreEnsureSpiffs() is mounted lazily on demand by backup_store.cpp so 4.45 s of
    // 3.3 MB SPIFFS flash page scanning never stalls esp_hosted SDIO BLE CONNECT_IND or 2M PHY switch.
    vTaskDelay(pdMS_TO_TICKS(250));
}

void gdEnqueueHandheldDashBtn(uint8_t btnId, uint8_t act, uint16_t pulseMs, uint8_t brt) {
    if (!s_gdCarCtrlQ) s_gdCarCtrlQ = xQueueCreate(12, sizeof(GdDashBtnEvt));
    if (!s_gdCarCtrlQ) return;
    GdDashBtnEvt ev{ 1U, btnId, act, brt, 0U, pulseMs };
    (void)xQueueSend(s_gdCarCtrlQ, &ev, 0);
}

void gdEnqueueHandheldCustom310(uint8_t unitCfg, uint8_t lockMask, uint8_t acMode, uint8_t tempUnitF) {
    if (!s_gdCarCtrlQ) s_gdCarCtrlQ = xQueueCreate(12, sizeof(GdDashBtnEvt));
    if (!s_gdCarCtrlQ) return;
    GdDashBtnEvt ev{ 2U, unitCfg, lockMask, acMode, tempUnitF, 0U };
    (void)xQueueSend(s_gdCarCtrlQ, &ev, 0);
}

extern "C" uint32_t gdGetMinTaskStackHwmBytes() {
    const TaskHandle_t handles[] = {
        g_taskHandleUi,
        g_taskHandleTouch,
        g_taskHandleUart,
        g_taskHandleUsb,
        g_taskHandleSd
    };
    uint32_t minB = 0xFFFFFFFFUL;
    for (TaskHandle_t h : handles) {
        if (h == nullptr) continue;
        const uint32_t b = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(h)) * sizeof(StackType_t);
        if (b < minB) minB = b;
    }
    return (minB == 0xFFFFFFFFUL) ? 0UL : minB;
}
