/*
 * GunkDiag(TM) v2.4.6 - 1-Pass Zero-DTC Gunk Modules, Staged Extra Factory Gunk,
 *                       5-ISK Multi-Car Ignition Key Pairing & SDM 0x250 Airbag
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "gunk_v245_handheld.h"

#include "backup_store.h"
#include "board_hal.h"
#include "cim_12842079_gunk_patches.h"
#include "flash_flight_recorder.h"
#include "garage_auto_cache.h"
#include "gunk_boot_crc_guard.h"
#include "gunk_fw_patches.h"
#include "gunk_virtual_tis.h"
#include "gunkdong_blkx_host.h"
#include "gunkdong_usb_host.h"
#include "icm2_ui.h"
#include "isk_vault_store.h"
#include "saab_diag/cim_93lc66_codec.h"
#include "sas_card_helper.h"
#include "sd_compat.h"
#include "sec_vault.h"
#include "user_config.h"

void icm2UiPostNonFaultToast(const char* msg);

#include <esp_heap_caps.h>
#include <esp_timer.h>
extern "C" {
#include <lgfx/utility/lgfx_miniz.h>
}

#include <ctype.h>
#include <cstring>
#include <strings.h>
#include <vector>

namespace {

using namespace gd_studio;

static constexpr uint32_t kColAmberSwatch = 0xF2A900UL;
static constexpr uint32_t kColGreenSwatch = 0x30FF70UL;

enum CimMautoUiMode : uint8_t {
    CIM_MAUTO_UI_OFF          = 0U,
    CIM_MAUTO_UI_ACTIVE_MGATE = 1U,
    CIM_MAUTO_UI_FULLTIME     = 2U
};

struct CimExtraOpts {
    bool    sclDelete    = true; // Default ON when Gunked (1st-insert unlock, safe to unplug 6-pin SCL)
    uint8_t mautoMode    = CIM_MAUTO_UI_OFF;
    uint8_t upBtn        = CIM_WBTN_SEEK_UP;
    uint8_t dnBtn        = CIM_WBTN_SEEK_DN;
    uint8_t tcmTrigger   = CIM_TCM_BTN_OFF;
    bool    tcmChime     = true;
    bool    comfortOn    = true;
    uint8_t comfortFlash = 3U;   // 3, 4, or 5
    bool    noIcm        = false;

    bool operator==(const CimExtraOpts& o) const {
        return sclDelete == o.sclDelete &&
               mautoMode == o.mautoMode &&
               upBtn == o.upBtn &&
               dnBtn == o.dnBtn &&
               tcmTrigger == o.tcmTrigger &&
               tcmChime == o.tcmChime &&
               comfortOn == o.comfortOn &&
               comfortFlash == o.comfortFlash &&
               noIcm == o.noIcm;
    }
    bool operator!=(const CimExtraOpts& o) const { return !(*this == o); }
};

struct UecExtraOpts {
    uint8_t cornerMode   = 1U; // 0=OFF, 1=Steering + Blinker (<28 mph), 2=Blinker Only (<28 mph)
    uint8_t bulbMode     = GUNK_BULB_HALOGEN_STOCK; // 0=Stock Halogen, 1=Smart LED (Cold OFF + ~75mA ON), 2=Full LED (All Checks OFF)
    uint8_t nightVoltIdx = 1U; // 0=12.2V, 1=12.6V, 2=13.0V, 3=13.4V
    uint8_t drlVoltIdx   = 3U; // 0=9.5V, 1=10.5V, 2=11.5V, 3=12.6V, 4=100% DC Lock (Xenon/LED)

    bool operator==(const UecExtraOpts& o) const {
        return cornerMode == o.cornerMode && bulbMode == o.bulbMode &&
               nightVoltIdx == o.nightVoltIdx && drlVoltIdx == o.drlVoltIdx;
    }
    bool operator!=(const UecExtraOpts& o) const { return !(*this == o); }
};

struct RecExtraOpts {
    bool    chmsl3xTap   = true; // 3x CHMSL Tap Pulse (OFF / ON)
    bool    panicStrobe  = true; // Emergency Panic-Brake Strobe (OFF / ON)
    uint8_t bulbMode     = GUNK_BULB_HALOGEN_STOCK; // 0=Stock Halogen, 1=Smart LED, 2=Full LED
    uint8_t rearVoltIdx  = 1U;   // 0=12.2V, 1=12.6V, 2=13.0V, 3=13.4V

    bool operator==(const RecExtraOpts& o) const {
        return chmsl3xTap == o.chmsl3xTap && panicStrobe == o.panicStrobe &&
               bulbMode == o.bulbMode && rearVoltIdx == o.rearVoltIdx;
    }
    bool operator!=(const RecExtraOpts& o) const { return !(*this == o); }
};

struct BcmExtraOpts {
    bool    speedAutoLock = true;  // Auto Speed-Lock (>12 km/h)
    bool    euFobWindows  = true;  // Fob Comfort Windows (Hold Lock)
    bool    doorAntiPinch = true;  // 4-Door Anti-Pinch Calibration
    uint8_t drlMode       = 0U;    // 0=US Low-Beam, 1=Euro Fog DRL, 2=DRL OFF
    bool    pin8TwiceLock = false; // Pin-8 TWICE Auto Speed-Lock (>4 km/h)
    uint8_t pin8DiceMode  = 0U;    // 0=Silent Flash, 1=1x Chirp, 2=Chirp + Heated Seats

    bool eq9440(const BcmExtraOpts& o) const {
        return speedAutoLock == o.speedAutoLock && euFobWindows == o.euFobWindows &&
               doorAntiPinch == o.doorAntiPinch && drlMode == o.drlMode;
    }
    bool eqOgPin8(const BcmExtraOpts& o) const {
        return pin8TwiceLock == o.pin8TwiceLock && pin8DiceMode == o.pin8DiceMode;
    }
    bool operator==(const BcmExtraOpts& o) const {
        return eq9440(o) && eqOgPin8(o);
    }
    bool operator!=(const BcmExtraOpts& o) const { return !(*this == o); }
};

enum IgnKeyProbeKind : uint8_t {
    IGN_KEY_NONE         = 0U,
    IGN_KEY_NO_TRANSP    = 1U,
    IGN_KEY_VIRGIN       = 2U,
    IGN_KEY_NATIVE_CAR   = 3U,
    IGN_KEY_GUNK_5ISK    = 4U,
    IGN_KEY_FOREIGN_SAAB = 5U
};

struct GunkV245State {
    volatile bool busy       = false;
    volatile bool flashWriteActive = false;
    bool          benchMode  = false;
    int           activeSub  = 0; // 0=CIM, 1=UEC, 2=REC, 3=ACC, 4=BCM & Doors
    bool          probed[4]  = {false, false, false, false}; // 0=CIM, 1=REC, 2=UEC, 3=ACC
    bool          online[4]  = {false, false, false, false};
    bool          gunked[4]  = {false, false, false, false};
    char          oemSw[4][18] = {"12842079AA", "12772126AE", "12783250BE", "12758248CA"};
    char          status[64] = "Ready - connect GunkDong USB-C or BLE";
    bool          tenderConfirmed = false;

    // Staged vs Baseline Extra Factory Gunk state (ZERO auto-writes on row tap!)
    CimExtraOpts    cimBase{}, cimStaged{};
    UecExtraOpts    uecBase{}, uecStaged{};
    RecExtraOpts    recBase{}, recStaged{};
    Acc2StageConfig accBase{}, accStaged{};
    BcmExtraOpts    bcmBase{}, bcmStaged{};
    uint8_t         bcmPlatMode  = 0U; // 0=Auto (03-11 9440 default), 1=03-11 9-3 (9440), 2=98-02 OG9-3 / 98-10 OG9-5 Pin-8
    bool            cimSyncedOnce = false;
    bool          detectForDown = false; // alternates or tracks last tapped shifter picker

    // CIM & Keys: 93LC66A Key Slot Viewer + 5-ISK Multi-Car Pairing state
    bool          viewerLoaded     = false;
    char          viewerVin[18]    = "UNKNOWN";
    char          viewerBakName[44]= "";
    uint8_t       viewerNativeCnt  = 0U;
    uint8_t       viewerNativeIds[5][4]{};
    bool          viewerVaultSaved = false;
    size_t        vaultCount       = 0U;
    IskVaultEntry vaultEntries[24]{};

    // 5-ISK Secondary Slots (#2..#5 -> indices 0..3; Key #1 is PERMANENTLY PROTECTED)
    bool            slots5IskRead  = false;
    Cim5IskSlot     base5Isk[4]{};
    Cim5IskSlot     staged5Isk[4]{};
    uint8_t         targetSlot2To5 = 2U; // 2..5
    int             iskSourceIdx   = 0;  // 0..(vaultCount-1) = known_isks.json donor, vaultCount = Manual 6B ISK
    uint8_t         manualIsk6[6]  = {0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U};

    // Live [Read Key in Ignition] result
    IgnKeyProbeKind probeKind      = IGN_KEY_NONE;
    uint8_t         probeIde[4]    = {};
    uint8_t         probeSlotNum   = 0U;
    int             probeVaultMatch= -1;
    char            probeSummary[44] = "Insert key in ISM & tap Read";

    // Unplugged-SCL Status & Old Fault Clear
    char            sclClearStatus[40] = "READY ($14 / $A4)";

    // SDM 0x250 Airbag Squib Ohms & Non-Crash SRS Light State
    bool          sdmScanned = false;
    bool          sdmOnline  = false;
    uint16_t      sdmTxId    = 0x250U;
    char          sdmSwPn[18]= "--";
    bool          sdmCrashB0051 = false;
    uint8_t       sdmDtcCount   = 0;
    uint16_t      sdmDtcs[8]    = {};
    uint8_t       sdmDtcSym[8]  = {};
    float         sdmOhms[10]   = {};
    bool          sdmOhmValid[10] = {};
} s_v25;

bool s_inited5IskDefaults = false;

void ensure5IskDefaults() {
    if (s_inited5IskDefaults) return;
    initEmptyCim5IskSlots(s_v25.base5Isk);
    initEmptyCim5IskSlots(s_v25.staged5Isk);
    s_inited5IskDefaults = true;
}

static constexpr const char* kModShort[4] = {"03_CIM", "05_REC", "04_UEC", "16_ACC"};
static constexpr const char* kBulbNames[3] = {"Stock Halogen", "Smart LED ~75mA", "Full LED"};
static constexpr const char* kUecCornerNames[3] = {"OFF", "Steer + Blinker", "Blinker Only"};
static constexpr const char* kNightVoltNames[4] = {"12.2 V", "12.6 V", "13.0 V", "13.4 V"};
static constexpr const char* kDrlVoltNames[5]   = {"9.5 V", "10.5 V", "11.5 V", "12.6 V", "100% DC Lock"};
static constexpr const char* kDrlModeNames[3]   = {"US Low-Beam", "Euro Fog DRL", "DRL OFF"};
static constexpr const char* kPin8DiceNames[3]  = {"Silent Flash", "1x Chirp", "Chirp+Seats"};
// openDDM / openPDM / openRDM verified 9440 I-Bus door module diagnostic IDs (0x24D is SRM Sunroof!)
static constexpr uint16_t    k9440DoorTxs[4]    = {0x243U, 0x248U, 0x24AU, 0x24BU};

static constexpr const char* kAccFanLabels[10] = {
    "OFF 0%", "15%", "30%", "45%", "60%", "75%", "80%", "100%", "Auto", "Keep"
};
static constexpr const char* kAccAirflowLabels[7] = {
    "Keep", "Defrost", "Def+Floor", "Floor", "Vent+Floor", "Vents", "Auto"
};
static constexpr const char* kAccAcLabels[3]     = {"OFF/ECON", "ON", "Keep"};
static constexpr const char* kAccRecircLabels[3] = {"Fresh", "Recirc", "Keep"};
static constexpr const char* kAccRdefLabels[3]   = {"OFF", "ON", "Keep"};
static constexpr const char* kAccSeat1Labels[4]  = {"OFF", "1 Bar", "2 Bars", "3 Bars"};
static constexpr const char* kAccWinLabels[5]    = {"OFF", "10% Crack", "25% Vent", "50% Half", "100% Full"};

bool isHandheldTempUnitFahrenheit() {
    static uint32_t s_lastPollMs = 0U;
    static bool     s_cachedUseF = (UI_USE_FAHRENHEIT != 0);
    static bool     s_checkedCfg = false;
    static bool     s_cfgFallbackUseF = (UI_USE_FAHRENHEIT != 0);

    const uint32_t now = millis();
    if (s_lastPollMs != 0U && (now - s_lastPollMs) < 350UL) {
        return s_cachedUseF;
    }
    s_lastPollMs = now | 1UL;
    bool hasPref = false;
    const bool prefF = icmLoadGlobalTempUnitF(&hasPref);
    if (hasPref) {
        s_cachedUseF = prefF;
        return s_cachedUseF;
    }
    if (!s_checkedCfg) {
        s_checkedCfg = true;
        RuntimeVehicleCfg rcfg{};
        sasLoadRuntimeVehicleCfg(rcfg, false);
        s_cfgFallbackUseF = rcfg.useFahrenheit;
    }
    s_cachedUseF = s_cfgFallbackUseF;
    return s_cachedUseF;
}

bool isVinOgPin8(const char* v) {
    if (!v || strlen(v) < 4U) return false;
    return (strncmp(v, "YS3D", 4U) == 0) || (strncmp(v, "YS3E", 4U) == 0);
}

bool isVin9440(const char* v) {
    if (!v || strlen(v) < 4U) return false;
    return (strncmp(v, "YS3F", 4U) == 0);
}

// Auto-detects 03-11 9-3 (9440) vs 98-02 OG 9-3 / 98-10 OG 9-5 (Pin-8 TWICE/DICE).
// Defaults to 2003-2011 9-3 (9440) whenever YS3F or GMLAN CIM/BCM is detected or offline with no OG car active.
bool isHandheldEffectiveOgPin8() {
    if (s_v25.bcmPlatMode == 1U) return false; // Forced 03-11 9-3 (9440)
    if (s_v25.bcmPlatMode == 2U) return true;  // Forced 98-02 OG 9-3 / 98-10 OG 9-5 Pin-8

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool linkLive = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    if ((ls.hbFlags & GD_HB_FLG_SAAB_9440_VERIFIED) != 0U) return false;
    if (isVin9440(ls.snoopedVin)) return false;
    if (linkLive && isVinOgPin8(ls.snoopedVin)) return true;

    for (int i = 0; i < 4; ++i) {
        if (s_v25.online[i] || s_v25.gunked[i]) return false; // GMLAN 9440 CIM/REC/UEC/ACC detected
    }
    if (s_v25.viewerLoaded) {
        if (isVin9440(s_v25.viewerVin)) return false;
        if (isVinOgPin8(s_v25.viewerVin)) return true;
    }
    if (linkLive && (ls.klineActive && !ls.ibusOnline)) {
        HandheldGarageEntry ge{};
        if (handheldGarageLoadLastVehicle(ge)) {
            if ((ge.platform & (WIZ_PLAT_9400 | WIZ_PLAT_9600)) != 0U || isVinOgPin8(ge.vin)) {
                return true;
            }
        }
    }
    return false; // Default: 2003-2011 9-3 (9440)
}
static constexpr const char* kTcmTriggerNames[4] = {
    "OFF",
    "Front Fog 2x = Sport",
    "Fog 2x=Sport, 3x=Winter",
    "Cruise Toggle"
};
static constexpr const char* kMautoModeNames[3] = {
    "OFF",
    "Active in M-Gate",
    "Full-Time No-Radio"
};

// Exact 11 Plain-English Steering-Wheel Button choices requested for Handheld MAUTO Pickers
static constexpr uint8_t kHandheldWheelBtnOrder[11] = {
    CIM_WBTN_OFF,
    CIM_WBTN_SEEK_UP,
    CIM_WBTN_SEEK_DN,
    CIM_WBTN_VOL_UP,
    CIM_WBTN_VOL_DN,
    CIM_WBTN_VOICE,
    CIM_WBTN_PHONE,
    CIM_WBTN_NXT,
    CIM_WBTN_SRC,
    CIM_WBTN_SID_UP,
    CIM_WBTN_SID_DN
};

static constexpr const char* kSquibLabels[10] = {
    "Driver Frontal Stg1",
    "Driver Frontal Stg2",
    "Pass Frontal Stg1",
    "Pass Frontal Stg2",
    "Driver Seat Thorax",
    "Pass Seat Thorax",
    "Left Roof Curtain",
    "Right Roof Curtain",
    "Driver Pretensioner",
    "Pass Pretensioner"
};

static inline void putBe32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    dst[3] = static_cast<uint8_t>(v & 0xFFU);
}

void setStatusMsg(const char* msg) {
    strncpy(s_v25.status, msg ? msg : "", sizeof(s_v25.status) - 1U);
    s_v25.status[sizeof(s_v25.status) - 1U] = '\0';
    icm2UiMarkAllDirty();
}

void toastMsg(const char* msg) {
    if (msg && msg[0]) { strncpy(s_v25.status, msg, sizeof(s_v25.status) - 1U); s_v25.status[sizeof(s_v25.status) - 1U] = '\0'; }
    setStatusMsg(msg);
    icm2UiPostNonFaultToast(msg);
    icm2UiMarkAllDirty();
}

// Unified ISO-TP transceive: routes over C6-local BLKX single-RPC when paired over BLE,
// or hardware ISO-TP over wired USB-C, recording flight-recorder SID/NRC telemetry.
bool handheldIsotpTransceive(uint8_t bus, uint16_t txId, uint16_t rxId,
                             const uint8_t* txPdu, uint16_t txLen,
                             uint8_t* rxPdu, uint16_t rxCap, uint16_t& outRxLen,
                             uint32_t timeoutMs, uint8_t* outNrc = nullptr) {
    outRxLen = 0U;
    if (outNrc) *outNrc = 0U;
    if (!txPdu || txLen == 0U) return false;

    const uint8_t reqSid = txPdu[0];
    uint8_t nrc = 0U;
    flashFlightNoteCan(bus, txId, reqSid, 0U);

    if (g_dongle.isBleLinkActive() && gdBlkxBufferedBleActive()) {
        GdBlkxIsoParams ip{};
        ip.bus      = bus;
        ip.txId     = txId;
        ip.rxId     = rxId;
        ip.funcId   = 0x101U;
        ip.p2Ms     = static_cast<uint16_t>((timeoutMs > 60000UL) ? 60000UL : ((timeoutMs < 250UL) ? 250UL : timeoutMs));
        ip.p2StarMs = (timeoutMs > 5000UL) ? timeoutMs : 5000UL;
        ip.flags    = GD_BLKX_RQF_ANY_SID;
        GdBlkxIsoResult r{};
        const bool ok = gdBlkxIsotpRequest(ip, txPdu, txLen, rxPdu, rxCap, r);
        nrc = r.nrc;
        if (ok && r.status == GD_BLKX_OK) {
            outRxLen = r.respLen;
            flashFlightNoteCan(bus, txId, reqSid, 0U);
            return true;
        }
        if (r.status == GD_BLKX_ERR_NRC && rxPdu && rxCap >= 3U) {
            rxPdu[0] = 0x7FU;
            rxPdu[1] = reqSid;
            rxPdu[2] = r.nrc;
            outRxLen = 3U;
        }
        if (outNrc) *outNrc = nrc;
        flashFlightNoteCan(bus, txId, reqSid, nrc);
        return false;
    }

    const bool ok = g_dongle.transceiveHwIsotp(bus, txId, rxId, txPdu, txLen,
                                               rxPdu, rxCap, outRxLen, timeoutMs, true, &nrc);
    if (!ok && nrc != 0U && outRxLen == 0U && rxPdu && rxCap >= 3U) {
        rxPdu[0] = 0x7FU;
        rxPdu[1] = reqSid;
        rxPdu[2] = nrc;
        outRxLen = 3U;
    }
    if (outNrc) *outNrc = nrc;
    flashFlightNoteCan(bus, txId, reqSid, nrc);
    return ok;
}

bool unlockModule27Handheld(uint8_t bus, uint16_t txId, uint16_t rxId, uint16_t fallbackAlgo,
                            bool keepaliveCommDisabled = false) {
    char vErr[64] = {};
    (void)secVaultEnsureLoaded(vErr, sizeof(vErr));

    uint16_t algo = secVaultLookupChannelAlgo(txId, rxId, 0x01U);
    if (bus == GD_BUS_PBUS_500K && fallbackAlgo != 0U && (txId == 0x245U || algo >= 0xFF00U)) {
        // Disambiguate P-Bus 03_CIM (0x245 -> 0x0365) & ESP (0x243) from I-Bus ACC/DDM (0xFF00/0xFF01)
        algo = fallbackAlgo;
    }
    if (algo == 0U) algo = fallbackAlgo;

    // Deterministic cold-boot self-test whenever 0x0365 (03_CIM) is requested:
    // NEVER silently fall back to +0x4444 or 0x0000!
    if ((algo == 0x0365U || (bus == GD_BUS_PBUS_500K && txId == 0x245U)) &&
        !secVaultSelfTest0365(vErr, sizeof(vErr))) {
        toastMsg("SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
        return false;
    }

    // NOTE: NEVER send UDS/KWP 0x10 0x02 (DiagnosticSessionControl) on GMLAN modules
    // (unsupported on GMW3110 and illegal when 03_CIM is in bootblock mode after $A5 03!).
    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t reqSeed[2] = {0x27U, 0x01U};
    bool gotSeed = false;

    for (uint8_t r37 = 0U; r37 < 4U; ++r37) {
        rxLen = 0U;
        uint8_t nrc = 0U;
        if (handheldIsotpTransceive(bus, txId, rxId, reqSeed, 2U, rx, sizeof(rx), rxLen, 900U, &nrc) &&
            rxLen >= 4U && rx[0] == 0x67U && rx[1] == 0x01U) {
            gotSeed = true;
            break;
        }
        const uint8_t effNrc = (rxLen >= 3U && rx[0] == 0x7FU && rx[1] == 0x27U) ? rx[2] : nrc;
        if (effNrc == 0x37U && r37 < 3U) {
            // NRC 0x37 (requiredTimeDelayNotExpired): hold ignition ON + 2.0 s keepalive for 10.5 s
            setStatusMsg("SEC DELAY (0x37) - HOLDING IGN ON 10.5S...");
            flashFlightStep("SEC_DELAY_0x37", 0U, "holding_ign_10s5");
            const uint32_t tHold0 = millis();
            uint32_t lastTpMs = tHold0;
            while ((millis() - tHold0) < 10500UL) {
                if (keepaliveCommDisabled && (millis() - lastTpMs) >= 2000UL) {
                    const uint8_t phys3E[8] = {0x01U, 0x3EU, 0, 0, 0, 0, 0, 0};
                    (void)g_dongle.sendRawCan(bus, txId, phys3E, 8U, false);
                    lastTpMs = millis();
                }
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            continue;
        }
        if (effNrc == 0x21U && r37 < 3U) {
            vTaskDelay(pdMS_TO_TICKS(1200));
            continue;
        }
        break;
    }
    if (!gotSeed) {
        return false;
    }

    const uint16_t seed = (static_cast<uint16_t>(rx[2]) << 8U) | rx[3];
    if (seed == 0x0000U) return true; // Already unlocked

    uint16_t key = 0U;
    bool keyOk = secVaultCalcSeedKey(seed, algo, key, vErr, sizeof(vErr));
    if (!keyOk && fallbackAlgo != 0U && algo != fallbackAlgo) {
        keyOk = secVaultCalcSeedKey(seed, fallbackAlgo, key, vErr, sizeof(vErr));
    }
    // CRITICAL ANTI-LOCKOUT GUARD: NEVER transmit $27 02 00 00 when vault is unloaded or key fails!
    if (!keyOk || key == 0x0000U) {
        toastMsg("SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
        return false;
    }

    const uint8_t reqKey[4] = {
        0x27U, 0x02U,
        static_cast<uint8_t>(key >> 8U),
        static_cast<uint8_t>(key & 0xFFU)
    };
    uint8_t keyNrc = 0U;
    const bool unlocked = handheldIsotpTransceive(bus, txId, rxId, reqKey, 4U, rx, sizeof(rx), rxLen, 900U, &keyNrc) &&
                          rxLen >= 2U && rx[0] == 0x67U && rx[1] == 0x02U;
    return unlocked;
}

bool blkxSeedKeyRelayCb(uint16_t algo, uint8_t level, const uint8_t* seed, uint8_t seedLen,
                        uint8_t* keyOut, uint8_t& keyLen, void* /*ctx*/) {
    (void)level;
    keyLen = 0U;
    if (!seed || seedLen < 2U || !keyOut) return false;
    char vErr[64] = {};
    (void)secVaultEnsureLoaded(vErr, sizeof(vErr));
    const uint16_t effAlgo = (algo != 0U) ? algo : 0x0365U;
    if (effAlgo == 0x0365U && !secVaultSelfTest0365(vErr, sizeof(vErr))) {
        return false;
    }
    const uint16_t seed16 = (static_cast<uint16_t>(seed[0]) << 8U) | seed[1];
    if (seed16 == 0x0000U) {
        keyOut[0] = 0x00U;
        keyOut[1] = 0x00U;
        keyLen    = 2U;
        return true;
    }
    uint16_t key16 = 0U;
    if (!secVaultCalcSeedKey(seed16, effAlgo, key16, vErr, sizeof(vErr)) || key16 == 0x0000U) {
        return false;
    }
    keyOut[0] = static_cast<uint8_t>(key16 >> 8U);
    keyOut[1] = static_cast<uint8_t>(key16 & 0xFFU);
    keyLen    = 2U;
    return true;
}

bool readAsciiDid(uint8_t bus, uint16_t txId, uint8_t did, char* outBuf, size_t cap) {
    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t req[2] = {0x1AU, did};
    if (!handheldIsotpTransceive(bus, txId, txId + 0x400U, req, 2U, rx, sizeof(rx), rxLen, 650U) ||
        rxLen < 6U || rx[0] != 0x5AU || rx[1] != did) {
        return false;
    }
    bool allPrintable = true;
    const size_t payLen = rxLen - 2U;
    for (size_t i = 0; i < payLen; ++i) {
        if (rx[2U + i] < 0x20U || rx[2U + i] > 0x7EU) { allPrintable = false; break; }
    }
    if (allPrintable && payLen >= 6U) {
        size_t w = 0;
        for (size_t i = 0; i < payLen && w + 1U < cap; ++i) {
            if (rx[2U + i] != ' ') outBuf[w++] = static_cast<char>(rx[2U + i]);
        }
        outBuf[w] = '\0';
        return w >= 4U;
    }
    if (payLen >= 4U) {
        const uint32_t pn = (static_cast<uint32_t>(rx[2]) << 24) |
                            (static_cast<uint32_t>(rx[3]) << 16) |
                            (static_cast<uint32_t>(rx[4]) << 8)  | rx[5];
        if (pn >= 1000000UL && pn <= 99999999UL) {
            if (payLen >= 6U && rx[6] >= 'A' && rx[6] <= 'Z' && rx[7] >= 'A' && rx[7] <= 'Z') {
                snprintf(outBuf, cap, "%lu%c%c", static_cast<unsigned long>(pn),
                         static_cast<char>(rx[6]), static_cast<char>(rx[7]));
            } else {
                snprintf(outBuf, cap, "%lu", static_cast<unsigned long>(pn));
            }
            return true;
        }
    }
    return false;
}

static uint32_t parseCimPnStemU32Handheld(const char* s) {
    if (!s || !s[0]) return 0UL;
    for (const char* p = s; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            uint64_t v = 0ULL;
            uint8_t d = 0U;
            while (*p >= '0' && *p <= '9') {
                v = v * 10ULL + static_cast<uint64_t>(*p - '0');
                if (v > 0xFFFFFFFFULL) { d = 0U; break; }
                d++;
                p++;
            }
            if (d >= 6U) return static_cast<uint32_t>(v);
            if (!*p) break;
        }
    }
    return 0UL;
}

static bool secIsBlockedFor12842079FlashPn(uint32_t pn) {
    if (pn == 0UL) return false;
    static constexpr uint32_t kBlockedCimPns[] = {
        // 2003-2005 early CIM HW PNs
        12787851UL, 12787852UL, 12802313UL, 12802314UL, 12805568UL, 12805569UL,
        // 2003-2005 early CIM SW PNs
        12786575UL, 12800625UL, 12801147UL, 12800471UL, 12801016UL, 12800185UL,
        12804200UL, 12805154UL, 12805099UL, 12805566UL,
        // 2010+ newer CIM SW PN (block downgrading 12821667BA -> 12842079AA)
        12821667UL
    };
    for (uint32_t b : kBlockedCimPns) {
        if (pn == b) return true;
    }
    return false;
}

static bool secIsCompatibleCim12842079Pn(uint32_t endPnNum, uint32_t swPnNum, uint32_t calPnNum, uint32_t basePnNum) {
    const uint32_t all[4] = { endPnNum, swPnNum, calPnNum, basePnNum };
    for (uint32_t p : all) {
        if (secIsBlockedFor12842079FlashPn(p)) return false;
    }
    if ((calPnNum >= 12840000UL && calPnNum <= 12849999UL && calPnNum != 12842079UL) ||
        (swPnNum >= 12840000UL && swPnNum <= 12849999UL && swPnNum != 12842079UL)) {
        return false;
    }
    static constexpr uint32_t kKnownNg93M16cCimHwPns[] = {
        12842079UL, 12803037UL, 12803038UL, 12760544UL, 12761344UL,
        12771797UL, 12777264UL, 12761345UL, 12756474UL, 12769923UL,
        12771229UL, 12772782UL, 12778246UL, 12780541UL, 12785505UL,
        12802463UL, 12805012UL, 12847563UL, 12789509UL
    };
    for (uint32_t c : all) {
        if (c == 0UL) continue;
        for (uint32_t k : kKnownNg93M16cCimHwPns) {
            if (c == k) return true;
        }
    }
    return false;
}

static bool verifyLiveCim12842079PnGateHandheld() {
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    char pnCB[20]{}, pnC1[20]{}, pnC2[20]{}, pnCC[20]{};
    const bool okCB = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xCBU, pnCB, sizeof(pnCB));
    const bool okC1 = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xC1U, pnC1, sizeof(pnC1));
    const bool okC2 = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xC2U, pnC2, sizeof(pnC2));
    const bool okCC = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xCCU, pnCC, sizeof(pnCC));
    if (!okCB && !okC1 && !okC2 && !okCC) {
        toastMsg("03_CIM NO $1A RESPONSE ON P-BUS 0x245");
        return false;
    }
    const uint32_t nCB = parseCimPnStemU32Handheld(pnCB);
    const uint32_t nC1 = parseCimPnStemU32Handheld(pnC1);
    const uint32_t nC2 = parseCimPnStemU32Handheld(pnC2);
    const uint32_t nCC = parseCimPnStemU32Handheld(pnCC);
    const uint32_t all[4] = { nCB, nC1, nC2, nCC };
    for (uint32_t p : all) {
        if (secIsBlockedFor12842079FlashPn(p)) {
            if (p == 12821667UL) {
                toastMsg("BLOCKED: 2010+ CIM 12821667BA (NO DOWNGRADE)");
            } else {
                toastMsg("BLOCKED: 2003-2005 CIM INCOMPATIBLE W/ 12842079AA");
            }
            return false;
        }
    }
    if (!secIsCompatibleCim12842079Pn(nCB, nC1, nC2, nCC)) {
        toastMsg("ABORTED: UNCONFIRMED CIM PN FOR 12842079AA");
        return false;
    }
    return true;
}

const char* strcasestrLocal(const char* haystack, const char* needle) {
    if (!haystack || !needle) return nullptr;
    const size_t nlen = strlen(needle);
    if (nlen == 0U) return haystack;
    for (const char* p = haystack; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return p;
    }
    return nullptr;
}

bool findChildCaseInsensitiveSd(const char* parentDir, const char* wantLeaf, bool wantDir,
                                char* outFullPath, size_t outCap) {
    if (!parentDir || !wantLeaf || !*wantLeaf || !outFullPath || outCap < 4U) return false;
    fs::File dir = SD_MMC.open(parentDir);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        return false;
    }
    bool found = false;
    for (;;) {
        fs::File ent = dir.openNextFile();
        if (!ent) break;
        const bool isDir = ent.isDirectory();
        const char* rawNm = ent.name();
        const char* leaf  = rawNm ? strrchr(rawNm, '/') : nullptr;
        leaf = leaf ? (leaf + 1) : rawNm;
        if (isDir == wantDir && leaf && strcasecmp(leaf, wantLeaf) == 0) {
            if (strcmp(parentDir, "/") == 0) {
                snprintf(outFullPath, outCap, "/%s", leaf);
            } else {
                snprintf(outFullPath, outCap, "%s/%s", parentDir, leaf);
            }
            found = true;
            ent.close();
            break;
        }
        ent.close();
    }
    dir.close();
    return found;
}

bool resolveSdPathCaseInsensitive(const char* requestedPath, char* outResolved, size_t outCap) {
    if (!requestedPath || !*requestedPath || !outResolved || outCap < 4U) return false;
    outResolved[0] = '\0';
    if (!(boardHalSdMounted() || boardHalReprobeSdNow())) return false;
    if (SD_MMC.exists(requestedPath)) {
        strncpy(outResolved, requestedPath, outCap - 1U);
        outResolved[outCap - 1U] = '\0';
        return true;
    }

    const char* leaf = strrchr(requestedPath, '/');
    leaf = leaf ? (leaf + 1) : requestedPath;
    if (!*leaf) return false;

    // 1. If path points into a non-flasher folder (e.g. /GUNKYstuff/BACKUPS/...), walk its segments case-insensitively
    if (strcasestrLocal(requestedPath, "FLASHER") == nullptr) {
        char curDir[128] = "/";
        char tmp[128] = {};
        strncpy(tmp, (requestedPath[0] == '/') ? (requestedPath + 1) : requestedPath, sizeof(tmp) - 1U);
        char* savePtr = nullptr;
        char* tok = strtok_r(tmp, "/", &savePtr);
        while (tok != nullptr) {
            char* nextTok = strtok_r(nullptr, "/", &savePtr);
            char matched[128] = {};
            if (!findChildCaseInsensitiveSd(curDir, tok, nextTok != nullptr, matched, sizeof(matched))) {
                return false;
            }
            strncpy(curDir, matched, sizeof(curDir) - 1U);
            tok = nextTok;
        }
        strncpy(outResolved, curDir, outCap - 1U);
        outResolved[outCap - 1U] = '\0';
        return true;
    }

    // 2. Case-insensitive search across /GUNKYstuff/FLASHER/ and /FLASHER/
    char gunkyDir[64] = {};
    char flasherDir[96] = {};
    if (findChildCaseInsensitiveSd("/", "GUNKYstuff", true, gunkyDir, sizeof(gunkyDir)) &&
        findChildCaseInsensitiveSd(gunkyDir, "FLASHER", true, flasherDir, sizeof(flasherDir))) {
        if (findChildCaseInsensitiveSd(flasherDir, leaf, false, outResolved, outCap)) {
            return true;
        }
    }
    if (findChildCaseInsensitiveSd("/", "FLASHER", true, flasherDir, sizeof(flasherDir))) {
        if (findChildCaseInsensitiveSd(flasherDir, leaf, false, outResolved, outCap)) {
            return true;
        }
    }
    return false;
}

bool readRawSdFile(const char* path, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    char resolved[160] = {};
    if (!resolveSdPathCaseInsensitive(path, resolved, sizeof(resolved))) return false;
    fs::File f = SD_MMC.open(resolved, FILE_READ);
    if (!f) return false;
    const size_t fsz = f.size();
    if (fsz == 0U || fsz > 1024UL * 1024UL) {
        f.close();
        return false;
    }
    uint8_t* psBuf = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!psBuf) psBuf = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_8BIT));
    if (!psBuf) {
        f.close();
        return false;
    }
    const size_t got = boardHalSdReadChunked(f, psBuf, fsz);
    f.close();
    if (got == fsz) {
        outBytes.assign(psBuf, psBuf + fsz);
    }
    heap_caps_free(psBuf);
    return got == fsz;
}

// Extract matching entry from /GUNKYstuff/FLASHER/<zipName> or /FLASHER/<zipName> into PSRAM using ESP32 miniz
bool extractZipEntryFromSd(const char* zipPath, const char* matchSub, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    char resolved[160] = {};
    if (!resolveSdPathCaseInsensitive(zipPath, resolved, sizeof(resolved))) return false;
    fs::File f = SD_MMC.open(resolved, FILE_READ);
    if (!f) return false;
    const size_t fsz = f.size();
    if (fsz < 30U || fsz > 4UL * 1024UL * 1024UL) { f.close(); return false; }

    uint8_t* rawZip = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rawZip) { f.close(); return false; }
    const size_t got = boardHalSdReadChunked(f, rawZip, fsz);
    f.close();
    if (got != fsz) { heap_caps_free(rawZip); return false; }

    bool found = false;
    size_t pos = 0;
    while (pos + 30U <= fsz) {
        const uint32_t sig = static_cast<uint32_t>(rawZip[pos]) |
                             (static_cast<uint32_t>(rawZip[pos + 1]) << 8) |
                             (static_cast<uint32_t>(rawZip[pos + 2]) << 16) |
                             (static_cast<uint32_t>(rawZip[pos + 3]) << 24);
        if (sig != 0x04034B50UL) break;
        const uint16_t method  = static_cast<uint16_t>(rawZip[pos + 8])  | (static_cast<uint16_t>(rawZip[pos + 9])  << 8);
        const uint32_t compSz  = static_cast<uint32_t>(rawZip[pos + 18]) | (static_cast<uint32_t>(rawZip[pos + 19]) << 8) |
                                 (static_cast<uint32_t>(rawZip[pos + 20]) << 16) | (static_cast<uint32_t>(rawZip[pos + 21]) << 24);
        const uint32_t uncompSz= static_cast<uint32_t>(rawZip[pos + 22]) | (static_cast<uint32_t>(rawZip[pos + 23]) << 8) |
                                 (static_cast<uint32_t>(rawZip[pos + 24]) << 16) | (static_cast<uint32_t>(rawZip[pos + 25]) << 24);
        const uint16_t fnLen   = static_cast<uint16_t>(rawZip[pos + 26]) | (static_cast<uint16_t>(rawZip[pos + 27]) << 8);
        const uint16_t exLen   = static_cast<uint16_t>(rawZip[pos + 28]) | (static_cast<uint16_t>(rawZip[pos + 29]) << 8);
        const size_t dataOff   = pos + 30U + fnLen + exLen;
        if (dataOff + compSz > fsz) break;

        char nameBuf[128]{};
        const size_t copyN = (fnLen < sizeof(nameBuf) - 1U) ? fnLen : (sizeof(nameBuf) - 1U);
        memcpy(nameBuf, &rawZip[pos + 30U], copyN);
        nameBuf[copyN] = '\0';

        if (strcasestrLocal(nameBuf, matchSub) != nullptr && uncompSz > 0U && uncompSz <= 512UL * 1024UL) {
            if (method == 0U && compSz == uncompSz) {
                outBytes.assign(&rawZip[dataOff], &rawZip[dataOff + uncompSz]);
                found = true;
                break;
            } else if (method == 8U) {
                uint8_t* decBuf = static_cast<uint8_t*>(
                    heap_caps_malloc(uncompSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (!decBuf) {
                    decBuf = static_cast<uint8_t*>(heap_caps_malloc(uncompSz, MALLOC_CAP_8BIT));
                }
                if (decBuf) {
                    const size_t dec = lgfx_tinfl_decompress_mem_to_mem(
                        decBuf, uncompSz, &rawZip[dataOff], compSz, 0);
                    if (dec == uncompSz) {
                        outBytes.assign(decBuf, decBuf + uncompSz);
                        found = true;
                    }
                    heap_caps_free(decBuf);
                    if (found) break;
                }
            }
        }
        pos = dataOff + compSz;
    }
    heap_caps_free(rawZip);
    return found;
}

void sendFunctionalPbusSf(uint8_t sid, uint8_t sub = 0U, bool hasSub = false) {
    // GMLAN 0x101 functional Single Frame: byte 0 MUST be 0xFE (all-nodes extended address)!
    const uint8_t fExt[8] = {0xFEU, hasSub ? 0x02U : 0x01U, sid, sub, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, fExt, 8U, false);
}

void sendFunctionalIbusSf(uint8_t sid, uint8_t sub = 0U, bool hasSub = false) {
    const uint8_t fExt[8] = {0xFEU, hasSub ? 0x02U : 0x01U, sid, sub, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, fExt, 8U, false);
}

void restoreNormalComm3x(uint8_t bus, uint16_t physTxId) {
    const uint8_t f20Ext[8] = {0xFEU, 0x01U, 0x20U, 0, 0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        (void)g_dongle.sendRawCan(bus, 0x101UL, f20Ext, 8U, false);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    if (physTxId != 0U) {
        const uint8_t phys20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(bus, physTxId, phys20, 8U, false);
    }
}

struct HandheldStageProgCtx {
    const char* modLabel;
    uint32_t    totalPayloadBytes;
    uint32_t    loaderBytes;
};

void blkxStageProgressCb(uint8_t state, uint8_t step, uint32_t doneBytes,
                         uint32_t totalBytes, bool linkAlive, const char* msg, void* rawCtx) {
    const auto* ctx = static_cast<const HandheldStageProgCtx*>(rawCtx);
    char line[64] = {};
    if (state == GD_BLKX_JS_STAGING) {
        const uint32_t kb  = (totalBytes + 1023UL) / 1024UL;
        const uint32_t pct = (totalBytes > 0U) ? static_cast<uint32_t>((static_cast<uint64_t>(doneBytes) * 100ULL) / totalBytes) : 0U;
        snprintf(line, sizeof(line), "3/6 STAGING %luKB TO C6 %lu%%...",
                 static_cast<unsigned long>(kb), static_cast<unsigned long>(pct));
        setStatusMsg(line);
        flashFlightStep("3/6_STAGE_C6", doneBytes, line);
        return;
    }
    if (!linkAlive) {
        snprintf(line, sizeof(line), "C6 AUTONOMOUS FLASH (%s)...", msg ? msg : "HOLD");
        setStatusMsg(line);
        flashFlightStep("C6_AUTONOMOUS", doneBytes, line);
        return;
    }
    if (msg && strcmp(msg, "sec_delay_0x37_10s5") == 0) {
        setStatusMsg("SEC DELAY (0x37) - HOLDING IGN ON 10.5S...");
        flashFlightStep("4/6_SEC_0x37", doneBytes, "holding_ign_10s5");
        return;
    }
    if (state == GD_BLKX_JS_WAIT_KEY || (doneBytes == 0U && step <= 8U)) {
        setStatusMsg("4/6 BOOT $27 UNLOCK...");
        flashFlightStep("4/6_BOOT_27", 0U, msg);
        return;
    }
    const uint32_t ldrB = ctx ? ctx->loaderBytes : 867UL;
    if (doneBytes <= ldrB) {
        setStatusMsg("5/6 ERASING 0x0D0000...");
        flashFlightStep("5/6_ERASE", doneBytes, msg);
        return;
    }
    const uint32_t appDone = doneBytes - ldrB;
    const uint32_t appTot  = (totalBytes > ldrB) ? (totalBytes - ldrB)
                           : ((ctx && ctx->totalPayloadBytes > ldrB) ? (ctx->totalPayloadBytes - ldrB) : 1UL);
    uint32_t pct = static_cast<uint32_t>((static_cast<uint64_t>(appDone) * 100ULL) / appTot);
    if (pct > 100U) pct = 100U;
    snprintf(line, sizeof(line), "6/6 FLASHING %lu%%...", static_cast<unsigned long>(pct));
    setStatusMsg(line);
    flashFlightStep("6/6_FLASH_36", appDone, line);
}

bool streamIbusGbfModule(uint16_t txId, uint16_t chunkBytes, bool postAeF0,
                         const std::vector<uint8_t>& drvGbf,
                         const std::vector<uint8_t>& appGbf) {
    if (drvGbf.size() <= 20U || appGbf.size() <= 20U) return false;
    const uint32_t drvLen = static_cast<uint32_t>(drvGbf.size() - 20U);
    const uint32_t appLen = static_cast<uint32_t>(appGbf.size() - 20U);
    const uint16_t rxId   = txId + 0x400U;

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);

    // 1. Prefer autonomous 4 MB C6 blkx_stage GDJ2 stage-to-flash (works over BOTH USB-C and paired BLE!)
    char stgErr[64] = {};
    if (gdBlkxEnsureStageFlashReady(stgErr, sizeof(stgErr))) {
        const uint32_t imgCap = 4096UL + drvLen + appLen;
        uint8_t* imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!imgBuf) imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_8BIT));
        if (!imgBuf) {
            toastMsg("PSRAM OOM BUILDING I-BUS STAGE IMAGE");
            return false;
        }

        Gdj2Builder jb(imgBuf, imgCap);
        jb.header(GD_BUS_IBUS_SWCAN, txId, rxId, 0x101U, 2000U, 80U,
                  static_cast<uint8_t>(GDJ_HF_RESTORE_ON_FAIL | (explicitBench ? GDJ_HF_BENCH_OVERRIDE : 0U)),
                  10700U, 0x00U);
        const uint32_t offDrv = jb.addBlob32(drvGbf.data() + 20U, drvLen);
        const uint32_t offApp = jb.addBlob32(appGbf.data() + 20U, appLen);

        jb.opHvwu(5U, 160U);
        const uint8_t sf3E[1] = {0x3EU};
        const uint8_t sf28[1] = {0x28U};
        jb.opFuncSf(sf3E, 1U);
        jb.opDrain(30U);
        jb.opFuncSf(sf28, 1U);
        jb.opDrain(80U);

        // Physical $A5 01 -> 0xE5 -> physical [02 A5 03] (tolerated if module is already in boot mode)
        const uint8_t a501[2] = {0xA5U, 0x01U};
        const uint8_t a503[2] = {0xA5U, 0x03U};
        jb.opIsotp(GDJ_IF_ALLOW_FAIL, 0xE5U, 1500U, 3000UL, a501, 2U);
        jb.opIsotp(static_cast<uint8_t>(GDJ_IF_SEND_ONLY | GDJ_IF_ALLOW_FAIL), 0U, 100U, 100UL, a503, 2U);
        jb.opDrain(350U);

        jb.opTp(true);
        jb.opSec27(0x01U, 0xFF00U, 0U);
        jb.opCommitPoint();

        uint8_t r34Drv[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&r34Drv[2], drvLen);
        jb.opIsotp(0U, 0x74U, 2500U, 20000UL, r34Drv, 6U);
        jb.opUpload32NoAddr(0x80U, chunkBytes, offDrv, drvLen, 0x76U, 3000U, 12000UL);

        uint8_t r34App[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&r34App[2], appLen);
        jb.opIsotp(0U, 0x74U, 3000U, 45000UL, r34App, 6U);
        jb.opUpload32NoAddr(0x80U, chunkBytes, offApp, appLen, 0x76U, 4500U, 15000UL);

        if (postAeF0) {
            const uint8_t aeF0[2] = {0xAEU, 0xF0U};
            jb.opIsotp(GDJ_IF_ALLOW_FAIL, 0xEEU, 1200U, 3000UL, aeF0, 2U);
        }
        jb.opRestore(60U);

        const uint32_t imgLen = jb.finish32();
        if (imgLen == 0U || !jb.ok()) {
            heap_caps_free(imgBuf);
            toastMsg("I-BUS GDJ2 SCRIPT BUILD FAILED");
            return false;
        }

        HandheldStageProgCtx pctx{"IBUS", drvLen + appLen, drvLen};
        GdBlkxJobResult jres{};
        char runErr[64] = {};
        const bool ok = gdBlkxRunStageJobV2(GD_BLKX_JOB_IBUS_GBF_FLASH, imgBuf, imgLen,
                                            explicitBench, 10700U,
                                            blkxSeedKeyRelayCb, nullptr, 360000UL,
                                            jres, blkxStageProgressCb, &pctx,
                                            runErr, sizeof(runErr));
        heap_caps_free(imgBuf);
        if (!ok) {
            flashFlightNoteCan(GD_BUS_IBUS_SWCAN, txId, jres.failOp, jres.nrc);
            toastMsg(runErr[0] ? runErr : "I-BUS STAGED FLASH FAILED");
        }
        return ok;
    }

    // 2. Legacy wired USB-C direct fallback (only if dongle lacks 4 MB blkx_stage partition)
    if (!g_dongle.isUsbConnected()) {
        toastMsg(stgErr[0] ? stgErr : "UPGRADE C6 FW FOR BLE STAGED FLASH");
        return false;
    }
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    sendFunctionalIbusSf(0x3EU);
    vTaskDelay(pdMS_TO_TICKS(30));
    sendFunctionalIbusSf(0x28U);
    vTaskDelay(pdMS_TO_TICKS(80));

    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t a5Req[2] = {0xA5U, 0x01U};
    if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId, a5Req, 2U, rx, sizeof(rx), rxLen, 1500U) &&
        rxLen >= 1U && rx[0] == 0xE5U) {
        const uint8_t a5Go[8] = {0x02U, 0xA5U, 0x03U, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, txId, a5Go, 8U, false);
        vTaskDelay(pdMS_TO_TICKS(350));
    }

    if (!unlockModule27Handheld(GD_BUS_IBUS_SWCAN, txId, rxId, 0xFF00U, true)) {
        restoreNormalComm3x(GD_BUS_IBUS_SWCAN, txId);
        return false;
    }

    uint32_t lastTpMs = millis();
    auto pumpIdleTp = [&]() {
        if ((millis() - lastTpMs) >= 2000UL) {
            const uint8_t phys3E[8] = {0x01U, 0x3EU, 0, 0, 0, 0, 0, 0};
            (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, txId, phys3E, 8U, false);
            lastTpMs = millis();
        }
    };

    auto streamOne = [&](const std::vector<uint8_t>& gbf, const char* tag) -> bool {
        if (gbf.size() <= 20U) return false;
        const size_t total = gbf.size() - 20U;
        uint8_t r34[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&r34[2], static_cast<uint32_t>(total));
        if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId, r34, 6U, rx, sizeof(rx), rxLen, 25000U) ||
            rxLen < 1U || rx[0] != 0x74U) {
            return false;
        }
        lastTpMs = millis();
        std::vector<uint8_t> pdu(2U + chunkBytes);
        size_t off = 0;
        while (off < total) {
            pumpIdleTp();
            const size_t rem = total - off;
            const size_t n   = (rem > chunkBytes) ? chunkBytes : rem;
            const bool last  = (off + n >= total);
            pdu[0] = 0x36U;
            pdu[1] = last ? 0x80U : 0x00U;
            memcpy(&pdu[2], &gbf[20U + off], n);
            if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId,
                                         pdu.data(), static_cast<uint16_t>(2U + n),
                                         rx, sizeof(rx), rxLen, 8000U) ||
                rxLen < 1U || rx[0] != 0x76U) {
                return false;
            }
            lastTpMs = millis();
            off += n;
            char pmsg[64];
            snprintf(pmsg, sizeof(pmsg), "6/6 FLASHING %s %u%%...", tag, static_cast<unsigned>((off * 100U) / total));
            setStatusMsg(pmsg);
            flashFlightStep("6/6_IBUS_36", static_cast<uint32_t>(off), pmsg);
        }
        return true;
    };

    if (!streamOne(drvGbf, "DRV") || !streamOne(appGbf, "APP")) {
        restoreNormalComm3x(GD_BUS_IBUS_SWCAN, txId);
        return false;
    }
    if (postAeF0) {
        const uint8_t aeF0[2] = {0xAEU, 0xF0U};
        (void)handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId, aeF0, 2U, rx, sizeof(rx), rxLen, 1200U);
    }
    restoreNormalComm3x(GD_BUS_IBUS_SWCAN, txId);
    return true;
}

// Read live 24-bit M16C virtual $23 slice (0x200000..0x20001A or 0x100400..0x1017FF), stripping 4-byte [0x63, A2, A1, A0] echo!
// Enforces >= 12 ms GMLAN P3_client gap between $23 slices with 1 automatic 30 ms retry on transient timeout.
bool readCim23SlicePbus(uint32_t addr24, uint8_t sz, uint8_t* outData) {
    if (sz == 0U || sz > 27U || !outData) return false;
    static int64_t s_last23RxUs = 0;
    const uint8_t req[6] = {
        0x23U,
        static_cast<uint8_t>((addr24 >> 16U) & 0xFFU),
        static_cast<uint8_t>((addr24 >> 8U) & 0xFFU),
        static_cast<uint8_t>(addr24 & 0xFFU),
        0x00U,
        sz
    };
    for (uint8_t attempt = 0U; attempt < 2U; ++attempt) {
        if (s_last23RxUs != 0) {
            const int64_t dtUs = esp_timer_get_time() - s_last23RxUs;
            if (dtUs >= 0 && dtUs < 12000LL) {
                const uint32_t waitMs = static_cast<uint32_t>((12000LL - dtUs + 999LL) / 1000LL);
                vTaskDelay(pdMS_TO_TICKS((waitMs > 0U) ? waitMs : 1U));
            }
        }
        uint8_t rx[48]{};
        uint16_t rxLen = 0U;
        const bool ok = handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                                req, 6U, rx, sizeof(rx), rxLen, 750U);
        s_last23RxUs = esp_timer_get_time();
        if (ok && rxLen >= static_cast<uint16_t>(sz + 4U) && rx[0] == 0x63U) {
            memcpy(outData, &rx[4], sz);
            return true;
        }
        if (attempt == 0U) {
            vTaskDelay(pdMS_TO_TICKS(30)); // 1 automatic 30 ms retry on transient timeout
        }
    }
    return false;
}

// Dump canonical 512 B 93LC66A plaintext image via $23 20 00 00 (27 B) + $23 10 12 D4 (275 B in 16 B chunks)
bool readLiveCim512AndSaveBackup(char outVin[18],
                                 uint8_t outPlain512[512],
                                 Cim93Lc66::Report& outRep,
                                 char* outSavedPath,
                                 size_t pathCap) {
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    memset(outVin, 0, 18U);
    const uint8_t reqVin[2] = {0x1AU, 0x90U};
    if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqVin, 2U, rx, sizeof(rx), rxLen, 700U) &&
        rxLen >= 19U && rx[0] == 0x5AU) {
        for (size_t i = 0U; i < 17U; ++i) {
            const char c = static_cast<char>(rx[2U + i]);
            outVin[i] = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) ? c : 'X';
        }
        outVin[17] = '\0';
    }

    // Known NG9-3 M16C CIM -> 0x0365 ONLY (never fire a second wrong-algo 0x0345 $27 02 attempt!)
    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U, false)) {
        return false;
    }

    uint8_t hdr27[27]{};
    const bool gotHdr = readCim23SlicePbus(0x200000UL, 27U, hdr27) ||
                        readCim23SlicePbus(0x1012B9UL, 27U, hdr27);
    if (!gotHdr) {
        return false; // NEVER save an incomplete/headerless 512 B buffer!
    }

    uint8_t shadow275[275]{};
    uint16_t off = 0U;
    while (off < 275U) {
        const uint8_t chunk = ((275U - off) > 16U) ? 16U : static_cast<uint8_t>(275U - off);
        if (!readCim23SlicePbus(0x1012D4UL + off, chunk, shadow275 + off)) {
            return false;
        }
        off = static_cast<uint16_t>(off + chunk);
    }
    if (off != 275U) {
        return false;
    }

    if (!Cim93Lc66::assembleFromLive23(hdr27, 27U, shadow275, outPlain512, outRep) ||
        outRep.validCrcs24 < Cim93Lc66::MIN_VALID_CRCS) {
        return false;
    }
    if (outRep.vin[0] && strlen(outRep.vin) == 17U) {
        memcpy(outVin, outRep.vin, 18U);
    } else if (!outVin[0]) {
        strcpy(outVin, "UNKNOWNVIN");
    }

    // 1. Save read-only 512 B backup to /GUNKYstuff/BACKUPS/CIM_<VIN>_93LC66A.bin on MicroSD when present
    bool sdSaved = false;
    char bakPath[96]{};
    snprintf(bakPath, sizeof(bakPath), "/GUNKYstuff/BACKUPS/CIM_%s_93LC66A.bin", outVin);
    if ((boardHalSdMounted() || boardHalReprobeSdNow()) && SD_MMC.cardType() != CARD_NONE) {
        if (!SD_MMC.exists("/GUNKYstuff"))         (void)SD_MMC.mkdir("/GUNKYstuff");
        if (!SD_MMC.exists("/GUNKYstuff/BACKUPS")) (void)SD_MMC.mkdir("/GUNKYstuff/BACKUPS");
        fs::File bf = SD_MMC.open(bakPath, FILE_WRITE);
        if (bf) {
            const size_t wr = boardHalSdWriteChunked(bf, outPlain512, 512U);
            bf.flush();
            bf.close();
            sdSaved = (wr == 512U);
        }
    }

    // 2. Always save unique internal SPIFFS copy (succeeds even with zero MicroSD card inserted!)
    //    AND auto-append VIN + 6B ISK to /GUNKYstuff/ISK_VAULT/known_isks.json when SD is mounted.
    char altPath[128]{};
    const bool spiffsOrSdOk = backupStoreSaveUniqueCimEeprom(outVin, outPlain512, nullptr, altPath, sizeof(altPath), nullptr);
    (void)iskVaultUpsertFrom512(outVin, outPlain512, 512U, "CIM_93LC66A_BIN");

    if (outSavedPath && pathCap > 0U) {
        strncpy(outSavedPath, sdSaved ? bakPath : altPath, pathCap - 1U);
        outSavedPath[pathCap - 1U] = '\0';
    }
    return sdSaved || spiffsOrSdOk;
}

bool readLive5IskSlotsFromCim(Cim5IskSlot outSlots4[4]) {
    initEmptyCim5IskSlots(outSlots4);
    uint8_t rx[48]{};
    uint16_t rxLen = 0U;
    const uint8_t rF8[2] = {0x1AU, kGunk5IskDidLo};
    const uint8_t rF9[2] = {0x1AU, kGunk5IskDidHi};
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, rF8, 2U, rx, sizeof(rx), rxLen, 650U) ||
        rxLen < 22U || rx[0] != 0x5AU || rx[1] != kGunk5IskDidLo) {
        return false;
    }
    memcpy(&outSlots4[0], &rx[2], 20U);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, rF9, 2U, rx, sizeof(rx), rxLen, 650U) ||
        rxLen < 22U || rx[0] != 0x5AU || rx[1] != kGunk5IskDidHi) {
        return false;
    }
    memcpy(&outSlots4[2], &rx[2], 20U);
    return true;
}

bool loadCimLoaderAndStockAppFromSd(std::vector<uint8_t>& outLoader867,
                                    std::vector<uint8_t>& outStock179k) {
    outLoader867.clear();
    outStock179k.clear();

    // 1. Case-insensitive search across /GUNKYstuff/FLASHER/ and /FLASHER/ for raw .gbf files
    std::vector<uint8_t> rawApp, rawLdr;
    if (readRawSdFile("/GUNKYstuff/FLASHER/01_MOD6186_12842079AA.gbf", rawApp)) {
        uint8_t hdr20[20]{};
        bool hadHdr = false;
        (void)cim_patches::extractCimApp179kFromGbfOrBin(rawApp, outStock179k, hdr20, hadHdr);
    }
    if (readRawSdFile("/GUNKYstuff/FLASHER/02_MOD749_12789509AA.gbf", rawLdr)) {
        (void)cim_patches::extractCimMod749Loader867(rawLdr, outLoader867);
    }

    // 2. Case-insensitive fallback to SAAB_CIM_ECU6187_12842079_2006-2011.zip in /GUNKYstuff/FLASHER/ or /FLASHER/
    if (outStock179k.empty() &&
        extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "01_MOD6186", rawApp)) {
        uint8_t hdr20[20]{};
        bool hadHdr = false;
        (void)cim_patches::extractCimApp179kFromGbfOrBin(rawApp, outStock179k, hdr20, hadHdr);
    }
    if (outLoader867.empty() &&
        (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "02_MOD749", rawLdr) ||
         extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "MOD867", rawLdr))) {
        (void)cim_patches::extractCimMod749Loader867(rawLdr, outLoader867);
    }
    return (outLoader867.size() == CIM_MOD749_LOADER_SIZE_BYTES) &&
           (outStock179k.size() == CIM_APP_FLASH_SIZE_BYTES);
}

bool ensureCim512BackupAndKeyGateHandheld(char outVin[18]) {
    if (!g_dongle.isCarConnectedNow()) { toastMsg("NOT CONNECTED TO CAR"); return false; }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    char linkErr[64] = {};
    if (!g_dongle.isUsbConnected() && !gdBlkxEnsureStageFlashReady(linkErr, sizeof(linkErr))) {
        toastMsg(linkErr[0] ? linkErr : "CONNECT USB-C OR STAGING-CAPABLE BLE");
        return false;
    }
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);
    if (!explicitBench && (ls.vbatMv < 10700U)) {
        toastMsg("CIM REQUIRES VBAT >= 10.7V + MAINTAINER");
        return false;
    }
    if (!s_v25.tenderConfirmed) {
        toastMsg("ARM 12V MAINTAINER & AUTO-BACKUP FIRST");
        return false;
    }

    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    uint8_t rx[64]{};
    uint16_t rxLen = 0U;

    // Require authenticated Hitag2 key in ISM before modifying 03_CIM (unless isolated bench mode).
    // Query $1A 0x45 (all payload bytes), $1A 0x10, $1A 0x54, AND live P-Bus ignition independently!
    if (!explicitBench) {
        bool keyFrom45 = false;
        const uint8_t reqKey45[2] = {0x1AU, 0x45U};
        if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqKey45, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU && rx[1] == 0x45U) {
            for (uint16_t k = 2U; k < rxLen; ++k) {
                if (rx[k] != 0x00U) { keyFrom45 = true; break; }
            }
        }

        bool keyFrom10 = false;
        const uint8_t reqKey10[2] = {0x1AU, 0x10U};
        if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqKey10, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU && rx[1] == 0x10U) {
            if ((rx[2] & 0x01U) != 0U || (rxLen >= 4U && (rx[3] & 0x0FU) != 0U)) {
                keyFrom10 = true;
            }
        }

        bool keyFrom54 = false;
        const uint8_t reqKey54[2] = {0x1AU, 0x54U};
        if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqKey54, 2U, rx, sizeof(rx), rxLen, 550U) &&
            rxLen >= 3U && rx[0] == 0x5AU && rx[1] == 0x54U) {
            if ((rx[2] & 0x1FU) != 0U) keyFrom54 = true;
        }

        g_dongle.getLiveState(ls);
        const bool keyFromBus = ls.ignKeyOn || (ls.ign060Word != 0U);
        if (!(keyFrom45 || keyFrom10 || keyFrom54 || keyFromBus)) {
            toastMsg("INSERT AUTHENTICATED KEY IN ISM FIRST");
            return false;
        }
    }

    // Mandatory read-only 512 B 93LC66A backup -> SPIFFS (+ SD /GUNKYstuff/BACKUPS/ when mounted) BEFORE $28/$A5!
    setStatusMsg("2/6 READING 512B 93LC66A BACKUP...");
    flashFlightStep("2/6_BACKUP_93LC66", 0U, "reading_23_slices");
    uint8_t plain512[512]{};
    Cim93Lc66::Report rep{};
    char savedPath[128]{};
    if (!readLiveCim512AndSaveBackup(outVin, plain512, rep, savedPath, sizeof(savedPath))) {
        toastMsg("ABORTED: 512B 93LC66A BACKUP FAILED");
        return false;
    }
    setStatusMsg("2/6 93LC66A BACKUP OK");
    flashFlightStep("2/6_BACKUP_OK", 512U, savedPath);
    return true;
}

bool flashOnePassCimHandheld() {
    flashFlightStep("1/6_VERIFY_PN", 0U, "checking_12842079_did");
    if (!verifyLiveCim12842079PnGateHandheld()) {
        return false;
    }
    setStatusMsg("1/6 $1A CIM OK");
    flashFlightStep("1/6_CIM_OK", 0U, "pn_verified");

    char vinBuf[18]{};
    if (!ensureCim512BackupAndKeyGateHandheld(vinBuf)) {
        return false;
    }

    std::vector<uint8_t> loader867, stock179k, patched179k;
    if (!loadCimLoaderAndStockAppFromSd(loader867, stock179k)) {
        toastMsg("MISSING 12842079AA / MOD749 IN /GUNKYstuff/FLASHER");
        return false;
    }

    // Verify cold-boot 0x0365 security table availability & deterministic self-test BEFORE building/staging!
    {
        char vErr[64] = {};
        if (!secVaultSelfTest0365(vErr, sizeof(vErr))) {
            toastMsg("SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
            return false;
        }
    }

    // Preserve existing secondary 5-ISK slots if CIM is already Gunked with populated slots
    Cim5IskSlot liveSlots[4]{};
    bool hasPopulatedLive5Isk = false;
    if (readLive5IskSlotsFromCim(liveSlots)) {
        for (int i = 0; i < 4; ++i) {
            if (isCim5IskSlotPopulated(liveSlots[i])) {
                hasPopulatedLive5Isk = true;
                break;
            }
        }
    }

    std::wstring wErr;
    uint16_t crcs[3]{};
    if (!cim_patches::buildDefaultGunkCim12842079(
            stock179k.data(), stock179k.size(),
            patched179k, crcs, wErr,
            hasPopulatedLive5Isk ? liveSlots : nullptr)) {
        memset(liveSlots, 0, sizeof(liveSlots));
        toastMsg("CIM 3-STAGE CRC / PATCH BUILD FAILED");
        return false;
    }
    memset(liveSlots, 0, sizeof(liveSlots));

    {
        char gErr[160]{};
        if (!boot_guard::verifyNoBootloaderOverlap(
                boot_guard::GUNK_GUARD_ECU_CIM, CIM_MOD749_LOADER_LOAD_ADDR,
                static_cast<uint32_t>(loader867.size()),
                boot_guard::GUNK_GUARD_MODE_RAM_LOADER, gErr, sizeof(gErr)) ||
            !boot_guard::verifyNoBootloaderOverlap(
                boot_guard::GUNK_GUARD_ECU_CIM, CIM_APP_FLASH_BASE_ADDR,
                static_cast<uint32_t>(patched179k.size()),
                boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
            toastMsg(gErr);
            return false;
        }
    }

    if (!verifyLiveCim12842079PnGateHandheld()) {
        return false;
    }

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);

    // -------------------------------------------------------------------------
    // Primary Path: Stage entire 181 KB GDJ2 job into C6 4 MB blkx_stage NOR flash
    // (CRC-32 + SHA-256 verified BEFORE any CAN TX; autonomous across BLE/USB drops!)
    // -------------------------------------------------------------------------
    char stgErr[64] = {};
    if (gdBlkxEnsureStageFlashReady(stgErr, sizeof(stgErr))) {
        setStatusMsg("3/6 STAGING 181KB TO C6...");
        flashFlightStep("3/6_STAGE_C6", 0U, "building_gdj2");

        const uint32_t imgCap = 4096UL + static_cast<uint32_t>(loader867.size() + patched179k.size());
        uint8_t* imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!imgBuf) imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_8BIT));
        if (!imgBuf) {
            toastMsg("PSRAM OOM BUILDING CIM GDJ2 IMAGE");
            return false;
        }

        Gdj2Builder jb(imgBuf, imgCap);
        jb.header(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x101U, 2000U, 80U,
                  static_cast<uint8_t>(GDJ_HF_RESTORE_ON_FAIL | (explicitBench ? GDJ_HF_BENCH_OVERRIDE : 0U)),
                  10700U, 0x00U);
        const uint32_t offLdr = jb.addBlob32(loader867.data(), static_cast<uint32_t>(loader867.size()));
        const uint32_t offApp = jb.addBlob32(patched179k.data(), static_cast<uint32_t>(patched179k.size()));

        const uint8_t sf3E[1] = {0x3EU};
        const uint8_t sf28[1] = {0x28U};
        jb.opFuncSf(sf3E, 1U);
        jb.opDrain(25U);
        jb.opFuncSf(sf28, 1U);
        jb.opDrain(65U);
        jb.opTp(true);

        // App-mode $27 pre-unlock (tolerated if already unlocked), then pause $3E across physical $A5 01 -> 0xE5 -> $A5 03
        jb.opSec27(0x01U, 0x0365U, GDJ_SF_TOLERATE_FAIL);
        jb.opTp(false);
        jb.opA5Prog(350U);

        // Bootblock $27 01/02 unlock BEFORE $34 erase (holds 10.5 s keepalive automatically on NRC 0x37)
        jb.opTp(true);
        jb.opSec27(0x01U, 0x0365U, 0U);

        // Upload 867 B MOD749 RAM flash driver + $36 80 activation
        uint8_t req34L[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&req34L[2], CIM_MOD749_LOADER_SIZE_BYTES);
        jb.opIsotp(0U, 0x74U, 2000U, 10000UL, req34L, 6U);
        jb.opUpload32(0x00U, 256U, CIM_MOD749_LOADER_LOAD_ADDR, offLdr,
                      static_cast<uint32_t>(loader867.size()), 0x76U, 2000U, 10000UL);

        uint8_t reqExecL[6] = {0x36U, 0x80U, 0, 0, 0, 0};
        putBe32(&reqExecL[2], CIM_MOD749_LOADER_LOAD_ADDR);
        jb.opIsotp(0U, 0x76U, 2000U, 10000UL, reqExecL, 6U);
        jb.opDrain(250U);

        // Commit point: all $27 handshakes complete; C6 finishes $34 erase + 702x256B $36 + $A2 + $20 autonomously!
        jb.opCommitPoint();

        uint8_t erase34[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&erase34[2], CIM_APP_FLASH_SIZE_BYTES);
        jb.opIsotp(0U, 0x74U, 2500U, 45000UL, erase34, 6U);

        jb.opUpload32(0x00U, 256U, CIM_APP_FLASH_BASE_ADDR, offApp,
                      CIM_APP_FLASH_SIZE_BYTES, 0x76U, 4500U, 15000UL);

        uint8_t fin80[6] = {0x36U, 0x80U, 0, 0, 0, 0};
        putBe32(&fin80[2], CIM_APP_FLASH_BASE_ADDR);
        jb.opIsotp(GDJ_IF_ALLOW_FAIL, 0x76U, 3000U, 8000UL, fin80, 6U);

        jb.opVerifyA2(1500U, 5000UL);
        jb.opRestore(60U);

        const uint32_t imgLen = jb.finish32();
        if (imgLen == 0U || !jb.ok()) {
            heap_caps_free(imgBuf);
            toastMsg("CIM GDJ2 SCRIPT BUILD FAILED");
            return false;
        }

        HandheldStageProgCtx pctx{"03_CIM", CIM_MOD749_LOADER_SIZE_BYTES + CIM_APP_FLASH_SIZE_BYTES,
                                  CIM_MOD749_LOADER_SIZE_BYTES};
        GdBlkxJobResult jres{};
        char runErr[64] = {};
        const bool ok = gdBlkxRunStageJobV2(GD_BLKX_JOB_CIM_FLASH_179K, imgBuf, imgLen,
                                            explicitBench, 10700U,
                                            blkxSeedKeyRelayCb, nullptr, 300000UL,
                                            jres, blkxStageProgressCb, &pctx,
                                            runErr, sizeof(runErr));
        heap_caps_free(imgBuf);
        if (!ok) {
            flashFlightNoteCan(GD_BUS_PBUS_500K, 0x245U, jres.failOp, jres.nrc);
            toastMsg(runErr[0] ? runErr : "03_CIM STAGED FLASH FAILED");
            return false;
        }

        s_v25.cimBase           = CimExtraOpts{};
        s_v25.cimBase.sclDelete = true;
        s_v25.cimStaged         = s_v25.cimBase;
        s_v25.cimSyncedOnce     = true;
        return true;
    }

    // -------------------------------------------------------------------------
    // Fallback Direct Wired-USB Path (only if dongle lacks 4 MB blkx_stage)
    // -------------------------------------------------------------------------
    if (!g_dongle.isUsbConnected()) {
        toastMsg(stgErr[0] ? stgErr : "UPGRADE C6 FW FOR BLE STAGED FLASH");
        return false;
    }

    // 1. Enter GMLAN programming session: ONLY [FE 01 3E] and [FE 01 28] on 0x101,
    //    followed by PHYSICAL 0x245 $A5 01 -> 0x645 0xE5 -> PHYSICAL 0x245 [02 A5 03 00...]!
    setStatusMsg("4/6 BOOT $27 UNLOCK...");
    flashFlightStep("4/6_ENTER_BOOT", 0U, "func_28_phys_a5");
    sendFunctionalPbusSf(0x3EU);
    vTaskDelay(pdMS_TO_TICKS(25));
    sendFunctionalPbusSf(0x28U);
    vTaskDelay(pdMS_TO_TICKS(65));

    (void)unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U, true);

    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t a5Req[2] = {0xA5U, 0x01U};
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, a5Req, 2U, rx, sizeof(rx), rxLen, 1000U) ||
        rxLen < 1U || rx[0] != 0xE5U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("03_CIM REJECTED $A5 01 PROG REQUEST");
        return false;
    }

    const uint8_t physA503[8] = {0x02U, 0xA5U, 0x03U, 0, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, physA503, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(350));

    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U, true)) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("03_CIM BOOTBLOCK $27 UNLOCK FAILED");
        return false;
    }

    uint32_t lastTpMs = millis();
    auto pumpIdlePbusTp = [&]() {
        if ((millis() - lastTpMs) >= 2000UL) {
            const uint8_t phys3E[8] = {0x01U, 0x3EU, 0, 0, 0, 0, 0, 0};
            (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, phys3E, 8U, false);
            lastTpMs = millis();
        }
    };

    // 2. Upload 867 B MOD749 RAM flash driver
    setStatusMsg("Uploading 867B MOD749 RAM driver...");
    flashFlightStep("4/6_MOD749_UPLOAD", 0U, "req34_mod749");
    uint8_t req34L[6] = {0x34U, 0x00U, 0, 0, 0, 0};
    putBe32(&req34L[2], CIM_MOD749_LOADER_SIZE_BYTES);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, req34L, 6U, rx, sizeof(rx), rxLen, 2000U) ||
        rxLen < 1U || rx[0] != 0x74U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("MOD749 $34 REQUEST REJECTED");
        return false;
    }
    lastTpMs = millis();

    uint8_t ldrPdu[262]{};
    size_t loff = 0U;
    while (loff < loader867.size()) {
        pumpIdlePbusTp();
        const size_t take = ((loader867.size() - loff) > 256U) ? 256U : (loader867.size() - loff);
        ldrPdu[0] = 0x36U;
        ldrPdu[1] = 0x00U;
        putBe32(&ldrPdu[2], CIM_MOD749_LOADER_LOAD_ADDR + static_cast<uint32_t>(loff));
        memcpy(&ldrPdu[6], loader867.data() + loff, take);
        if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                     ldrPdu, static_cast<uint16_t>(6U + take),
                                     rx, sizeof(rx), rxLen, 2000U) ||
            rxLen < 1U || rx[0] != 0x76U) {
            restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
            toastMsg("MOD749 $36 TRANSFER FAILED");
            return false;
        }
        lastTpMs = millis();
        loff += take;
    }

    uint8_t reqExecL[6] = {0x36U, 0x80U, 0, 0, 0, 0};
    putBe32(&reqExecL[2], CIM_MOD749_LOADER_LOAD_ADDR);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqExecL, 6U, rx, sizeof(rx), rxLen, 2000U) ||
        rxLen < 1U || rx[0] != 0x76U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("MOD749 $36 80 ACTIVATION FAILED");
        return false;
    }
    lastTpMs = millis();
    vTaskDelay(pdMS_TO_TICKS(250));

    // 3. Erase M16C Application Flash ONLY (0x0D0000..0x0FBDFF = 0x0002BE00; 45 s 0x78 budget)
    setStatusMsg("5/6 ERASING 0x0D0000...");
    flashFlightStep("5/6_ERASE_0D0000", 0U, "req34_02be00");
    uint8_t erase34[6] = {0x34U, 0x00U, 0, 0, 0, 0};
    putBe32(&erase34[2], CIM_APP_FLASH_SIZE_BYTES);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, erase34, 6U, rx, sizeof(rx), rxLen, 45000UL) ||
        rxLen < 1U || rx[0] != 0x74U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("03_CIM $34 ERASE REJECTED");
        return false;
    }
    lastTpMs = millis();

    // 4. Stream 702 x 256 B blocks to 0x0D0000..0x0FBDFF ($3E suppressed while $36 is in flight)
    uint8_t blkPdu[262]{};
    uint32_t curOff = 0U;
    while (curOff < CIM_APP_FLASH_SIZE_BYTES) {
        pumpIdlePbusTp();
        blkPdu[0] = 0x36U;
        blkPdu[1] = 0x00U;
        putBe32(&blkPdu[2], CIM_APP_FLASH_BASE_ADDR + curOff);
        memcpy(&blkPdu[6], patched179k.data() + curOff, 256U);

        const bool lastBlk = (curOff + 256UL >= CIM_APP_FLASH_SIZE_BYTES);
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            ok = handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                         blkPdu, 262U, rx, sizeof(rx), rxLen,
                                         lastBlk ? 8000U : 4500U) &&
                 rxLen >= 1U && rx[0] == 0x76U;
            if (!ok) vTaskDelay(pdMS_TO_TICKS(65));
        }
        lastTpMs = millis();
        if (!ok) {
            restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
            toastMsg("03_CIM $36 BLOCK WRITE FAILED");
            return false;
        }
        curOff += 256UL;
        if ((curOff & 0x1FFFUL) == 0UL || lastBlk) {
            char pmsg[48];
            snprintf(pmsg, sizeof(pmsg), "6/6 FLASHING %lu%%...",
                     static_cast<unsigned long>((curOff * 100UL) / CIM_APP_FLASH_SIZE_BYTES));
            setStatusMsg(pmsg);
            flashFlightStep("6/6_FLASH_36", curOff, pmsg);
        }
    }

    // 5. Finalize ($36 80 0x000D0000) & Stage-C hardware $A2 == 0xE2 0x00 verification BEFORE $20 reboot!
    uint8_t fin80[6] = {0x36U, 0x80U, 0, 0, 0, 0};
    putBe32(&fin80[2], CIM_APP_FLASH_BASE_ADDR);
    (void)handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, fin80, 6U, rx, sizeof(rx), rxLen, 3000U);

    const uint8_t reqA2[1] = {0xA2U};
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqA2, 1U, rx, sizeof(rx), rxLen, 1200U) ||
        !boot_guard::verifyStageCGmlanA2(rx, rxLen)) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("STAGE-C $A2 CHECK FAILED BEFORE $20!");
        return false;
    }

    // 6. 3x functional 0x101 [FE 01 20 ...] (60 ms) + physical 0x245 $20 reboot
    restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);

    s_v25.cimBase           = CimExtraOpts{};
    s_v25.cimBase.sclDelete = true;
    s_v25.cimStaged         = s_v25.cimBase;
    s_v25.cimSyncedOnce     = true;
    return true;
}

bool flashOnePassModuleByIndex(int modIdx) {
    if (!g_dongle.isCarConnectedNow()) { toastMsg("NOT CONNECTED TO CAR"); return false; }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    char linkErr[64] = {};
    if (!g_dongle.isUsbConnected() && !gdBlkxEnsureStageFlashReady(linkErr, sizeof(linkErr))) {
        toastMsg(linkErr[0] ? linkErr : "CONNECT USB-C OR STAGING-CAPABLE BLE");
        return false;
    }
    if (!s_v25.tenderConfirmed) {
        toastMsg("ARM 12V MAINTAINER & AUTO-BACKUP FIRST");
        return false;
    }
    if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
        toastMsg("ENGINE MUST BE OFF (RPM == 0)");
        return false;
    }
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);
    if (!explicitBench && ls.vbatMv < 10700U) {
        toastMsg("CONNECT 12V MAINTAINER (VBAT >= 10.7V)");
        return false;
    }

    auto buildUecBlkFromStaged = [&](const UecExtraOpts& u) -> GunkModOptionBlock {
        const uint8_t vreg = (u.drlVoltIdx >= 4U) ? GUNK_VREG_DC_100_LOCK
                           : ((u.nightVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6);
        GunkModOptionBlock b = gunk_fw::makeUecOptionBlock(
            u.cornerMode != 0U, 28U, true, 25U, true,
            u.bulbMode, u.bulbMode, u.bulbMode, vreg);
        b.param7 = static_cast<uint8_t>(u.nightVoltIdx & 0x03U);
        b.param8 = static_cast<uint8_t>((u.cornerMode & 0x03U) | ((u.drlVoltIdx & 0x07U) << 2U) | 0x80U);
        finalizeGunkOptionBlock(b, kGunkModIdUec,
                                (u.cornerMode != 0U) || (u.bulbMode != 0U) || (vreg != 0U));
        return b;
    };
    auto buildRecBlkFromStaged = [&](const RecExtraOpts& r) -> GunkModOptionBlock {
        const uint8_t vreg = (r.rearVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6;
        GunkModOptionBlock b = gunk_fw::makeRecOptionBlock(
            r.chmsl3xTap, 3U, 0U, 6U,
            r.bulbMode, r.bulbMode, vreg, r.panicStrobe);
        b.param7 = static_cast<uint8_t>((r.rearVoltIdx & 0x03U) | 0x80U);
        finalizeGunkOptionBlock(b, kGunkModIdRec,
                                r.chmsl3xTap || r.panicStrobe || (r.bulbMode != 0U) || (vreg != 0U));
        return b;
    };
    auto buildAccBlkFromStaged = [&](const Acc2StageConfig& a) -> GunkModOptionBlock {
        return encodeAcc2StageOptionBlock(a);
    };

    const uint8_t flashBus = (modIdx == 0) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
    const uint16_t flashTx = (modIdx == 0 || modIdx == 3) ? 0x245U : ((modIdx == 1) ? 0x249U : 0x24FU);
    s_v25.flashWriteActive = true;
    flashFlightBeginJob(kModShort[(modIdx >= 0 && modIdx < 4) ? modIdx : 0], flashBus, flashTx, "gunk_1pass_flash");
    (void)g_dongle.setDiagLock(true, true);
    bool ok = false;
    if (modIdx == 0) {
        ok = flashOnePassCimHandheld();
    } else if (modIdx == 1) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        const bool gotRaw =
            (readRawSdFile("/GUNKYstuff/FLASHER/02_MOD1887_12802267IB.gbf", drv) &&
             (readRawSdFile("/GUNKYstuff/FLASHER/01_MOD4758_12772126AE.GBF", rawApp) ||
              readRawSdFile("/GUNKYstuff/FLASHER/01_MOD4758_12772126AE.gbf", rawApp))) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "02_MOD", drv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "01_MOD", rawApp));
        if (gotRaw &&
            gunk_fw::buildPatchedRec12772126Ae(rawApp, false, buildRecBlkFromStaged(s_v25.recStaged), modApp, wErr)) {
            char gErr[160]{};
            const uint32_t addr = boot_guard::rdBe32Ind(modApp.data() + 12);
            const uint32_t slen = boot_guard::rdBe32Ind(modApp.data() + 16);
            if (!boot_guard::verifyNoBootloaderOverlap(boot_guard::GUNK_GUARD_ECU_REC, addr, slen,
                                                       boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
                toastMsg(gErr);
            } else {
                ok = streamIbusGbfModule(0x249U, 240U, true, drv, modApp);
            }
        } else {
            toastMsg("MISSING 05_REC GBF/ZIP IN /GUNKYstuff/FLASHER");
        }
    } else if (modIdx == 2) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        const bool gotRaw =
            (readRawSdFile("/GUNKYstuff/FLASHER/02_MOD2410_12798092FB.gbf", drv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD5402_12783250BE.gbf", rawApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "02_MOD", drv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "01_MOD", rawApp));
        if (gotRaw &&
            gunk_fw::buildPatchedUec12783250Be(rawApp, false, buildUecBlkFromStaged(s_v25.uecStaged), modApp, wErr)) {
            char gErr[160]{};
            const uint32_t addr = boot_guard::rdBe32Ind(modApp.data() + 12);
            const uint32_t slen = boot_guard::rdBe32Ind(modApp.data() + 16);
            if (!boot_guard::verifyNoBootloaderOverlap(boot_guard::GUNK_GUARD_ECU_UEC, addr, slen,
                                                       boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
                toastMsg(gErr);
            } else {
                ok = streamIbusGbfModule(0x24FU, 240U, true, drv, modApp);
            }
        } else {
            toastMsg("MISSING 04_UEC GBF/ZIP IN /GUNKYstuff/FLASHER");
        }
    } else if (modIdx == 3) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        const bool gotRaw =
            (readRawSdFile("/GUNKYstuff/FLASHER/02_MOD122_12794630AA.gbf", drv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD2022_12758248CA.gbf", rawApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "02_MOD", drv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "12758248CA", rawApp));
        if (gotRaw &&
            gunk_fw::buildPatchedAcc12758248Ca(rawApp, false, buildAccBlkFromStaged(s_v25.accStaged), modApp, wErr)) {
            char gErr[160]{};
            bool wlOk = true;
            for (int r = 0; r < 9 && wlOk; ++r) {
                const uint32_t addr = boot_guard::rdBe32Ind(modApp.data() + 12 + r * 8);
                const uint32_t slen = boot_guard::rdBe32Ind(modApp.data() + 16 + r * 8);
                wlOk = boot_guard::verifyNoBootloaderOverlap(boot_guard::GUNK_GUARD_ECU_ACC, addr, slen,
                                                             boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr));
            }
            if (!wlOk) {
                toastMsg(gErr);
            } else {
                ok = streamIbusGbfModule(0x245U, 512U, false, drv, modApp);
            }
        } else {
            toastMsg("MISSING 16_ACC GBF/ZIP IN /GUNKYstuff/FLASHER");
        }
    }
    (void)g_dongle.setDiagLock(false, false);
    s_v25.flashWriteActive = false;
    flashFlightEndJob(ok, s_v25.status);

    if (ok) {
        s_v25.gunked[modIdx] = true;
        gunkV245SweepPostFlashTransientUCodes(1500U);
        char done[64];
        if (modIdx == 0) {
            snprintf(done, sizeof(done), "03_CIM GUNKED (UNPLUGGED-SCL ON!)");
        } else {
            snprintf(done, sizeof(done), "%s GUNKED + U-CODES CLEARED", kModShort[modIdx]);
        }
        toastMsg(done);
    }
    return ok;
}

void runAsyncJob(void (*fn)(int), int arg) {
    if (s_v25.busy) {
        toastMsg("BUSY - OPERATION IN PROGRESS");
        return;
    }
    struct JobCtx { void (*fn)(int); int arg; };
    auto* ctx = new JobCtx{fn, arg};
    s_v25.busy = true;
    xTaskCreatePinnedToCore(
        [](void* p) {
            auto* c = static_cast<JobCtx*>(p);
            c->fn(c->arg);
            delete c;
            s_v25.busy = false;
            icm2UiMarkAllDirty();
            vTaskDelete(nullptr);
        },
        "Task_GunkV245", 40960, ctx, 4, nullptr, 0);
}

void jobCheckCarModules(int) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("PROBING CIM / REC / UEC / ACC...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    const uint8_t buses[4] = {GD_BUS_PBUS_500K, GD_BUS_IBUS_SWCAN, GD_BUS_IBUS_SWCAN, GD_BUS_IBUS_SWCAN};
    const uint16_t txs[4]  = {0x245U, 0x249U, 0x24FU, 0x245U};
    const uint8_t reqF7[2] = {0x1AU, kGunkOptDid};
    uint8_t rx[32]{};
    uint16_t rxLen = 0;
    int gunkCnt = 0;

    for (int i = 0; i < 4; ++i) {
        char pn[18]{};
        const bool gotPn = readAsciiDid(buses[i], txs[i], 0xC1U, pn, sizeof(pn)) ||
                           readAsciiDid(buses[i], txs[i], 0xCBU, pn, sizeof(pn));
        GunkModOptionBlock blk{};
        const bool hasF7 = g_dongle.transceiveHwIsotp(buses[i], txs[i], txs[i] + 0x400U,
                                                      reqF7, 2U, rx, sizeof(rx), rxLen, 700U) &&
                           rxLen >= 18U && rx[0] == 0x5AU && rx[1] == kGunkOptDid &&
                           validateGunkOptionBlock(&rx[2], 16U, &blk);
        s_v25.probed[i] = true;
        s_v25.online[i] = gotPn || hasF7;
        s_v25.gunked[i] = hasF7;
        if (gotPn) strncpy(s_v25.oemSw[i], pn, sizeof(s_v25.oemSw[i]) - 1U);
        if (hasF7) gunkCnt++;
    }
    char msg[56];
    snprintf(msg, sizeof(msg), "SCAN DONE: %d/4 GUNKED", gunkCnt);
    toastMsg(msg);
}

void jobFlashModuleOrAll(int arg) {
    if (arg < 0) {
        int done = 0;
        for (int i = 0; i < 4; ++i) {
            if (!s_v25.gunked[i] && flashOnePassModuleByIndex(i)) done++;
        }
        char msg[56];
        snprintf(msg, sizeof(msg), "BATCH DONE: %d MODULE(S) GUNKED", done);
        toastMsg(msg);
    } else {
        (void)flashOnePassModuleByIndex(arg);
    }
}

// Read-only passive wheel button listener: populates staged picker in RAM ONLY — ZERO writes to CIM!
void jobDetectWheelButtonReadOnly(int forDown) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg(forDown ? "PRESS WHEEL BTN FOR DOWNSHIFT (-)..."
                         : "PRESS WHEEL BTN FOR UPSHIFT (+)...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    g_dongle.clearSniffer();

    uint8_t gotBtn = CIM_WBTN_OFF;
    GunkSnifferLine lines[24]{};
    for (int t = 0; t < 80 && gotBtn == CIM_WBTN_OFF; ++t) {
        vTaskDelay(pdMS_TO_TICKS(75));
        const size_t n = g_dongle.copySnifferLines(lines, 24U, GD_BUS_IBUS_SWCAN);
        for (size_t i = 0; i < n; ++i) {
            if (lines[i].id == 0x290UL && lines[i].dlc >= 4U) {
                const uint8_t b = decodeCimWheelBtnFrom290(lines[i].data, lines[i].dlc);
                if (b != CIM_WBTN_OFF) { gotBtn = b; break; }
            }
        }
    }
    if (gotBtn == CIM_WBTN_OFF) {
        toastMsg("NO WHEEL BUTTON PRESS DETECTED");
        return;
    }
    const uint8_t other = forDown ? s_v25.cimStaged.upBtn : s_v25.cimStaged.dnBtn;
    if (gotBtn == other) {
        toastMsg("UPSHIFT & DOWNSHIFT MUST DIFFER");
        return;
    }
    if (forDown) s_v25.cimStaged.dnBtn = gotBtn;
    else         s_v25.cimStaged.upBtn = gotBtn;
    if (s_v25.cimStaged.mautoMode == CIM_MAUTO_UI_OFF) {
        s_v25.cimStaged.mautoMode = CIM_MAUTO_UI_ACTIVE_MGATE;
    }
    s_v25.detectForDown = !forDown;

    char msg[60];
    snprintf(msg, sizeof(msg), "STAGED %s: %s (TAP APPLY TO SAVE)",
             forDown ? "DOWN (-)" : "UP (+)", cimWheelBtnPlainLabelA(gotBtn));
    toastMsg(msg);
}

// Map activeSub (0=CIM, 1=UEC, 2=REC, 3=ACC, 4=BCM) -> bus & txId
void getSubModBusAndTx(int subMod, uint8_t& outBus, uint16_t& outTx, int& outGunkIdx) {
    if (subMod == 0)      { outBus = GD_BUS_PBUS_500K;  outTx = 0x245U; outGunkIdx = 0; }
    else if (subMod == 1) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x24FU; outGunkIdx = 2; }
    else if (subMod == 2) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x249U; outGunkIdx = 1; }
    else if (subMod == 3) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x245U; outGunkIdx = 3; }
    else                  { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x242U; outGunkIdx = -1; }
}

void jobReadExtraModSettings(int subMod) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    uint8_t bus = GD_BUS_PBUS_500K;
    uint16_t tx = 0x245U;
    int gIdx = 0;
    getSubModBusAndTx(subMod, bus, tx, gIdx);
    const uint16_t rxId = tx + 0x400U;

    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    }

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;

    if (subMod == 4) {
        if (isHandheldEffectiveOgPin8()) {
            toastMsg("PIN-8 TWICE/DICE: STAGE & TAP APPLY");
            return;
        }
        // BCM 0x242/0x241 ($08 / $41) + 4 Door Modules 0x243/0x248/0x24A/0x24B ($62) + UEC DRL ($04)
        bool gotAny = false;
        BcmExtraOpts b = s_v25.bcmBase;
        const uint8_t req08[2] = {0x1AU, 0x08U};
        const uint8_t req41[2] = {0x1AU, 0x41U};
        if (g_dongle.transceiveHwIsotp(bus, 0x242U, 0x642U, req08, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            b.euFobWindows  = (rx[2] & 0x04U) != 0U;
            b.speedAutoLock = (rx[2] & 0x10U) != 0U;
            gotAny = true;
        } else if (g_dongle.transceiveHwIsotp(bus, tx, rxId, req41, 2U, rx, sizeof(rx), rxLen, 700U) &&
                   rxLen >= 4U && rx[0] == 0x5AU) {
            b.speedAutoLock = (rx[2] & 0x01U) != 0U;
            b.euFobWindows  = (rx[3] & 0x04U) != 0U;
            gotAny = true;
        }
        const uint8_t req62[2] = {0x1AU, 0x62U};
        for (uint16_t dTx : k9440DoorTxs) {
            if (g_dongle.transceiveHwIsotp(bus, dTx, dTx + 0x400U, req62, 2U, rx, sizeof(rx), rxLen, 450U) &&
                rxLen >= 3U && rx[0] == 0x5AU) {
                b.doorAntiPinch = (rx[2] != 0U) || (rxLen > 3U && rx[3] != 0U);
                gotAny = true;
                break;
            }
        }
        const uint8_t req04[2] = {0x1AU, 0x04U};
        if (g_dongle.transceiveHwIsotp(bus, 0x24FU, 0x64FU, req04, 2U, rx, sizeof(rx), rxLen, 500U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            b.drlMode = static_cast<uint8_t>(rx[2] & 0x03U);
            if (b.drlMode > 2U) b.drlMode = 0U;
            gotAny = true;
        }
        if (!gotAny) {
            toastMsg("BCM 0x242 NO RESPONSE - CHECK KEY ON");
            return;
        }
        s_v25.bcmBase   = b;
        s_v25.bcmStaged = b;
        toastMsg("READ CURRENT 9440 BCM & DOORS OK");
        return;
    }

    const uint8_t reqF7[2] = {0x1AU, kGunkOptDid};
    GunkModOptionBlock blk{};
    if (!g_dongle.transceiveHwIsotp(bus, tx, rxId, reqF7, 2U, rx, sizeof(rx), rxLen, 800U) ||
        rxLen < 18U || rx[0] != 0x5AU || !validateGunkOptionBlock(&rx[2], 16U, &blk)) {
        toastMsg("NOT GUNKED YET - USE GUNK MODULES FIRST");
        return;
    }
    if (gIdx >= 0) s_v25.gunked[gIdx] = true;

    if (subMod == 0) {
        CimExtraOpts c{};
        c.sclDelete    = (blk.flags & 0x20U) != 0U;
        c.comfortOn    = (blk.mod_id_en & 0x80U) != 0U;
        c.comfortFlash = (blk.param0 >= 3U && blk.param0 <= 5U) ? blk.param0 : 3U;
        c.noIcm        = (blk.param3 & 0x01U) != 0U;
        c.tcmChime     = (blk.param3 & 0x04U) != 0U;
        const bool hasBtns = (blk.param4 != CIM_WBTN_OFF || blk.param5 != CIM_WBTN_OFF);
        if (!hasBtns) {
            c.mautoMode = CIM_MAUTO_UI_OFF;
            c.upBtn     = s_v25.cimStaged.upBtn ? s_v25.cimStaged.upBtn : CIM_WBTN_SEEK_UP;
            c.dnBtn     = (s_v25.cimStaged.dnBtn && s_v25.cimStaged.dnBtn != c.upBtn)
                              ? s_v25.cimStaged.dnBtn : CIM_WBTN_SEEK_DN;
        } else {
            c.mautoMode = (blk.param6 != 0U) ? CIM_MAUTO_UI_FULLTIME : CIM_MAUTO_UI_ACTIVE_MGATE;
            c.upBtn     = blk.param4;
            c.dnBtn     = (blk.param5 != blk.param4) ? blk.param5 : CIM_WBTN_OFF;
        }
        c.tcmTrigger     = (blk.param7 <= 3U) ? blk.param7 : CIM_TCM_BTN_OFF;
        s_v25.cimBase    = c;
        s_v25.cimStaged  = c;
        s_v25.cimSyncedOnce = true;
        toastMsg("READ CURRENT CIM SETTINGS OK");
    } else if (subMod == 1) {
        UecExtraOpts u{};
        if ((blk.param8 & 0x80U) != 0U) {
            u.cornerMode   = static_cast<uint8_t>(blk.param8 & 0x03U);
            if (u.cornerMode > 2U) u.cornerMode = 1U;
            u.drlVoltIdx   = static_cast<uint8_t>((blk.param8 >> 2U) & 0x07U);
            if (u.drlVoltIdx > 4U) u.drlVoltIdx = 3U;
            u.nightVoltIdx = static_cast<uint8_t>(blk.param7 & 0x03U);
        } else {
            u.cornerMode   = ((blk.flags & 0x01U) != 0U) ? 1U : 0U;
            u.nightVoltIdx = (blk.param6 == GUNK_VREG_NIGHT_13V4) ? 3U : 1U;
            u.drlVoltIdx   = (blk.param6 == GUNK_VREG_DC_100_LOCK) ? 4U : 3U;
        }
        u.bulbMode      = (blk.param4 <= 2U) ? blk.param4 : 0U;
        s_v25.uecBase   = u;
        s_v25.uecStaged = u;
        toastMsg("READ CURRENT UEC SETTINGS OK");
    } else if (subMod == 2) {
        RecExtraOpts r{};
        r.chmsl3xTap  = (blk.flags & 0x01U) != 0U;
        r.panicStrobe = (blk.flags & 0x04U) != 0U;
        r.bulbMode    = (blk.param4 <= 2U) ? blk.param4 : 0U;
        if ((blk.param7 & 0x80U) != 0U) {
            r.rearVoltIdx = static_cast<uint8_t>(blk.param7 & 0x03U);
        } else {
            r.rearVoltIdx = (blk.param6 == GUNK_VREG_NIGHT_13V4) ? 3U : 1U;
        }
        s_v25.recBase   = r;
        s_v25.recStaged = r;
        toastMsg("READ CURRENT REC SETTINGS OK");
    } else if (subMod == 3) {
        const Acc2StageConfig a = decodeAcc2StageOptionBlock(blk);
        s_v25.accBase   = a;
        s_v25.accStaged = a;
        toastMsg("READ CURRENT ACC 2-STAGE OK");
    }
}

#pragma pack(push, 1)
struct BcmStockBackupBlob {
    uint32_t magic;       // 'BCMB' = 0x42434D42
    uint16_t bcmTx;
    uint8_t  bcmDid;
    uint8_t  bcmLen;
    uint8_t  bcmData[8];
    uint8_t  uec04Valid;
    uint8_t  uec04Byte;
    uint8_t  doorLen[4];
    uint8_t  doorData[4][4];
    uint8_t  pin8Twice;
    uint8_t  pin8Dice;
};
#pragma pack(pop)

static constexpr const char* kBcmStockBakPath = "/GUNKYstuff/BACKUPS/BCM_DOORS_STOCK.bin";

void jobRestoreStockBcmSettings(int) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    std::vector<uint8_t> raw;
    if (!readRawSdFile(kBcmStockBakPath, raw) || raw.size() != sizeof(BcmStockBackupBlob)) {
        toastMsg("NO SD BACKUP FOUND YET");
        return;
    }
    BcmStockBackupBlob bak{};
    memcpy(&bak, raw.data(), sizeof(bak));
    if (bak.magic != 0x42434D42UL) {
        toastMsg("INVALID BCM BACKUP FILE");
        return;
    }
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;
    uint32_t restCnt = 0U;

    if (bak.bcmLen > 0U && bak.bcmLen <= 8U) {
        (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, bak.bcmTx, bak.bcmTx + 0x400U, 0x0342U);
        uint8_t pdu[10]{0x3BU, bak.bcmDid};
        memcpy(&pdu[2], bak.bcmData, bak.bcmLen);
        if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, bak.bcmTx, bak.bcmTx + 0x400U,
                                       pdu, static_cast<uint16_t>(2U + bak.bcmLen), rx, sizeof(rx), rxLen, 900U) &&
            rxLen >= 1U && rx[0] == 0x7BU) {
            restCnt++;
        }
    }
    if (bak.uec04Valid) {
        (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, 0xFF00U);
        const uint8_t pdu[3] = {0x3BU, 0x04U, bak.uec04Byte};
        if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, pdu, 3U, rx, sizeof(rx), rxLen, 800U) &&
            rxLen >= 1U && rx[0] == 0x7BU) {
            restCnt++;
        }
    }
    for (int d = 0; d < 4; ++d) {
        if (bak.doorLen[d] > 0U && bak.doorLen[d] <= 4U) {
            (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U, 0x0339U);
            uint8_t pdu[6]{0x3BU, 0x62U};
            memcpy(&pdu[2], bak.doorData[d], bak.doorLen[d]);
            if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U,
                                           pdu, static_cast<uint16_t>(2U + bak.doorLen[d]), rx, sizeof(rx), rxLen, 700U) &&
                rxLen >= 1U && rx[0] == 0x7BU) {
                restCnt++;
            }
        }
    }
    toastMsg(restCnt > 0U ? "RESTORED STOCK BCM/DOORS FROM SD" : "RESTORE FAILED - CHECK KEY ON");
}

void jobApplyConfirmedExtraModSettings(int subMod) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    uint8_t bus = GD_BUS_PBUS_500K;
    uint16_t tx = 0x245U;
    int gIdx = 0;
    getSubModBusAndTx(subMod, bus, tx, gIdx);
    const uint16_t rxId = tx + 0x400U;

    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    }

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;

    if (subMod == 4) {
        if (isHandheldEffectiveOgPin8()) {
            s_v25.bcmBase.pin8TwiceLock = s_v25.bcmStaged.pin8TwiceLock;
            s_v25.bcmBase.pin8DiceMode  = s_v25.bcmStaged.pin8DiceMode;
            toastMsg("APPLIED PIN-8 TWICE & DICE CODING");
            return;
        }
        // Automatic SD backup of original 9440 BCM/Doors/DRL coding BEFORE any $3B write!
        BcmStockBackupBlob bak{};
        bak.magic  = 0x42434D42UL;
        bak.bcmTx  = 0x242U;
        bak.bcmDid = 0x08U;

        const uint8_t r08[2] = {0x1AU, 0x08U};
        const uint8_t r41[2] = {0x1AU, 0x41U};
        if (g_dongle.transceiveHwIsotp(bus, 0x242U, 0x642U, r08, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            bak.bcmLen = static_cast<uint8_t>(min<uint16_t>(8U, rxLen - 2U));
            memcpy(bak.bcmData, &rx[2], bak.bcmLen);
        } else if (g_dongle.transceiveHwIsotp(bus, tx, rxId, r41, 2U, rx, sizeof(rx), rxLen, 700U) &&
                   rxLen >= 4U && rx[0] == 0x5AU) {
            bak.bcmDid = 0x41U;
            bak.bcmLen = static_cast<uint8_t>(min<uint16_t>(8U, rxLen - 2U));
            memcpy(bak.bcmData, &rx[2], bak.bcmLen);
        }

        const uint8_t r04[2] = {0x1AU, 0x04U};
        if (g_dongle.transceiveHwIsotp(bus, 0x24FU, 0x64FU, r04, 2U, rx, sizeof(rx), rxLen, 550U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            bak.uec04Valid = 1U;
            bak.uec04Byte  = rx[2];
        }

        const uint8_t r62[2] = {0x1AU, 0x62U};
        for (int d = 0; d < 4; ++d) {
            if (g_dongle.transceiveHwIsotp(bus, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U, r62, 2U, rx, sizeof(rx), rxLen, 450U) &&
                rxLen >= 3U && rx[0] == 0x5AU) {
                bak.doorLen[d] = static_cast<uint8_t>(min<uint16_t>(4U, rxLen - 2U));
                memcpy(bak.doorData[d], &rx[2], bak.doorLen[d]);
            }
        }
        bak.pin8Twice = s_v25.bcmBase.pin8TwiceLock ? 1U : 0U;
        bak.pin8Dice  = s_v25.bcmBase.pin8DiceMode;

        // Persist stock backup ONCE if not already on SD so [Restore Stock] always restores true factory state
        if (boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
            if (!SD_MMC.exists("/GUNKYstuff"))         (void)SD_MMC.mkdir("/GUNKYstuff");
            if (!SD_MMC.exists("/GUNKYstuff/BACKUPS")) (void)SD_MMC.mkdir("/GUNKYstuff/BACKUPS");
            if (!SD_MMC.exists(kBcmStockBakPath) && (bak.bcmLen > 0U || bak.uec04Valid != 0U)) {
                fs::File bf = SD_MMC.open(kBcmStockBakPath, FILE_WRITE);
                if (bf) {
                    (void)boardHalSdWriteChunked(bf, reinterpret_cast<const uint8_t*>(&bak), sizeof(bak));
                    bf.flush();
                    bf.close();
                }
            }
        }

        uint32_t wrCnt = 0U;
        if (bak.bcmLen > 0U) {
            uint8_t bcmCfg[10]{0x3BU, bak.bcmDid};
            memcpy(&bcmCfg[2], bak.bcmData, bak.bcmLen);
            if (bak.bcmDid == 0x08U) {
                if (s_v25.bcmStaged.euFobWindows)  bcmCfg[2] |= 0x04U; else bcmCfg[2] &= static_cast<uint8_t>(~0x04U);
                if (s_v25.bcmStaged.speedAutoLock) bcmCfg[2] |= 0x10U; else bcmCfg[2] &= static_cast<uint8_t>(~0x10U);
            } else {
                if (s_v25.bcmStaged.speedAutoLock) bcmCfg[2] |= 0x01U; else bcmCfg[2] &= static_cast<uint8_t>(~0x01U);
                if (s_v25.bcmStaged.euFobWindows && bak.bcmLen >= 2U) bcmCfg[3] |= 0x04U;
                else if (bak.bcmLen >= 2U) bcmCfg[3] &= static_cast<uint8_t>(~0x04U);
            }
            (void)unlockModule27Handheld(bus, bak.bcmTx, bak.bcmTx + 0x400U, 0x0342U);
            if (g_dongle.transceiveHwIsotp(bus, bak.bcmTx, bak.bcmTx + 0x400U,
                                           bcmCfg, static_cast<uint16_t>(2U + bak.bcmLen), rx, sizeof(rx), rxLen, 900U) &&
                rxLen >= 1U && rx[0] == 0x7BU) {
                wrCnt++;
            }
        }

        if (bak.uec04Valid) {
            const uint8_t new04 = static_cast<uint8_t>((bak.uec04Byte & 0xFCU) | (s_v25.bcmStaged.drlMode & 0x03U));
            const uint8_t pdu04[3] = {0x3BU, 0x04U, new04};
            (void)unlockModule27Handheld(bus, 0x24FU, 0x64FU, 0xFF00U);
            if (g_dongle.transceiveHwIsotp(bus, 0x24FU, 0x64FU, pdu04, 3U, rx, sizeof(rx), rxLen, 800U) &&
                rxLen >= 1U && rx[0] == 0x7BU) {
                wrCnt++;
            }
        }

        for (int d = 0; d < 4; ++d) {
            if (bak.doorLen[d] > 0U) {
                uint8_t dPdu[6]{0x3BU, 0x62U};
                memcpy(&dPdu[2], bak.doorData[d], bak.doorLen[d]);
                if (s_v25.bcmStaged.doorAntiPinch) {
                    if (dPdu[2] == 0U) dPdu[2] = 0x01U;
                } else {
                    memset(&dPdu[2], 0, bak.doorLen[d]);
                }
                (void)unlockModule27Handheld(bus, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U, 0x0339U);
                if (g_dongle.transceiveHwIsotp(bus, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U,
                                               dPdu, static_cast<uint16_t>(2U + bak.doorLen[d]), rx, sizeof(rx), rxLen, 700U) &&
                    rxLen >= 1U && rx[0] == 0x7BU) {
                    wrCnt++;
                }
            }
        }

        if (wrCnt == 0U) {
            toastMsg("BCM/DOORS $3B APPLY REJECTED");
            return;
        }
        s_v25.bcmBase = s_v25.bcmStaged;
        toastMsg("SD BACKED UP + APPLIED BCM & DOORS");
        return;
    }

    GunkModOptionBlock blk{};
    if (subMod == 0) {
        const CimExtraOpts& c = s_v25.cimStaged;
        const uint8_t effUp = (c.mautoMode == CIM_MAUTO_UI_OFF) ? CIM_WBTN_OFF : c.upBtn;
        const uint8_t effDn = (c.mautoMode == CIM_MAUTO_UI_OFF) ? CIM_WBTN_OFF : c.dnBtn;
        if (effUp != CIM_WBTN_OFF && effUp == effDn) {
            toastMsg("UPSHIFT & DOWNSHIFT MUST DIFFER");
            return;
        }
        const uint8_t effMute = (c.mautoMode == CIM_MAUTO_UI_FULLTIME)
                                    ? CIM_MAUTO_MUTE_ALWAYS
                                    : CIM_MAUTO_MUTE_MGATE_AUTO;
        blk = makeDefaultCimOptionBlock(c.comfortOn, c.comfortFlash, 0U, true, true,
                                        effUp, effDn, effMute,
                                        c.noIcm, false, c.tcmTrigger, c.tcmChime,
                                        c.sclDelete);
    } else if (subMod == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        const uint8_t vreg = (u.drlVoltIdx >= 4U) ? GUNK_VREG_DC_100_LOCK
                           : ((u.nightVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6);
        blk = gunk_fw::makeUecOptionBlock(u.cornerMode != 0U, 28U, true, 25U, true,
                                          u.bulbMode, u.bulbMode, u.bulbMode, vreg);
        blk.param7 = static_cast<uint8_t>(u.nightVoltIdx & 0x03U);
        blk.param8 = static_cast<uint8_t>((u.cornerMode & 0x03U) | ((u.drlVoltIdx & 0x07U) << 2U) | 0x80U);
        finalizeGunkOptionBlock(blk, kGunkModIdUec,
                                (u.cornerMode != 0U) || (u.bulbMode != 0U) || (vreg != 0U));
    } else if (subMod == 2) {
        const RecExtraOpts& r = s_v25.recStaged;
        const uint8_t vreg = (r.rearVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6;
        blk = gunk_fw::makeRecOptionBlock(r.chmsl3xTap, 3U, 0U, 6U,
                                          r.bulbMode, r.bulbMode, vreg, r.panicStrobe);
        blk.param7 = static_cast<uint8_t>((r.rearVoltIdx & 0x03U) | 0x80U);
        finalizeGunkOptionBlock(blk, kGunkModIdRec,
                                r.chmsl3xTap || r.panicStrobe || (r.bulbMode != 0U) || (vreg != 0U));
    } else {
        blk = encodeAcc2StageOptionBlock(s_v25.accStaged);
    }

    const uint32_t t0 = millis();
    s_v25.flashWriteActive = true;
    flashFlightBeginJob("EXTRA_3B_APPLY", bus, tx, "apply_f7_opt");
    if (!unlockModule27Handheld(bus, tx, rxId, (subMod == 0) ? 0x0365U : 0xFF00U)) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "27_unlock_failed");
        toastMsg("$27 SECURITY UNLOCK FAILED");
        return;
    }
    uint8_t req3B[18]{};
    req3B[0] = 0x3BU;
    req3B[1] = kGunkOptDid;
    memcpy(&req3B[2], &blk, 16U);
    if (handheldIsotpTransceive(bus, tx, rxId, req3B, 18U, rx, sizeof(rx), rxLen, 900U) &&
        rxLen >= 2U && rx[0] == 0x7BU) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(true, "applied_f7_ok");
        if (gIdx >= 0) s_v25.gunked[gIdx] = true;
        if (subMod == 0)      { s_v25.cimBase = s_v25.cimStaged; s_v25.cimSyncedOnce = true; }
        else if (subMod == 1) { s_v25.uecBase = s_v25.uecStaged; }
        else if (subMod == 2) { s_v25.recBase = s_v25.recStaged; }
        else if (subMod == 3) { s_v25.accBase = s_v25.accStaged; }

        char ok[60];
        snprintf(ok, sizeof(ok), "APPLIED TO %s (%lu ms)",
                 (subMod == 0) ? "CIM" : ((subMod == 1) ? "UEC" : ((subMod == 2) ? "REC" : "ACC")),
                 static_cast<unsigned long>(millis() - t0));
        toastMsg(ok);
    } else {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "3b_f7_rejected");
        toastMsg("REJECTED - GUNK THIS MODULE FIRST");
    }
}

void refreshIskVaultCache() {
    s_v25.vaultCount = iskVaultLoadAll(s_v25.vaultEntries, 24U);
    if (s_v25.iskSourceIdx > static_cast<int>(s_v25.vaultCount)) {
        s_v25.iskSourceIdx = 0;
    }
}

// Card 1 Worker: Read & Backup 512 B 93LC66A + Key Slot Viewer + Auto-Append known_isks.json
void jobReadCim93Lc66Viewer(int) {
    ensure5IskDefaults();
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Reading 93LC66A & Key Slots...");
    uint8_t plain512[512]{};
    Cim93Lc66::Report rep{};
    char vinBuf[18]{};
    char savedPath[128]{};
    if (!readLiveCim512AndSaveBackup(vinBuf, plain512, rep, savedPath, sizeof(savedPath))) {
        toastMsg("CIM 93LC66A READ FAILED - CHECK KEY ON");
        return;
    }
    strncpy(s_v25.viewerVin, vinBuf, sizeof(s_v25.viewerVin) - 1U);
    s_v25.viewerNativeCnt = (rep.keyCount <= 5U) ? rep.keyCount : 5U;
    memcpy(s_v25.viewerNativeIds, rep.keyIds, sizeof(s_v25.viewerNativeIds));
    const char* leaf = strrchr(savedPath, '/');
    strncpy(s_v25.viewerBakName, leaf ? (leaf + 1) : savedPath, sizeof(s_v25.viewerBakName) - 1U);
    s_v25.viewerVaultSaved = true;
    s_v25.viewerLoaded     = true;

    Cim5IskSlot slots[4]{};
    if (readLive5IskSlotsFromCim(slots)) {
        memcpy(s_v25.base5Isk, slots, sizeof(slots));
        if (!gunkV245HasUnsaved5IskChanges()) {
            memcpy(s_v25.staged5Isk, slots, sizeof(slots));
        }
        s_v25.slots5IskRead = true;
    }
    refreshIskVaultCache();
    toastMsg("93LC66A SAVED + ISK VAULT UPDATED");
}

// Card 2 Worker: [Read Key in Ignition] (Live 32-bit IDE + Lock State + known_isks.json Match -> Staged Only!)
void jobReadKeyInIgnition(int) {
    ensure5IskDefaults();
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Reading key in ISM 125 kHz coil...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    refreshIskVaultCache();

    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t reqVin[2] = {0x1AU, 0x90U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqVin, 2U, rx, sizeof(rx), rxLen, 700U) &&
        rxLen >= 19U && rx[0] == 0x5AU) {
        memcpy(s_v25.viewerVin, &rx[2], 17U);
        s_v25.viewerVin[17] = '\0';
    }

    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
        toastMsg("CIM $27 UNLOCK FAILED - CHECK KEY IN ISM");
        return;
    }

    // 1. Live 32-bit Hitag2 Page-0 Transponder IDE @ SRAM 0x0909..0x090C (little-endian -> big-endian)
    uint8_t rawIdeLe[4]{};
    uint8_t ideBe[4]{};
    const bool gotIde = readCim23SlicePbus(0x100909UL, 4U, rawIdeLe);
    if (gotIde) {
        ideBe[0] = rawIdeLe[3];
        ideBe[1] = rawIdeLe[2];
        ideBe[2] = rawIdeLe[1];
        ideBe[3] = rawIdeLe[0];
    }

    // 2. Virgin MIKRON check @ SRAM 0x0919..0x091E + $1A 10 immobilizer status
    uint8_t keyBuf6[6]{};
    bool sawMikron = false;
    if (readCim23SlicePbus(0x100919UL, 6U, keyBuf6)) {
        static constexpr uint8_t kMikron[6] = {0x4DU, 0x49U, 0x4BU, 0x52U, 0x4FU, 0x4EU};
        sawMikron = (memcmp(keyBuf6, kMikron, 6U) == 0);
        memset(keyBuf6, 0, sizeof(keyBuf6));
    }
    uint8_t immoSt1 = 0U;
    const uint8_t req10[2] = {0x1AU, 0x10U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, req10, 2U, rx, sizeof(rx), rxLen, 600U) &&
        rxLen >= 4U && rx[0] == 0x5AU) {
        immoSt1 = rx[3];
    }

    // 3. Read native key IDEs (0x101352..0x101366, 21 B)
    uint8_t rec08Slice[21]{};
    if (readCim23SlicePbus(0x101352UL, 21U, rec08Slice)) {
        memcpy(s_v25.viewerNativeIds, rec08Slice, 20U);
        s_v25.viewerNativeCnt = (rec08Slice[20] <= 5U) ? rec08Slice[20] : 5U;
    }

    // 4. Read live Gunk 5-ISK secondary slots ($1A F8 + $1A F9) if not yet dirty
    Cim5IskSlot live5[4]{};
    if (readLive5IskSlotsFromCim(live5)) {
        const bool wasDirty = gunkV245HasUnsaved5IskChanges();
        memcpy(s_v25.base5Isk, live5, sizeof(live5));
        if (!wasDirty) {
            memcpy(s_v25.staged5Isk, live5, sizeof(live5));
        }
        s_v25.slots5IskRead = true;
    }

    memcpy(s_v25.probeIde, ideBe, 4U);
    s_v25.probeSlotNum    = 0U;
    s_v25.probeVaultMatch = -1;

    if (!gotIde || !iskVaultIsIdeNonBlank(ideBe)) {
        s_v25.probeKind = IGN_KEY_NO_TRANSP;
        strcpy(s_v25.probeSummary, "NO KEY DETECTED IN ISM COIL");
        toastMsg("INSERT KEY INTO IGNITION & RETRY");
        return;
    }

    for (uint8_t s = 0U; s < s_v25.viewerNativeCnt && s < 5U; ++s) {
        if (memcmp(ideBe, s_v25.viewerNativeIds[s], 4U) == 0) {
            s_v25.probeKind    = IGN_KEY_NATIVE_CAR;
            s_v25.probeSlotNum = static_cast<uint8_t>(s + 1U);
            snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                     (s == 0U) ? "NATIVE KEY #1 [PROTECTED]" : "NATIVE CAR KEY #%u",
                     static_cast<unsigned>(s + 1U));
            toastMsg(s_v25.probeSummary);
            return;
        }
    }

    for (uint8_t i = 0U; i < 4U; ++i) {
        if (isCim5IskSlotPopulated(s_v25.base5Isk[i]) &&
            memcmp(ideBe, s_v25.base5Isk[i].ide, 4U) == 0) {
            s_v25.probeKind    = IGN_KEY_GUNK_5ISK;
            s_v25.probeSlotNum = static_cast<uint8_t>(i + 2U);
            snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                     "ALREADY IN GUNK 5-ISK SLOT #%u", static_cast<unsigned>(i + 2U));
            toastMsg(s_v25.probeSummary);
            return;
        }
    }

    if (sawMikron || ((immoSt1 & 0x20U) != 0U)) {
        s_v25.probeKind = IGN_KEY_VIRGIN;
        strcpy(s_v25.probeSummary, "VIRGIN KEY - TAP MARRY SPARE KEY");
        toastMsg("VIRGIN KEY DETECTED - READY TO MARRY");
        return;
    }

    // Foreign Saab key! Pick first empty Gunk 5-ISK slot (#2..#5) and check known_isks.json
    s_v25.probeKind = IGN_KEY_FOREIGN_SAAB;
    for (uint8_t i = 0U; i < 4U; ++i) {
        if (!isCim5IskSlotPopulated(s_v25.staged5Isk[i])) {
            s_v25.targetSlot2To5 = static_cast<uint8_t>(i + 2U);
            break;
        }
    }
    const int vmIdx = iskVaultMatchByIde(s_v25.vaultEntries, s_v25.vaultCount, ideBe);
    if (vmIdx >= 0) {
        s_v25.probeVaultMatch = vmIdx;
        s_v25.iskSourceIdx    = vmIdx;
        Cim5IskSlot& dst = s_v25.staged5Isk[s_v25.targetSlot2To5 - 2U];
        memcpy(dst.ide, ideBe, 4U);
        memcpy(dst.isk, s_v25.vaultEntries[vmIdx].isk6, 6U);
        snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                 "VAULT MATCH %.8s -> STAGED #%u",
                 s_v25.vaultEntries[vmIdx].vin,
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg("MATCHED KNOWN_ISKS.JSON -> STAGED (TAP SAVE)");
    } else {
        snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                 "OTHER SAAB KEY -> PICK ISK FOR #%u",
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg("FOREIGN SAAB KEY - SELECT DONOR ISK & STAGE");
    }
}

// Card 2 Worker: Write staged 4 x 10B (32-bit IDE + 48-bit ISK) Slots #2..#5 via $3B F8 + $3B F9 ONLY after modal confirm!
void jobApplyConfirmed5IskSlots(int) {
    ensure5IskDefaults();
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Writing Gunk 5-ISK Slots #2..#5...");
    s_v25.flashWriteActive = true;
    flashFlightBeginJob("CIM_5ISK_WRITE", GD_BUS_PBUS_500K, 0x245U, "write_f8_f9");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "27_unlock_failed");
        toastMsg("CIM $27 SECURITY UNLOCK FAILED");
        return;
    }

    uint8_t reqF8[22]{}, reqF9[22]{}, rx[48]{};
    uint16_t rxLen = 0U;
    reqF8[0] = 0x3BU;
    reqF8[1] = kGunk5IskDidLo;
    memcpy(&reqF8[2], &s_v25.staged5Isk[0], 20U);

    reqF9[0] = 0x3BU;
    reqF9[1] = kGunk5IskDidHi;
    memcpy(&reqF9[2], &s_v25.staged5Isk[2], 20U);

    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqF8, 22U, rx, sizeof(rx), rxLen, 900U) ||
        rxLen < 2U || rx[0] != 0x7BU ||
        !handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqF9, 22U, rx, sizeof(rx), rxLen, 900U) ||
        rxLen < 2U || rx[0] != 0x7BU) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "3b_f8_f9_rejected");
        toastMsg("$3B F8/F9 REJECTED - GUNK CIM FIRST!");
        return;
    }

    // Readback-verify $1A F8 + $1A F9
    Cim5IskSlot verifySlots[4]{};
    if (!readLive5IskSlotsFromCim(verifySlots) ||
        memcmp(verifySlots, s_v25.staged5Isk, sizeof(verifySlots)) != 0) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "5isk_verify_mismatch");
        toastMsg("5-ISK READBACK VERIFY MISMATCH");
        return;
    }
    s_v25.flashWriteActive = false;
    flashFlightEndJob(true, "5isk_saved_ok");

    memcpy(s_v25.base5Isk, s_v25.staged5Isk, sizeof(s_v25.base5Isk));
    s_v25.slots5IskRead = true;

    // Persist 40 B slot snapshot to /GUNKYstuff/ISK_VAULT/cim_<VIN>_5isk_slots.bin on SD
    if (boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
        if (!SD_MMC.exists("/GUNKYstuff"))    (void)SD_MMC.mkdir("/GUNKYstuff");
        if (!SD_MMC.exists(kGunkIskVaultDir)) (void)SD_MMC.mkdir(kGunkIskVaultDir);
        char sp[96]{};
        snprintf(sp, sizeof(sp), "%s/cim_%s_5isk_slots.bin",
                 kGunkIskVaultDir, s_v25.viewerVin[0] ? s_v25.viewerVin : "CAR");
        fs::File sf = SD_MMC.open(sp, FILE_WRITE);
        if (sf) {
            (void)boardHalSdWriteChunked(sf, reinterpret_cast<const uint8_t*>(s_v25.base5Isk), sizeof(s_v25.base5Isk));
            sf.flush();
            sf.close();
        }
    }
    toastMsg("5-ISK SLOTS #2..#5 SAVED & VERIFIED!");
}

// Card 4 Worker: [Clear Old Stored SCL Fault Codes] ($14 / $A4 on 03_CIM 0x245)
void jobClearOldSclFaults(int) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U) {
        toastMsg("STOP ENGINE (RPM == 0) FIRST");
        return;
    }
    setStatusMsg("Clearing old stored SCL fault codes...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t req14[1] = {0x14U};
    const uint8_t reqA4[1] = {0xA4U};
    const bool ok14 = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, req14, 1U, rx, sizeof(rx), rxLen, 800U) &&
                      rxLen >= 1U && rx[0] == 0x54U;
    const bool okA4 = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqA4, 1U, rx, sizeof(rx), rxLen, 800U) &&
                      rxLen >= 1U && rx[0] == 0xE4U;
    if (!ok14 && !okA4) {
        strcpy(s_v25.sclClearStatus, "NO RESPONSE ON 0x245");
        toastMsg("03_CIM NO RESPONSE - CHECK KEY ON");
        return;
    }
    strcpy(s_v25.sclClearStatus, "CLEARED (0 OLD SCL FAULTS)");
    toastMsg("OLD STORED SCL FAULT CODES CLEARED");
}

void jobSdmAirbagReadOrClear(int doClear) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (doClear) {
        if (s_v25.sdmCrashB0051) {
            toastMsg("BLOCKED: B0051 CRASH LATCHED!");
            return;
        }
        if (ls.liveRpm > 0U) {
            toastMsg("BLOCKED: STOP ENGINE (RPM==0)");
            return;
        }
        if (!ls.ignKeyOn && !g_dongle.isBenchOverrideEnabled()) {
            toastMsg("TURN IGNITION ON (RPM==0)");
            return;
        }
    }

    setStatusMsg(doClear ? "CLEARING NON-CRASH SRS..." : "READING SDM 0x250 OHMS...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    const uint16_t kSdmTxs[3] = {0x250U, 0x24CU, 0x257U};
    uint16_t activeTx = 0;
    for (uint16_t cand : kSdmTxs) {
        if (readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xC1U, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn)) ||
            readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xCBU, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn))) {
            activeTx = cand;
            break;
        }
    }
    if (activeTx == 0U) {
        s_v25.sdmScanned = true;
        s_v25.sdmOnline  = false;
        toastMsg("SDM 0x250 OFFLINE - CHECK KEY ON");
        return;
    }
    s_v25.sdmOnline = true;
    s_v25.sdmTxId   = activeTx;

    uint8_t rx[128]{};
    uint16_t rxLen = 0;
    if (doClear) {
        const uint8_t r14[1] = {0x14U};
        (void)g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, r14, 1U, rx, sizeof(rx), rxLen, 900U);
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    s_v25.sdmDtcCount   = 0;
    s_v25.sdmCrashB0051 = false;
    const uint8_t req18[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, req18, 4U, rx, sizeof(rx), rxLen, 800U) &&
        rxLen >= 2U && rx[0] == 0x58U) {
        const uint8_t cnt = rx[1];
        for (uint8_t i = 0; i < cnt && (2U + i * 3U + 2U) < rxLen && s_v25.sdmDtcCount < 8U; ++i) {
            const uint16_t raw = (static_cast<uint16_t>(rx[2U + i * 3U]) << 8) | rx[3U + i * 3U];
            if (raw == 0U) continue;
            s_v25.sdmDtcs[s_v25.sdmDtcCount]   = raw;
            s_v25.sdmDtcSym[s_v25.sdmDtcCount] = rx[4U + i * 3U];
            s_v25.sdmDtcCount++;
            if (raw == 0x8051U || raw == 0x8052U || raw == 0x8053U) {
                s_v25.sdmCrashB0051 = true;
            }
        }
    }

    memset(s_v25.sdmOhmValid, 0, sizeof(s_v25.sdmOhmValid));
    const uint8_t req21[2] = {0x21U, 0x01U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, req21, 2U, rx, sizeof(rx), rxLen, 750U) &&
        rxLen >= 12U && rx[0] == 0x61U) {
        for (int s = 0; s < 10 && (2 + s) < static_cast<int>(rxLen); ++s) {
            const uint8_t v = rx[2 + s];
            if (v > 0U && v < 0xFEU) {
                s_v25.sdmOhms[s]     = static_cast<float>(v) * 0.10f;
                s_v25.sdmOhmValid[s] = true;
            }
        }
    } else {
        for (int s = 0; s < 10; ++s) {
            const uint8_t r22[3] = {0x22U, 0x25U, static_cast<uint8_t>(0x01U + s)};
            if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, r22, 3U, rx, sizeof(rx), rxLen, 350U) &&
                rxLen >= 4U && rx[0] == 0x62U && rx[3] > 0U && rx[3] < 0xFEU) {
                s_v25.sdmOhms[s]     = static_cast<float>(rx[3]) * 0.10f;
                s_v25.sdmOhmValid[s] = true;
            }
        }
    }

    s_v25.sdmScanned = true;
    if (s_v25.sdmCrashB0051) {
        toastMsg("B0051 CRASH LATCHED - NO CLEAR!");
    } else if (doClear && s_v25.sdmDtcCount == 0U) {
        toastMsg("SRS LIGHT CLEARED (0 DTCs)");
    } else {
        char msg[56];
        snprintf(msg, sizeof(msg), "SDM 0x%03X: %u DTC(s) READ", activeTx, s_v25.sdmDtcCount);
        toastMsg(msg);
    }
}

uint8_t stepPlainWheelBtn(uint8_t cur, uint8_t avoid) {
    constexpr size_t kN = sizeof(kHandheldWheelBtnOrder) / sizeof(kHandheldWheelBtnOrder[0]);
    size_t curIdx = 0U;
    for (size_t i = 0U; i < kN; ++i) {
        if (kHandheldWheelBtnOrder[i] == cur) { curIdx = i; break; }
    }
    for (size_t step = 1U; step <= kN; ++step) {
        const uint8_t cand = kHandheldWheelBtnOrder[(curIdx + step) % kN];
        if (cand == CIM_WBTN_OFF || cand != avoid) return cand;
    }
    return CIM_WBTN_OFF;
}

void pushRow(GunkV245MenuRowOut* outRows, int& n, int maxRows,
             const char* lbl, const char* val,
             bool act = false, bool info = false, bool sub = false,
             bool stepper = false, bool swatch = false, uint32_t swCol = 0U) {
    if (n >= maxRows) return;
    if (outRows) {
        memset(&outRows[n], 0, sizeof(outRows[n]));
        strncpy(outRows[n].label, lbl ? lbl : "", sizeof(outRows[n].label) - 1U);
        strncpy(outRows[n].value, val ? val : "", sizeof(outRows[n].value) - 1U);
        outRows[n].isAction   = act;
        outRows[n].isInfoOnly = info;
        outRows[n].hasSubmenu = sub;
        outRows[n].isStepper  = stepper;
        outRows[n].isSwatch   = swatch;
        outRows[n].swatchCol  = swCol;
    }
    n++;
}

} // namespace

void gunkV245SweepPostFlashTransientUCodes(uint32_t settleMs) {
    if (!g_dongle.isConnected()) return;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U) return;

    const uint8_t f20Ext[8] = {0xFEU, 0x01U, 0x20U, 0, 0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, f20Ext, 8U, false);
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f20Ext, 8U, false);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    vTaskDelay(pdMS_TO_TICKS(settleMs));

    struct Neighbor { uint8_t bus; uint16_t tx; };
    static constexpr Neighbor kNeighbors[] = {
        {GD_BUS_PBUS_500K,  0x7E0U}, {GD_BUS_PBUS_500K,  0x7E1U},
        {GD_BUS_PBUS_500K,  0x243U}, {GD_BUS_PBUS_500K,  0x244U},
        {GD_BUS_PBUS_500K,  0x245U}, {GD_BUS_IBUS_SWCAN, 0x242U},
        {GD_BUS_IBUS_SWCAN, 0x245U}, {GD_BUS_IBUS_SWCAN, 0x246U},
        {GD_BUS_IBUS_SWCAN, 0x247U}, {GD_BUS_IBUS_SWCAN, 0x249U},
        {GD_BUS_IBUS_SWCAN, 0x24FU},
    };
    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t req18[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
    const uint8_t clr14[1] = {0x14U};

    for (const auto& nb : kNeighbors) {
        const uint16_t rxId = (nb.tx >= 0x7E0U) ? (nb.tx + 8U) : (nb.tx + 0x400U);
        if (!handheldIsotpTransceive(nb.bus, nb.tx, rxId, req18, 4U, rx, sizeof(rx), rxLen, 320U) ||
            rxLen < 5U || rx[0] != 0x58U || rx[1] == 0U) {
            continue;
        }
        bool onlyTransientU = true;
        for (uint8_t i = 0; i < rx[1] && (2U + i * 3U + 1U) < rxLen; ++i) {
            const uint16_t code = (static_cast<uint16_t>(rx[2U + i * 3U]) << 8) | rx[3U + i * 3U];
            if (code != 0U && !(code >= 0xC105U && code <= 0xC14FU)) {
                onlyTransientU = false;
                break;
            }
        }
        if (onlyTransientU) {
            (void)handheldIsotpTransceive(nb.bus, nb.tx, rxId, clr14, 1U, rx, sizeof(rx), rxLen, 450U);
        }
    }
}

bool gunkV245IsWorkerBusy() { return s_v25.busy; }
bool gunkV245IsFlashWriteActive() { return s_v25.flashWriteActive; }
const char* gunkV245StatusLine() { return s_v25.status; }
void gunkV245SetBootResetStatus(const char* msg) {
    if (msg && msg[0]) {
        setStatusMsg(msg);
    }
}

// =============================================================================
// 1. GUNK MODULES (SCR_GUNK_MODULES_V25 — USB-C / BLE BLKX Staged + 12V Maintainer + 512B Auto-Backup)
// =============================================================================
int gunkV245BuildModulesRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool usbOk      = g_dongle.isUsbConnected();
    const bool bleStageOk = !usbOk && ls.bleConnected && gdBlkxStageFlashReady();

    char linkVal[28];
    if (usbOk) {
        if (ls.vbatMv > 0U) snprintf(linkVal, sizeof(linkVal), "USB %.1fV", static_cast<double>(ls.vbatMv) * 0.001);
        else                strcpy(linkVal, "USB-C OK");
    } else if (bleStageOk) {
        strcpy(linkVal, "BLE STAGED OK");
    } else if (ls.bleConnected) {
        strcpy(linkVal, "BLE BLOCKED");
    } else {
        strcpy(linkVal, "PLUG USB-C");
    }

    pushRow(outRows, n, maxRows, "Dongle Link & >=10.7V Gate", linkVal, false, true, false, false, true,
            (usbOk || bleStageOk) ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "12V Maintainer & Auto-Backup", s_v25.tenderConfirmed ? "ARMED" : "TAP ARM", true);
    pushRow(outRows, n, maxRows, "Check Car & Module Status", s_v25.busy ? "BUSY" : "SCAN", true);
    pushRow(outRows, n, maxRows, "Gunk 03_CIM (Unplugged-SCL ON)", s_v25.gunked[0] ? "GUNK v2.6" : "FLASH", true);
    for (int i = 1; i < 4; ++i) {
        char lbl[40], val[28];
        snprintf(lbl, sizeof(lbl), "Gunk %s (%s)", kModShort[i], s_v25.oemSw[i]);
        snprintf(val, sizeof(val), "%s", s_v25.gunked[i] ? "GUNK v2.6" : "STOCK");
        pushRow(outRows, n, maxRows, lbl, val, true);
    }
    pushRow(outRows, n, maxRows, "Gunk All Un-Gunked Modules", "1-PASS", true);
    pushRow(outRows, n, maxRows, "Status", s_v25.status, false, true);
    return n;
}

void gunkV245ActivateModulesRow(int rowIdx) {
    if (rowIdx == 1)      { s_v25.tenderConfirmed = !s_v25.tenderConfirmed; icm2UiMarkAllDirty(); }
    else if (rowIdx == 2) runAsyncJob(jobCheckCarModules, 0);
    else if (rowIdx == 3) runAsyncJob(jobFlashModuleOrAll, 0);
    else if (rowIdx >= 4 && rowIdx <= 6) runAsyncJob(jobFlashModuleOrAll, rowIdx - 3);
    else if (rowIdx == 7) runAsyncJob(jobFlashModuleOrAll, -1);
}

// =============================================================================
// 2. EXTRA FACTORY GUNK (Per-Module Submenus & STRICT STAGED-APPLY — ZERO Auto-Writes!)
// =============================================================================
int gunkV245GetActiveExtraSubMod() { return s_v25.activeSub; }
void gunkV245SetActiveExtraSubMod(int modIdx) {
    if (modIdx >= 0 && modIdx <= 4) s_v25.activeSub = modIdx;
}

const char* gunkV245ExtraSubScreenTitle() {
    switch (s_v25.activeSub) {
        case 0:  return "CIM - COLUMN & IGN";
        case 1:  return "UEC - FRONT LIGHTS";
        case 2:  return "REC - REAR LIGHTS";
        case 3:  return "ACC - CLIMATE";
        default: return "BCM & DOORS";
    }
}

bool gunkV245HasUnsavedExtraChanges(int modIdx) {
    if (modIdx < 0) {
        for (int i = 0; i < 5; ++i) {
            if (gunkV245HasUnsavedExtraChanges(i)) return true;
        }
        return false;
    }
    switch (modIdx) {
        case 0:  return s_v25.cimStaged != s_v25.cimBase;
        case 1:  return s_v25.uecStaged != s_v25.uecBase;
        case 2:  return s_v25.recStaged != s_v25.recBase;
        case 3:  return s_v25.accStaged != s_v25.accBase;
        default:
            return isHandheldEffectiveOgPin8()
                       ? !s_v25.bcmStaged.eqOgPin8(s_v25.bcmBase)
                       : !s_v25.bcmStaged.eq9440(s_v25.bcmBase);
    }
}

bool gunkV245IsExtraModStepperRow(int rowIdx) {
    if (s_v25.activeSub != 3) return false;
    return rowIdx == 4 || rowIdx == 5 || rowIdx == 12 || rowIdx == 13 || rowIdx == 14;
}

void gunkV245StepExtraModRow(int rowIdx, int delta) {
    if (s_v25.activeSub != 3) return;
    Acc2StageConfig& a = s_v25.accStaged;
    const bool useF = isHandheldTempUnitFahrenheit();
    const int dir = (delta >= 0) ? +1 : -1;
    auto wrapU8 = [&](uint8_t cur, uint8_t cnt) -> uint8_t {
        int next = (static_cast<int>(cur) + dir) % static_cast<int>(cnt);
        if (next < 0) next += static_cast<int>(cnt);
        return static_cast<uint8_t>(next);
    };
    switch (rowIdx) {
        case 4:  a.stage1TempCode = stepAccCabinTempCode(a.stage1TempCode, dir, useF); break;
        case 5:  a.stage1Fan      = wrapU8(a.stage1Fan, 9U); break;
        case 12: a.coolantTargetC = stepAccCoolantTargetC(a.coolantTargetC, dir, useF); break;
        case 13: a.stage2TempCode = stepAccCabinTempCode(a.stage2TempCode, dir, useF); break;
        case 14: a.stage2Fan      = wrapU8(a.stage2Fan, 10U); break;
        default: return;
    }
    icm2UiMarkAllDirty();
}

int gunkV245BuildExtraHubRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    static constexpr const char* kTitles[5] = {
        "1. CIM - Column & Ignition",
        "2. UEC - Front Lighting",
        "3. REC - Rear Lighting",
        "4. ACC - Climate",
        "5. BCM & Doors"
    };
    const int gIdxMap[5] = {0, 2, 1, 3, -1};
    for (int i = 0; i < 5; ++i) {
        const bool dirty = gunkV245HasUnsavedExtraChanges(i);
        const int gi = gIdxMap[i];
        const char* badge = dirty ? "UNSAVED" : ((gi >= 0 && s_v25.gunked[gi]) ? "GUNKED" : "OPEN");
        pushRow(outRows, n, maxRows, kTitles[i], badge, false, false, true);
    }
    return n;
}

int gunkV245BuildExtraModRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    const int sub = s_v25.activeSub;
    const bool dirty = gunkV245HasUnsavedExtraChanges(sub);

    if (sub == 0) {
        const CimExtraOpts& c = s_v25.cimStaged;
        pushRow(outRows, n, maxRows,
                dirty ? "UNSAVED CHANGES (Staged)" : "Safe to Unplug 6-Pin SCL",
                dirty ? "UNSAVED" : (c.sclDelete ? "1ST-INSERT OK" : "STOCK SCL"),
                false, true, false, false, true,
                dirty ? kColAmberSwatch : kColGreenSwatch);
        pushRow(outRows, n, maxRows, "[READ CURRENT]", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Unplugged-SCL Delete", c.sclDelete ? "ON (Default)" : "OFF");
        pushRow(outRows, n, maxRows, "Steering-Wheel MAUTO", kMautoModeNames[c.mautoMode % 3U]);
        pushRow(outRows, n, maxRows, "Upshift (+)", cimWheelBtnPlainLabelA(c.upBtn));
        pushRow(outRows, n, maxRows, "Downshift (-)", cimWheelBtnPlainLabelA(c.dnBtn));
        pushRow(outRows, n, maxRows, "Detect Wheel Button Press",
                s_v25.detectForDown ? "FOR DOWN (-)" : "FOR UP (+)", true);
        pushRow(outRows, n, maxRows, "Sport / Winter TCM Trigger", kTcmTriggerNames[c.tcmTrigger % 4U]);
        pushRow(outRows, n, maxRows, "Sport / Winter Chime", c.tcmChime ? "ON" : "OFF");
        char blVal[16];
        if (!c.comfortOn) strcpy(blVal, "OFF");
        else              snprintf(blVal, sizeof(blVal), "%ux", static_cast<unsigned>(c.comfortFlash));
        pushRow(outRows, n, maxRows, "Comfort Turn-Signal Blinkers", blVal);
        pushRow(outRows, n, maxRows, "No-ICM Radio Delete", c.noIcm ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "[APPLY TO CIM]", dirty ? "UNSAVED*" : "APPLY", true);
        return n;
    }

    pushRow(outRows, n, maxRows,
            dirty ? "UNSAVED CHANGES (Staged)" : "Staged Module Settings",
            dirty ? "UNSAVED" : "SYNCED",
            false, true, false, false, true,
            dirty ? kColAmberSwatch : kColGreenSwatch);

    if (sub == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        pushRow(outRows, n, maxRows, "[READ CURRENT]", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Cornering Fogs (<28 mph)", kUecCornerNames[u.cornerMode % 3U]);
        pushRow(outRows, n, maxRows, "Front Bulb Mode", kBulbNames[u.bulbMode % 3U]);
        pushRow(outRows, n, maxRows, "Front Night Voltage", kNightVoltNames[u.nightVoltIdx % 4U]);
        pushRow(outRows, n, maxRows, "Daytime DRL Saver", kDrlVoltNames[u.drlVoltIdx % 5U]);
        pushRow(outRows, n, maxRows, "[APPLY TO UEC]", dirty ? "UNSAVED*" : "APPLY", true);
    } else if (sub == 2) {
        const RecExtraOpts& r = s_v25.recStaged;
        pushRow(outRows, n, maxRows, "[READ CURRENT]", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "3x CHMSL Tap Pulse", r.chmsl3xTap ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Emergency Panic-Brake Strobe", r.panicStrobe ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Rear Bulb Mode", kBulbNames[r.bulbMode % 3U]);
        pushRow(outRows, n, maxRows, "Rear Voltage Saver", kNightVoltNames[r.rearVoltIdx % 4U]);
        pushRow(outRows, n, maxRows, "[APPLY TO REC]", dirty ? "UNSAVED*" : "APPLY", true);
    } else if (sub == 3) {
        const Acc2StageConfig& a = s_v25.accStaged;
        const bool useF = isHandheldTempUnitFahrenheit();
        const bool effOn = a.masterEnable && (a.enableStage1Cold || a.enableStage2Warm);

        auto fmtCabinCompact = [&](uint8_t code, bool isStg2, char* out, size_t cap) {
            if (code == 0U) {
                strncpy(out, "Keep", cap - 1U);
                out[cap - 1U] = '\0';
            } else {
                formatAccCabinTempA(code, useF, isStg2, out, cap);
            }
        };

        char t1Val[20]{}, t2Val[20]{}, cltVal[20]{};
        fmtCabinCompact(a.stage1TempCode, false, t1Val, sizeof(t1Val));
        fmtCabinCompact(a.stage2TempCode, true,  t2Val, sizeof(t2Val));
        formatAccCoolantTargetA(a.coolantTargetC, useF, cltVal, sizeof(cltVal));

        const char* doorLbl = (a.winDoorMask == 0x01U) ? "Driver"
                            : ((a.winDoorMask == 0x0FU) ? "All 4" : "Front L+R");

        pushRow(outRows, n, maxRows, "[READ CURRENT]", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "ACC Start Override (Replaces Auto)", effOn ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "--- WHEN CAR STARTS (>900 RPM, Cold) ---", "", false, true);
        pushRow(outRows, n, maxRows, "Start Cabin Temp", t1Val, false, false, false, true);
        pushRow(outRows, n, maxRows, "Start Fan Speed", kAccFanLabels[a.stage1Fan <= 8U ? a.stage1Fan : 8U], false, false, false, true);
        pushRow(outRows, n, maxRows, "Start Airflow", kAccAirflowLabels[a.stage1Airflow % 7U]);
        pushRow(outRows, n, maxRows, "Start A/C", kAccAcLabels[a.stage1Ac % 3U]);
        pushRow(outRows, n, maxRows, "Start Recirc", kAccRecircLabels[a.stage1Recirc % 3U]);
        pushRow(outRows, n, maxRows, "Start Rear Defrost", a.stage1RearDefrost ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Start Heated Seats", kAccSeat1Labels[a.stage1SeatHeat % 4U]);
        pushRow(outRows, n, maxRows, "--- WHEN COOLANT HITS TARGET ---", "", false, true);
        pushRow(outRows, n, maxRows, "Warmup Coolant Target", cltVal, false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Cabin Temp", t2Val, false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Fan Speed", kAccFanLabels[a.stage2Fan <= 9U ? a.stage2Fan : 9U], false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Airflow", kAccAirflowLabels[a.stage2Airflow % 7U]);
        pushRow(outRows, n, maxRows, "Warm A/C", kAccAcLabels[a.stage2Ac % 3U]);
        pushRow(outRows, n, maxRows, "Warm Rear Defrost", kAccRdefLabels[a.stage2RearDefrost % 3U]);
        pushRow(outRows, n, maxRows, "Warmup Window Roll-Down", kAccWinLabels[a.winMode % 5U]);
        pushRow(outRows, n, maxRows, "Target Windows", doorLbl);
        pushRow(outRows, n, maxRows, "Window Speed Gate", a.parkedOnlyWindows ? "Parked 0 mph" : "<15 mph");
        pushRow(outRows, n, maxRows, "Physical Panel Touch Cancels", a.touchToCancel ? "ON (Recommended)" : "OFF");
        pushRow(outRows, n, maxRows, "[APPLY TO ACC]", dirty ? "UNSAVED*" : "APPLY", true);
    } else {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        const bool effOg = isHandheldEffectiveOgPin8();
        const char* platVal = (s_v25.bcmPlatMode == 0U)
                                  ? (effOg ? "Auto: OG 9-3/9-5 Pin-8" : "Auto: 03-11 9-3 (9440)")
                                  : ((s_v25.bcmPlatMode == 1U) ? "03-11 9-3 (9440)" : "98-02 9-3/98-10 9-5 Pin-8");
        pushRow(outRows, n, maxRows, "Vehicle Platform", platVal);
        pushRow(outRows, n, maxRows, "[READ CURRENT]", s_v25.busy ? "WAIT" : "READ", true);
        if (!effOg) {
            // 2003-2011 9-3 (9440 / YS3F): Pin-8 TWICE & Pin-8 DICE are COMPLETELY HIDDEN!
            pushRow(outRows, n, maxRows, "Auto Speed-Lock (>12 km/h)", b.speedAutoLock ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Fob Comfort Windows", b.euFobWindows ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Anti-Pinch Calibration", b.doorAntiPinch ? "ON (4 Doors)" : "OFF");
            pushRow(outRows, n, maxRows, "DRL Mode", kDrlModeNames[b.drlMode % 3U]);
            pushRow(outRows, n, maxRows, "[Restore Stock]", "SD UNDO", true);
            pushRow(outRows, n, maxRows, "[APPLY TO BCM]", dirty ? "UNSAVED*" : "APPLY", true);
        } else {
            // 98-02 OG 9-3 / 98-10 OG 9-5 (Pin-8): ONLY Pin-8 TWICE & DICE rows shown; 9440 GMLAN CAN rows hidden!
            pushRow(outRows, n, maxRows, "Pin-8 TWICE Speed-Lock", b.pin8TwiceLock ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Pin-8 DICE Chirp & Seats", kPin8DiceNames[b.pin8DiceMode % 3U]);
            pushRow(outRows, n, maxRows, "[Restore Stock]", "SD UNDO", true);
            pushRow(outRows, n, maxRows, "[APPLY TO TWICE/DICE]", dirty ? "UNSAVED*" : "APPLY", true);
        }
    }
    return n;
}

// STRICT STAGED-APPLY: mutates RAM ONLY; sets outWantApplyConfirmModal=true ONLY when user taps [APPLY TO ...]
bool gunkV245ActivateExtraModRow(int rowIdx, bool& outWantApplyConfirmModal) {
    outWantApplyConfirmModal = false;
    const int sub = s_v25.activeSub;
    if (rowIdx == 0) return false;
    if (sub != 4 && rowIdx == 1) {
        runAsyncJob(jobReadExtraModSettings, sub);
        return true;
    }

    if (sub == 0) {
        CimExtraOpts& c = s_v25.cimStaged;
        if (rowIdx == 2) {
            c.sclDelete = !c.sclDelete;
            setStatusMsg(c.sclDelete ? "Staged: Safe to unplug 6-pin SCL (1st-insert unlock)"
                                     : "Staged: Stock 6-pin SCL required");
        } else if (rowIdx == 3) {
            c.mautoMode = static_cast<uint8_t>((c.mautoMode + 1U) % 3U);
            if (c.mautoMode != CIM_MAUTO_UI_OFF && c.upBtn == CIM_WBTN_OFF && c.dnBtn == CIM_WBTN_OFF) {
                c.upBtn = CIM_WBTN_SEEK_UP;
                c.dnBtn = CIM_WBTN_SEEK_DN;
            }
        } else if (rowIdx == 4) {
            c.upBtn = stepPlainWheelBtn(c.upBtn, c.dnBtn);
            s_v25.detectForDown = false;
            if (c.upBtn != CIM_WBTN_OFF && c.mautoMode == CIM_MAUTO_UI_OFF) {
                c.mautoMode = CIM_MAUTO_UI_ACTIVE_MGATE;
            }
        } else if (rowIdx == 5) {
            c.dnBtn = stepPlainWheelBtn(c.dnBtn, c.upBtn);
            s_v25.detectForDown = true;
            if (c.dnBtn != CIM_WBTN_OFF && c.mautoMode == CIM_MAUTO_UI_OFF) {
                c.mautoMode = CIM_MAUTO_UI_ACTIVE_MGATE;
            }
        } else if (rowIdx == 6) {
            runAsyncJob(jobDetectWheelButtonReadOnly, s_v25.detectForDown ? 1 : 0);
            return true;
        } else if (rowIdx == 7) {
            c.tcmTrigger = static_cast<uint8_t>((c.tcmTrigger + 1U) % 4U);
        } else if (rowIdx == 8) {
            c.tcmChime = !c.tcmChime;
        } else if (rowIdx == 9) {
            if (!c.comfortOn)                 { c.comfortOn = true;  c.comfortFlash = 3U; }
            else if (c.comfortFlash == 3U)    { c.comfortFlash = 4U; }
            else if (c.comfortFlash == 4U)    { c.comfortFlash = 5U; }
            else                              { c.comfortOn = false; }
        } else if (rowIdx == 10) {
            c.noIcm = !c.noIcm;
        } else if (rowIdx == 11) {
            outWantApplyConfirmModal = true;
            return true;
        }
    } else if (sub == 1) {
        UecExtraOpts& u = s_v25.uecStaged;
        if (rowIdx == 2)      u.cornerMode   = static_cast<uint8_t>((u.cornerMode + 1U) % 3U);
        else if (rowIdx == 3) {
            u.bulbMode = static_cast<uint8_t>((u.bulbMode + 1U) % 3U);
            setStatusMsg((u.bulbMode == 1U) ? "Staged Smart LED: Cold-Strobe OFF + ~75mA Dead-Bulb ON"
                       : ((u.bulbMode == 2U) ? "Staged Full LED: All Open-Load Checks OFF"
                                             : "Staged Stock Halogen"));
        }
        else if (rowIdx == 4) u.nightVoltIdx = static_cast<uint8_t>((u.nightVoltIdx + 1U) % 4U);
        else if (rowIdx == 5) u.drlVoltIdx   = static_cast<uint8_t>((u.drlVoltIdx + 1U) % 5U);
        else if (rowIdx == 6) { outWantApplyConfirmModal = true; return true; }
    } else if (sub == 2) {
        RecExtraOpts& r = s_v25.recStaged;
        if (rowIdx == 2)      r.chmsl3xTap  = !r.chmsl3xTap;
        else if (rowIdx == 3) r.panicStrobe = !r.panicStrobe;
        else if (rowIdx == 4) r.bulbMode    = static_cast<uint8_t>((r.bulbMode + 1U) % 3U);
        else if (rowIdx == 5) r.rearVoltIdx = static_cast<uint8_t>((r.rearVoltIdx + 1U) % 4U);
        else if (rowIdx == 6) { outWantApplyConfirmModal = true; return true; }
    } else if (sub == 3) {
        Acc2StageConfig& a = s_v25.accStaged;
        if (rowIdx == 3 || rowIdx == 11) return false;
        if (gunkV245IsExtraModStepperRow(rowIdx)) {
            gunkV245StepExtraModRow(rowIdx, +1);
            return true;
        }
        switch (rowIdx) {
            case 2: {
                const bool curOn = a.masterEnable && (a.enableStage1Cold || a.enableStage2Warm);
                a.masterEnable = !curOn;
                if (a.masterEnable) {
                    a.enableStage1Cold = true;
                    a.enableStage2Warm = true;
                }
                break;
            }
            case 6:  a.stage1Airflow     = static_cast<uint8_t>((a.stage1Airflow + 1U) % 7U); break;
            case 7:  a.stage1Ac          = static_cast<uint8_t>((a.stage1Ac + 1U) % 3U); break;
            case 8:  a.stage1Recirc      = static_cast<uint8_t>((a.stage1Recirc + 1U) % 3U); break;
            case 9:  a.stage1RearDefrost = a.stage1RearDefrost ? 0U : 1U; break;
            case 10: a.stage1SeatHeat    = static_cast<uint8_t>((a.stage1SeatHeat + 1U) % 4U); break;
            case 15: a.stage2Airflow     = static_cast<uint8_t>((a.stage2Airflow + 1U) % 7U); break;
            case 16: a.stage2Ac          = static_cast<uint8_t>((a.stage2Ac + 1U) % 3U); break;
            case 17: a.stage2RearDefrost = static_cast<uint8_t>((a.stage2RearDefrost + 1U) % 3U); break;
            case 18: a.winMode           = static_cast<uint8_t>((a.winMode + 1U) % 5U); break;
            case 19:
                a.winDoorMask = (a.winDoorMask == 0x01U) ? 0x03U
                              : ((a.winDoorMask == 0x03U) ? 0x0FU : 0x01U);
                break;
            case 20: a.parkedOnlyWindows = !a.parkedOnlyWindows; break;
            case 21: a.touchToCancel     = !a.touchToCancel; break;
            case 22: outWantApplyConfirmModal = true; return true;
            default: break;
        }
    } else {
        BcmExtraOpts& b = s_v25.bcmStaged;
        const bool effOg = isHandheldEffectiveOgPin8();
        if (rowIdx == 1) {
            s_v25.bcmPlatMode = static_cast<uint8_t>((s_v25.bcmPlatMode + 1U) % 3U);
        } else if (rowIdx == 2) {
            runAsyncJob(jobReadExtraModSettings, 4);
            return true;
        } else if (!effOg) {
            if (rowIdx == 3)      b.speedAutoLock = !b.speedAutoLock;
            else if (rowIdx == 4) b.euFobWindows  = !b.euFobWindows;
            else if (rowIdx == 5) b.doorAntiPinch = !b.doorAntiPinch;
            else if (rowIdx == 6) b.drlMode       = static_cast<uint8_t>((b.drlMode + 1U) % 3U);
            else if (rowIdx == 7) { runAsyncJob(jobRestoreStockBcmSettings, 0); return true; }
            else if (rowIdx == 8) { outWantApplyConfirmModal = true; return true; }
        } else {
            if (rowIdx == 3)      b.pin8TwiceLock = !b.pin8TwiceLock;
            else if (rowIdx == 4) b.pin8DiceMode  = static_cast<uint8_t>((b.pin8DiceMode + 1U) % 3U);
            else if (rowIdx == 5) { runAsyncJob(jobRestoreStockBcmSettings, 0); return true; }
            else if (rowIdx == 6) { outWantApplyConfirmModal = true; return true; }
        }
    }
    icm2UiMarkAllDirty();
    return true;
}

void gunkV245FormatExtraApplyConfirm(char* outSubtitle, size_t subCap,
                                     char* outQuestion, size_t qCap,
                                     char* outDetail, size_t detCap) {
    const int sub = s_v25.activeSub;
    if (sub == 0) {
        const CimExtraOpts& c = s_v25.cimStaged;
        snprintf(outSubtitle, subCap, "APPLY STAGED SETTINGS TO CIM?");
        char mautoTxt[40];
        if (c.mautoMode == CIM_MAUTO_UI_OFF) {
            strcpy(mautoTxt, "MAUTO:OFF");
        } else {
            snprintf(mautoTxt, sizeof(mautoTxt), "%s(%s/%s)",
                     (c.mautoMode == CIM_MAUTO_UI_FULLTIME) ? "FullTime" : "M-Gate",
                     cimWheelBtnPlainLabelA(c.upBtn),
                     cimWheelBtnPlainLabelA(c.dnBtn));
        }
        snprintf(outQuestion, qCap, "SCL:%s | %s",
                 c.sclDelete ? "ON" : "OFF", mautoTxt);
        char blTxt[12];
        if (!c.comfortOn) strcpy(blTxt, "OFF");
        else snprintf(blTxt, sizeof(blTxt), "%ux", static_cast<unsigned>(c.comfortFlash));
        static constexpr const char* kShortTrig[4] = {"OFF", "Fog2x=S", "Fog2x/3x", "Cruise"};
        snprintf(outDetail, detCap, "TCM:%s(Chime:%s) | Blink:%s | NoICM:%s",
                 kShortTrig[c.tcmTrigger % 4U],
                 c.tcmChime ? "ON" : "OFF",
                 blTxt,
                 c.noIcm ? "ON" : "OFF");
    } else if (sub == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        snprintf(outSubtitle, subCap, "APPLY STAGED SETTINGS TO UEC?");
        snprintf(outQuestion, qCap, "Corner:%s | %s",
                 kUecCornerNames[u.cornerMode % 3U], kBulbNames[u.bulbMode % 3U]);
        snprintf(outDetail, detCap, "Night:%s | DRL:%s",
                 kNightVoltNames[u.nightVoltIdx % 4U], kDrlVoltNames[u.drlVoltIdx % 5U]);
    } else if (sub == 2) {
        const RecExtraOpts& r = s_v25.recStaged;
        snprintf(outSubtitle, subCap, "APPLY STAGED SETTINGS TO REC?");
        snprintf(outQuestion, qCap, "3xCHMSL:%s | Panic:%s | %s",
                 r.chmsl3xTap ? "ON" : "OFF", r.panicStrobe ? "ON" : "OFF",
                 kBulbNames[r.bulbMode % 3U]);
        snprintf(outDetail, detCap, "Rear Voltage Saver: %s", kNightVoltNames[r.rearVoltIdx % 4U]);
    } else if (sub == 3) {
        const Acc2StageConfig& a = s_v25.accStaged;
        const bool useF = isHandheldTempUnitFahrenheit();
        char t1[16]{}, t2[16]{}, clt[16]{};
        formatAccCabinTempA(a.stage1TempCode, useF, false, t1, sizeof(t1));
        formatAccCabinTempA(a.stage2TempCode, useF, true,  t2, sizeof(t2));
        formatAccCoolantTargetA(a.coolantTargetC, useF, clt, sizeof(clt));
        const bool effOn = a.masterEnable && (a.enableStage1Cold || a.enableStage2Warm);
        snprintf(outSubtitle, subCap, "APPLY 2-STAGE ACC START ($3B F7)?");
        snprintf(outQuestion, qCap, "%s | Start:%s %s | @%s:%s",
                 effOn ? "ON" : "OFF",
                 t1, kAccFanLabels[a.stage1Fan <= 8U ? a.stage1Fan : 8U],
                 clt, kAccFanLabels[a.stage2Fan <= 9U ? a.stage2Fan : 9U]);
        snprintf(outDetail, detCap, "Warm:%s %s | Win:%s | TouchCancel:%s",
                 t2, kAccAirflowLabels[a.stage2Airflow % 7U],
                 kAccWinLabels[a.winMode % 5U],
                 a.touchToCancel ? "ON" : "OFF");
    } else {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        if (!isHandheldEffectiveOgPin8()) {
            snprintf(outSubtitle, subCap, "APPLY 9440 BCM & DOORS ($3B)?");
            snprintf(outQuestion, qCap, "AutoLock:%s | FobWin:%s | DRL:%s",
                     b.speedAutoLock ? "ON" : "OFF", b.euFobWindows ? "ON" : "OFF",
                     kDrlModeNames[b.drlMode % 3U]);
            snprintf(outDetail, detCap, "SD Backup | Doors 0x243/248/24A/24B:%s",
                     b.doorAntiPinch ? "ON" : "OFF");
        } else {
            snprintf(outSubtitle, subCap, "APPLY OG 9-3/9-5 PIN-8 TWICE/DICE?");
            snprintf(outQuestion, qCap, "TWICE Speed-Lock:%s | DICE:%s",
                     b.pin8TwiceLock ? "ON" : "OFF", kPin8DiceNames[b.pin8DiceMode % 3U]);
            snprintf(outDetail, detCap, "98-02 OG 9-3 / 98-10 OG 9-5 K-Line Pin-8");
        }
    }
}

void gunkV245ExecuteConfirmedExtraApply() {
    runAsyncJob(jobApplyConfirmedExtraModSettings, s_v25.activeSub);
}

int gunkV245BuildExtraOptionsRows(GunkV245MenuRowOut* outRows, int maxRows) {
    return gunkV245BuildExtraHubRows(outRows, maxRows);
}

void gunkV245ActivateExtraOptionsRow(int rowIdx) {
    if (rowIdx >= 0 && rowIdx < 5) {
        s_v25.activeSub = rowIdx;
    }
}

// =============================================================================
// 3. CIM & KEYS: 93LC66A BACKUP & KEY SLOT VIEWER (Key #1 Permanently Protected)
// =============================================================================
int gunkV245BuildCimKeyViewerRows(GunkV245MenuRowOut* outRows, int maxRows) {
    ensure5IskDefaults();
    int n = 0;
    pushRow(outRows, n, maxRows, "Backup 93LC66A & Read Key Slots", s_v25.busy ? "WAIT" : "512B+VAULT", true);
    pushRow(outRows, n, maxRows, "Chassis VIN", s_v25.viewerLoaded ? s_v25.viewerVin : "TAP READ ABOVE", false, true);

    char vVal[28];
    if (s_v25.viewerVaultSaved) {
        snprintf(vVal, sizeof(vVal), "%u CAR(S) IN JSON", static_cast<unsigned>(s_v25.vaultCount ? s_v25.vaultCount : 1U));
    } else {
        strcpy(vVal, "known_isks.json");
    }
    pushRow(outRows, n, maxRows, "SD ISK Vault (/ISK_VAULT/)", vVal, false, true);

    for (uint8_t s = 0U; s < 5U; ++s) {
        char lbl[40], val[28];
        if (s == 0U) {
            strcpy(lbl, "Key #1 (Primary Master)");
            if (s_v25.viewerLoaded && s_v25.viewerNativeCnt >= 1U) {
                snprintf(val, sizeof(val), "%02X%02X%02X%02X [SAFE]",
                         s_v25.viewerNativeIds[0][0], s_v25.viewerNativeIds[0][1],
                         s_v25.viewerNativeIds[0][2], s_v25.viewerNativeIds[0][3]);
            } else {
                strcpy(val, "PROTECTED");
            }
        } else {
            snprintf(lbl, sizeof(lbl), "Native 93LC66A Slot #%u", static_cast<unsigned>(s + 1U));
            if (s_v25.viewerLoaded && s < s_v25.viewerNativeCnt && iskVaultIsIdeNonBlank(s_v25.viewerNativeIds[s])) {
                snprintf(val, sizeof(val), "%02X %02X %02X %02X",
                         s_v25.viewerNativeIds[s][0], s_v25.viewerNativeIds[s][1],
                         s_v25.viewerNativeIds[s][2], s_v25.viewerNativeIds[s][3]);
            } else {
                strcpy(val, s_v25.viewerLoaded ? "EMPTY" : "--");
            }
        }
        pushRow(outRows, n, maxRows, lbl, val, false, true);
    }

    for (uint8_t i = 0U; i < 4U; ++i) {
        char lbl[40], val[28];
        snprintf(lbl, sizeof(lbl), "Gunk 5-ISK Shared Slot #%u", static_cast<unsigned>(i + 2U));
        if (s_v25.slots5IskRead && isCim5IskSlotPopulated(s_v25.base5Isk[i])) {
            snprintf(val, sizeof(val), "IDE %02X%02X%02X%02X",
                     s_v25.base5Isk[i].ide[0], s_v25.base5Isk[i].ide[1],
                     s_v25.base5Isk[i].ide[2], s_v25.base5Isk[i].ide[3]);
        } else {
            strcpy(val, s_v25.slots5IskRead ? "EMPTY" : "READ FIRST");
        }
        pushRow(outRows, n, maxRows, lbl, val, false, true);
    }

    pushRow(outRows, n, maxRows, "Full Master Backup (512B + 179K)", "WIZARD", false, false, true);
    return n;
}

void gunkV245ActivateCimKeyViewerRow(int rowIdx, bool& outOpenMasterBackupWiz) {
    outOpenMasterBackupWiz = false;
    if (rowIdx == 0) {
        runAsyncJob(jobReadCim93Lc66Viewer, 0);
    } else if (rowIdx == 12) {
        outOpenMasterBackupWiz = true;
    }
}

// =============================================================================
// 4. CIM & KEYS: 5-ISK MULTI-CAR KEY SHARING & [READ KEY IN IGNITION]
// =============================================================================
bool gunkV245HasUnsaved5IskChanges() {
    ensure5IskDefaults();
    return memcmp(s_v25.staged5Isk, s_v25.base5Isk, sizeof(s_v25.base5Isk)) != 0;
}

bool isManual5IskSourceSelected() {
    return (s_v25.vaultCount == 0U) || (s_v25.iskSourceIdx >= static_cast<int>(s_v25.vaultCount));
}

bool gunkV245IsCim5IskStepperRow(int rowIdx) {
    if (!isManual5IskSourceSelected()) return false;
    return (rowIdx >= 6 && rowIdx <= 11);
}

int gunkV245BuildCim5IskRows(GunkV245MenuRowOut* outRows, int maxRows) {
    ensure5IskDefaults();
    int n = 0;
    const bool dirty = gunkV245HasUnsaved5IskChanges();

    pushRow(outRows, n, maxRows, "Read Key in Ignition", s_v25.busy ? "READING..." : "READ KEY", true);

    char ideVal[28];
    if (s_v25.probeKind == IGN_KEY_NONE) {
        strcpy(ideVal, "INSERT KEY");
    } else if (s_v25.probeKind == IGN_KEY_NO_TRANSP) {
        strcpy(ideVal, "NO TRANSP");
    } else {
        snprintf(ideVal, sizeof(ideVal), "%02X %02X %02X %02X",
                 s_v25.probeIde[0], s_v25.probeIde[1], s_v25.probeIde[2], s_v25.probeIde[3]);
    }
    pushRow(outRows, n, maxRows, s_v25.probeSummary, ideVal, false, true, false, false, true,
            (s_v25.probeKind == IGN_KEY_VIRGIN || s_v25.probeKind == IGN_KEY_NATIVE_CAR) ? kColGreenSwatch : kColAmberSwatch);

    pushRow(outRows, n, maxRows, "Marry Virgin Spare Key Wizard",
            (s_v25.probeKind == IGN_KEY_VIRGIN) ? "READY!" : "VIRGIN KEY", false, false, true);

    pushRow(outRows, n, maxRows, "Key #1 (This Car Master)", "PROTECTED", false, true);

    char slotVal[20];
    snprintf(slotVal, sizeof(slotVal), "Slot #%u", static_cast<unsigned>(s_v25.targetSlot2To5));
    pushRow(outRows, n, maxRows, "Target Gunk 5-ISK Slot", slotVal);

    char srcVal[28];
    if (isManual5IskSourceSelected()) {
        strcpy(srcVal, "MANUAL 6B ISK");
    } else {
        const char* v = s_v25.vaultEntries[s_v25.iskSourceIdx].vin;
        const size_t vl = strlen(v);
        snprintf(srcVal, sizeof(srcVal), "VIN *%s", (vl > 8U) ? (v + vl - 8U) : v);
    }
    pushRow(outRows, n, maxRows, "Donor ISK Source", srcVal);

    if (isManual5IskSourceSelected()) {
        for (int b = 0; b < 6; ++b) {
            char bl[32], bv[16];
            snprintf(bl, sizeof(bl), "Manual ISK Byte %d", b + 1);
            snprintf(bv, sizeof(bv), "0x%02X", static_cast<unsigned>(s_v25.manualIsk6[b]));
            pushRow(outRows, n, maxRows, bl, bv, false, false, false, true);
        }
    }

    char stgLbl[40];
    snprintf(stgLbl, sizeof(stgLbl), "Stage Key + ISK -> Slot #%u", static_cast<unsigned>(s_v25.targetSlot2To5));
    pushRow(outRows, n, maxRows, stgLbl, "STAGE", true);

    char clrLbl[40];
    snprintf(clrLbl, sizeof(clrLbl), "Clear Staged Slot #%u", static_cast<unsigned>(s_v25.targetSlot2To5));
    pushRow(outRows, n, maxRows, clrLbl, "CLEAR", true);

    for (uint8_t i = 0U; i < 4U; ++i) {
        char sl[36], sv[28];
        snprintf(sl, sizeof(sl), "Gunk 5-ISK Slot #%u", static_cast<unsigned>(i + 2U));
        const bool pop = isCim5IskSlotPopulated(s_v25.staged5Isk[i]);
        const bool chg = (memcmp(&s_v25.staged5Isk[i], &s_v25.base5Isk[i], sizeof(Cim5IskSlot)) != 0);
        if (pop) {
            snprintf(sv, sizeof(sv), "%02X%02X%02X%02X%s",
                     s_v25.staged5Isk[i].ide[0], s_v25.staged5Isk[i].ide[1],
                     s_v25.staged5Isk[i].ide[2], s_v25.staged5Isk[i].ide[3],
                     chg ? "*" : "");
        } else {
            snprintf(sv, sizeof(sv), "%s", chg ? "EMPTY*" : "EMPTY");
        }
        pushRow(outRows, n, maxRows, sl, sv, false, true);
    }

    pushRow(outRows, n, maxRows, "SAVE & APPLY TO GUNK CIM", dirty ? "UNSAVED*" : "APPLY", true);
    return n;
}

void gunkV245StepCim5IskRow(int rowIdx, int delta) {
    if (!gunkV245IsCim5IskStepperRow(rowIdx)) return;
    const int b = rowIdx - 6;
    if (b >= 0 && b < 6) {
        s_v25.manualIsk6[b] = static_cast<uint8_t>((static_cast<int>(s_v25.manualIsk6[b]) + delta) & 0xFF);
        icm2UiMarkAllDirty();
    }
}

void gunkV245ActivateCim5IskRow(int rowIdx, bool& outWantApply5IskModal, bool& outOpenVirginKeyWiz) {
    ensure5IskDefaults();
    outWantApply5IskModal = false;
    outOpenVirginKeyWiz   = false;

    if (rowIdx == 0) {
        runAsyncJob(jobReadKeyInIgnition, 0);
        return;
    }
    if (rowIdx == 2) {
        outOpenVirginKeyWiz = true;
        return;
    }
    if (rowIdx == 4) {
        s_v25.targetSlot2To5 = (s_v25.targetSlot2To5 >= 5U) ? 2U : static_cast<uint8_t>(s_v25.targetSlot2To5 + 1U);
        icm2UiMarkAllDirty();
        return;
    }
    if (rowIdx == 5) {
        refreshIskVaultCache();
        const int totalChoices = static_cast<int>(s_v25.vaultCount) + 1; // +1 for MANUAL 6B ISK
        s_v25.iskSourceIdx = (s_v25.iskSourceIdx + 1) % totalChoices;
        icm2UiMarkAllDirty();
        return;
    }

    const int stageIdx = isManual5IskSourceSelected() ? 12 : 6;
    const int clearIdx = stageIdx + 1;
    const int applyIdx = stageIdx + 6;

    if (gunkV245IsCim5IskStepperRow(rowIdx)) {
        gunkV245StepCim5IskRow(rowIdx, +1);
        return;
    }

    if (rowIdx == stageIdx) {
        // Stage (32-bit IDE + 48-bit ISK) in RAM ONLY — zero CAN writes until [SAVE & APPLY TO GUNK CIM]!
        uint8_t useIde[4]{};
        bool haveIde = iskVaultIsIdeNonBlank(s_v25.probeIde) && (s_v25.probeKind != IGN_KEY_NATIVE_CAR);
        if (haveIde) {
            memcpy(useIde, s_v25.probeIde, 4U);
        } else if (!isManual5IskSourceSelected() && s_v25.vaultEntries[s_v25.iskSourceIdx].keyCount > 0U) {
            memcpy(useIde, s_v25.vaultEntries[s_v25.iskSourceIdx].keyIds[0], 4U);
            haveIde = iskVaultIsIdeNonBlank(useIde);
        }
        if (!haveIde) {
            toastMsg("INSERT FOREIGN KEY & TAP [READ KEY] FIRST");
            return;
        }
        const uint8_t* srcIsk = isManual5IskSourceSelected()
                                    ? s_v25.manualIsk6
                                    : s_v25.vaultEntries[s_v25.iskSourceIdx].isk6;
        if (!iskVaultIsIskNonBlank(srcIsk)) {
            toastMsg("ISK CANNOT BE ALL 0x00 OR 0xFF");
            return;
        }
        Cim5IskSlot& dst = s_v25.staged5Isk[s_v25.targetSlot2To5 - 2U];
        memcpy(dst.ide, useIde, 4U);
        memcpy(dst.isk, srcIsk, 6U);
        char msg[60];
        snprintf(msg, sizeof(msg), "STAGED SLOT #%u (TAP SAVE & APPLY)",
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg(msg);
        return;
    }

    if (rowIdx == clearIdx) {
        Cim5IskSlot& dst = s_v25.staged5Isk[s_v25.targetSlot2To5 - 2U];
        memset(dst.ide, 0xFF, 4U);
        memset(dst.isk, 0xFF, 6U);
        char msg[60];
        snprintf(msg, sizeof(msg), "CLEARED SLOT #%u IN RAM (TAP SAVE)",
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg(msg);
        return;
    }

    if (rowIdx == applyIdx) {
        outWantApply5IskModal = true;
    }
}

void gunkV245Format5IskConfirm(char* outSubtitle, size_t subCap,
                               char* outQuestion, size_t qCap,
                               char* outDetail, size_t detCap) {
    ensure5IskDefaults();
    snprintf(outSubtitle, subCap, "SAVE & APPLY 5-ISK SLOTS?");
    int activeCnt = 0;
    int lastSlot = 2;
    for (int i = 0; i < 4; ++i) {
        if (isCim5IskSlotPopulated(s_v25.staged5Isk[i])) {
            activeCnt++;
            lastSlot = i + 2;
        }
    }
    if (activeCnt > 0) {
        const Cim5IskSlot& s = s_v25.staged5Isk[lastSlot - 2];
        snprintf(outQuestion, qCap, "%d Shared Key(s) | #%d IDE %02X%02X%02X%02X",
                 activeCnt, lastSlot, s.ide[0], s.ide[1], s.ide[2], s.ide[3]);
    } else {
        snprintf(outQuestion, qCap, "Clear Secondary 5-ISK Slots #2..#5?");
    }
    snprintf(outDetail, detCap, "Key #1 & 512B 93LC66A remain 100%% untouched");
}

void gunkV245ExecuteConfirmed5IskApply() {
    runAsyncJob(jobApplyConfirmed5IskSlots, 0);
}

// =============================================================================
// 5. CIM & KEYS: UNPLUGGED-SCL STATUS & CLEAR OLD STORED SCL FAULT CODES
// =============================================================================
int gunkV245BuildCimSclStatusRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    pushRow(outRows, n, maxRows, "Unplugged-SCL Delete", "AUTO ON WHEN GUNKED", false, true, false, false, true, kColGreenSwatch);
    pushRow(outRows, n, maxRows, "6-Pin SCL Connector", "SAFE TO UNPLUG", false, true);
    pushRow(outRows, n, maxRows, "Open: Gunk Modules -> Gunk CIM", s_v25.gunked[0] ? "GUNK v2.6" : "OPEN", false, false, true);
    pushRow(outRows, n, maxRows, "Clear Old Stored SCL Fault Codes", s_v25.busy ? "WAIT" : "CLEAR DTCs", true);
    pushRow(outRows, n, maxRows, "Fault Clear Status", s_v25.sclClearStatus, false, true);
    return n;
}

void gunkV245ActivateCimSclStatusRow(int rowIdx, bool& outJumpToGunkModules) {
    outJumpToGunkModules = false;
    if (rowIdx == 2) {
        outJumpToGunkModules = true;
    } else if (rowIdx == 3) {
        runAsyncJob(jobClearOldSclFaults, 0);
    }
}

// =============================================================================
// 6. SDM 0x250 AIRBAG SQUIB OHMS & NON-CRASH CLEAR
// =============================================================================
int gunkV245BuildSdmAirbagRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    pushRow(outRows, n, maxRows, "Read SDM Squib Ohms & DTCs", "0x250", true);
    pushRow(outRows, n, maxRows, "Clear Non-Crash SRS Light", s_v25.sdmCrashB0051 ? "LOCKED B0051" : "$14 CLEAR", true);

    if (!s_v25.sdmScanned) {
        pushRow(outRows, n, maxRows, "SDM Status", "TAP READ (IGN ON, RPM 0)", false, true);
        return n;
    }
    if (!s_v25.sdmOnline) {
        pushRow(outRows, n, maxRows, "SDM Status", "OFFLINE ON 33.3k I-BUS", false, true);
        return n;
    }

    char idVal[28];
    snprintf(idVal, sizeof(idVal), "0x%03X (%s)", s_v25.sdmTxId, s_v25.sdmSwPn);
    pushRow(outRows, n, maxRows, "SDM Module ID", idVal, false, true);

    if (s_v25.sdmCrashB0051) {
        pushRow(outRows, n, maxRows, "CRASH LATCHED (B0051)", "REPLACE SDM!", false, true);
    } else {
        char dtcVal[28];
        snprintf(dtcVal, sizeof(dtcVal), "%u DTC(s)", s_v25.sdmDtcCount);
        pushRow(outRows, n, maxRows, "Active SRS Faults", dtcVal, false, true);
    }

    for (uint8_t d = 0; d < s_v25.sdmDtcCount; ++d) {
        char cLbl[32], cVal[20];
        const uint16_t raw = s_v25.sdmDtcs[d];
        const char pfx = "PCBU"[(raw >> 14) & 3U];
        snprintf(cLbl, sizeof(cLbl), "DTC %c%04X-%02X", pfx, raw & 0x3FFFU, s_v25.sdmDtcSym[d]);
        snprintf(cVal, sizeof(cVal), (raw == 0x8051U) ? "CRASH!" : "LATCHED");
        pushRow(outRows, n, maxRows, cLbl, cVal, false, true);
    }

    for (int s = 0; s < 10; ++s) {
        char oVal[28];
        if (!s_v25.sdmOhmValid[s]) {
            snprintf(oVal, sizeof(oVal), "--");
        } else {
            const float r = s_v25.sdmOhms[s];
            const char* tag = (r > 4.5f) ? "OPEN!" : ((r < 1.3f) ? "SHORT!" : ((r >= 1.8f && r <= 3.6f) ? "OK" : "WARN"));
            snprintf(oVal, sizeof(oVal), "%.2f Ohms %s", static_cast<double>(r), tag);
        }
        pushRow(outRows, n, maxRows, kSquibLabels[s], oVal, false, true);
    }
    return n;
}

void gunkV245ActivateSdmAirbagRow(int rowIdx) {
    if (rowIdx == 0)      runAsyncJob(jobSdmAirbagReadOrClear, 0);
    else if (rowIdx == 1) runAsyncJob(jobSdmAirbagReadOrClear, 1);
}

// =============================================================================
// 7. OFFLINE GUNKSPS (LIVE $1A GATHER, CROSS-FLASH SHIELD & DIRECT BLKX FLASH)
// =============================================================================
namespace {

struct HandheldOfflineSpsState {
    bool                      gathered   = false;
    bool                      shieldOk   = false;
    gunk_vtis::GunkSpsCalMode calMode    = gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED;
    gunk_vtis::LiveEcuSpsInfo cimInfo{};
    uint8_t                   onlineCnt  = 0U;
    char                      shieldNote[32] = "TAP GATHER $1A";
} s_offlineSps;

void jobOfflineSpsGather(int) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("SPS: GATHERING LIVE $1A IDs...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());

    auto isotpCb = [](uint8_t bus, uint16_t txId, uint16_t rxId,
                      const uint8_t* txPdu, uint16_t txLen,
                      std::vector<uint8_t>& rxOut, uint8_t* outNrc, uint32_t timeoutMs) -> bool {
        rxOut.clear();
        if (outNrc) *outNrc = 0U;
        uint8_t rxBuf[128]{};
        uint16_t rxLen = 0U;
        if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs)) {
            return false;
        }
        rxOut.assign(rxBuf, rxBuf + rxLen);
        return true;
    };

    size_t targetCnt = 0U;
    const gunk_vtis::SpsTargetDef* targets = gunk_vtis::getSaab93SpsTargets(targetCnt);
    uint8_t online = 0U;
    gunk_vtis::LiveEcuSpsInfo cimInfo{};
    for (size_t i = 0U; i < targetCnt; ++i) {
        gunk_vtis::LiveEcuSpsInfo info{};
        if (gunk_vtis::gatherLiveEcuSpsInfo(targets[i], isotpCb, info)) {
            online++;
            if (i == 0U) cimInfo = info;
        }
    }

    const gunk_vtis::CrossFlashVerdict verd = gunk_vtis::evaluateCimCrossFlashShield(cimInfo);
    s_offlineSps.cimInfo   = cimInfo;
    s_offlineSps.onlineCnt = online;
    s_offlineSps.gathered  = true;
    s_offlineSps.shieldOk  = verd.allowed;
    if (!cimInfo.online) {
        strcpy(s_offlineSps.shieldNote, "03_CIM OFFLINE");
    } else if (verd.allowed) {
        strcpy(s_offlineSps.shieldNote, "12842079AA OK");
    } else if (cimInfo.sw_pn == 12821667UL) {
        strcpy(s_offlineSps.shieldNote, "BLOCK 12821667");
    } else {
        strcpy(s_offlineSps.shieldNote, "BLOCK 03-05 CIM");
    }

    // Zero-click Auto-SAS on working /tech2/gunk_tech2_work.bin whenever live VIN is read with key ON!
    if (cimInfo.online && cimInfo.ign_key_on && strlen(cimInfo.vin) == 17U) {
        if ((boardHalSdMounted() || boardHalReprobeSdNow())) {
            Spi2Guard guard(true);
            char workCard[64] = "";
            if (sasEnsureWorkingTech2CardNoLock(workCard, sizeof(workCard))) {
                uint8_t ssa714[gunk_vtis::kTech2SsaRecordBytes]{};
                if (sasReadSsaNoLock(workCard, ssa714)) {
                    gunk_vtis::SasGrantSummary sasSum{};
                    const bool granted = gunk_vtis::authorizeOfflineSsa714(
                        ssa714, cimInfo.vin,
                        [](uint16_t algo, uint16_t seed, uint16_t& outKey) -> bool {
                            char err[32]{};
                            return secVaultCalcSeedKey(seed, algo, outKey, err, sizeof(err)) && (seed == 0U || outKey != 0U);
                        },
                        nullptr, true, sasSum);
                    if (granted) {
                        File wf = SD.open(workCard, "r+");
                        if (wf && wf.size() >= (gunk_vtis::kTech2SsaOffset + sizeof(ssa714))) {
                            wf.seek(gunk_vtis::kTech2SsaOffset);
                            (void)wf.write(ssa714, sizeof(ssa714));
                            wf.flush();
                        }
                        if (wf) wf.close();
                    }
                }
            }
        }
    }

    char msg[60];
    snprintf(msg, sizeof(msg), "SPS: %u ECU(s) | %s", static_cast<unsigned>(online), s_offlineSps.shieldNote);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobOfflineSpsProgramCim(int) {
    if (!g_dongle.isCarConnectedNow()) { toastMsg("NOT CONNECTED TO CAR"); return; }
    if (!s_v25.tenderConfirmed) { toastMsg("ARM 12V MAINTAINER FIRST"); return; }

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);
    if (!explicitBench && ls.vbatMv < 10700U) {
        toastMsg("CONNECT 12V MAINTAINER (VBAT >= 10.7V)");
        return;
    }

    char vErr[64] = {};
    if (!secVaultSelfTest0365(vErr, sizeof(vErr))) {
        toastMsg("SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
        return;
    }

    std::vector<uint8_t> loader867, stock179k;
    if (!loadCimLoaderAndStockAppFromSd(loader867, stock179k)) {
        toastMsg("MISSING 12842079AA / MOD749 IN /GUNKYstuff/FLASHER");
        return;
    }

    gunk_vtis::ResolvedSpsCalibration cal{};
    cal.mode           = s_offlineSps.calMode;
    cal.target_tag     = "03_CIM";
    cal.target_app_pn  = 12842079UL;
    cal.alpha_code     = "AA";
    cal.loader_addr    = CIM_MOD749_LOADER_LOAD_ADDR;
    cal.loader_payload = std::move(loader867);
    cal.app_base_addr  = CIM_APP_FLASH_BASE_ADDR;
    if (s_offlineSps.calMode == gunk_vtis::GunkSpsCalMode::FACTORY_STOCK) {
        cal.app_payload = std::move(stock179k);
    } else {
        uint16_t crcs[3]{};
        std::wstring wErr;
        if (!cim_patches::buildDefaultGunkCim12842079(stock179k.data(), stock179k.size(), cal.app_payload, crcs, wErr, nullptr)) {
            toastMsg("SPS GUNK PATCH 3-BANK CRC FAILED");
            return;
        }
    }
    cal.three_bank_ok = gunk_vtis::verifyCim12842079ThreeBankCrc(cal.app_payload.data(), cal.app_payload.size());
    cal.app_crc32     = gunk_vtis::crc32Ieee(cal.app_payload.data(), cal.app_payload.size());
    gunk_vtis::sha256Compute(cal.app_payload.data(), cal.app_payload.size(), cal.app_sha256);
    cal.ready = cal.three_bank_ok;

    // Cross-Flash Shield BEFORE any $28 / $A5 / $34!
    if (!verifyLiveCim12842079PnGateHandheld()) {
        return;
    }

    char vinBuf[18]{};
    if (!ensureCim512BackupAndKeyGateHandheld(vinBuf)) {
        return;
    }

    char stgErr[64] = {};
    if (!gdBlkxEnsureStageFlashReady(stgErr, sizeof(stgErr))) {
        toastMsg(stgErr[0] ? stgErr : "C6 4MB blkx_stage REQUIRED");
        return;
    }

    std::vector<uint8_t> gdj2;
    uint32_t gdjCrc = 0U;
    uint8_t  gdjSha[32]{};
    if (!gunk_vtis::buildCim12842079Gdj2Image(cal, explicitBench, 10700U, gdj2, gdjCrc, gdjSha)) {
        toastMsg("SPS GDJ2 IMAGE BUILD FAILED");
        return;
    }

    s_v25.flashWriteActive = true;
    flashFlightBeginJob("SPS_CIM", GD_BUS_PBUS_500K, 0x245U, "offline_gunksps_blkx");
    (void)g_dongle.setDiagLock(true, true);

    HandheldStageProgCtx pctx{"03_CIM", CIM_MOD749_LOADER_SIZE_BYTES + CIM_APP_FLASH_SIZE_BYTES, CIM_MOD749_LOADER_SIZE_BYTES};
    GdBlkxJobResult jres{};
    char runErr[64] = {};
    const bool ok = gdBlkxRunStageJobV2(GD_BLKX_JOB_CIM_FLASH_179K, gdj2.data(), static_cast<uint32_t>(gdj2.size()),
                                        explicitBench, 10700U, blkxSeedKeyRelayCb, nullptr, 300000UL,
                                        jres, blkxStageProgressCb, &pctx, runErr, sizeof(runErr));

    (void)g_dongle.setDiagLock(false, false);
    s_v25.flashWriteActive = false;
    flashFlightEndJob(ok, ok ? "Programming Complete" : runErr);

    if (!ok) {
        flashFlightNoteCan(GD_BUS_PBUS_500K, 0x245U, jres.failOp, jres.nrc);
        toastMsg(runErr[0] ? runErr : "OFFLINE GUNKSPS FAILED");
        return;
    }
    s_v25.gunked[0] = (s_offlineSps.calMode == gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED);
    gunkV245SweepPostFlashTransientUCodes(1500U);
    setStatusMsg("Programming Complete");
    toastMsg("PROGRAMMING COMPLETE");
}

} // namespace

int gunkV245BuildOfflineSpsRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool usbOk      = g_dongle.isUsbConnected();
    const bool bleStageOk = !usbOk && ls.bleConnected && gdBlkxStageFlashReady();

    pushRow(outRows, n, maxRows, "Dongle BLKX Stage Link",
            usbOk ? "USB STAGED OK" : (bleStageOk ? "BLE STAGED OK" : "CONNECT C6"),
            false, true, false, false, true, (usbOk || bleStageOk) ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "12V Maintainer & Auto-Backup", s_v25.tenderConfirmed ? "ARMED" : "TAP ARM", true);
    pushRow(outRows, n, maxRows, "Gather Live $1A Info & Auto-SAS", s_v25.busy ? "BUSY" : "REQUEST INFO", true);

    const bool isEnh = (s_offlineSps.calMode == gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED);
    pushRow(outRows, n, maxRows, "Calibration Mode", isEnh ? "[2] GUNK ENH" : "[1] STOCK .GBF", true);

    char hwVal[28];
    if (!s_offlineSps.gathered) {
        strcpy(hwVal, "--");
    } else {
        snprintf(hwVal, sizeof(hwVal), "%lu / %lu",
                 static_cast<unsigned long>(s_offlineSps.cimInfo.hw_pn),
                 static_cast<unsigned long>(s_offlineSps.cimInfo.sw_pn));
    }
    pushRow(outRows, n, maxRows, "03_CIM HW / SW ($1A CB/C1)", hwVal, false, true);
    pushRow(outRows, n, maxRows, "Cross-Flash Shield", s_offlineSps.shieldNote, false, true, false, false, true,
            s_offlineSps.shieldOk ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "Program 03_CIM (4MB blkx_stage)", isEnh ? "FLASH ENH" : "FLASH STOCK", true);
    pushRow(outRows, n, maxRows, "SPS Status", s_v25.status, false, true);
    return n;
}

void gunkV245ActivateOfflineSpsRow(int rowIdx) {
    if (rowIdx == 1) {
        s_v25.tenderConfirmed = !s_v25.tenderConfirmed;
        icm2UiMarkAllDirty();
    } else if (rowIdx == 2) {
        runAsyncJob(jobOfflineSpsGather, 0);
    } else if (rowIdx == 3) {
        s_offlineSps.calMode = (s_offlineSps.calMode == gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED)
                                   ? gunk_vtis::GunkSpsCalMode::FACTORY_STOCK
                                   : gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED;
        icm2UiMarkAllDirty();
    } else if (rowIdx == 6) {
        runAsyncJob(jobOfflineSpsProgramCim, 0);
    }
}
