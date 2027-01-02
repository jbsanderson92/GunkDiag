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
#include "gunk_gpack.h"
#include "gunk_virtual_tis.h"
#include "gunkdong_ble_client.h"
#include "gunkdong_blkx_host.h"
#include "gunkdong_usb_host.h"
#include <SPIFFS.h>
#include "icm2_ui.h"
#include "isk_vault_store.h"
#include "saab_diag/SaabDiagVM.h"
#include "saab_diag/cim_93lc66_codec.h"
#include "sas_card_helper.h"
#include "sd_compat.h"
#include "sec_vault.h"
#include "user_config.h"

void icm2UiPostNonFaultToast(const char* msg);

#include <Preferences.h>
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
    bool    pushStartOn  = true; // CIM-Native Push-to-Start ([ Start Engine ] when Key == ON & 0 RPM)
    bool    fob4thStartOn= true; // 5s 4th-Button Fob Hold Crank (while Key == ON & 0 RPM, mutes Panic)
    uint8_t r5TrigMode   = CIM_RS_TRIG_OFF;  // [EXPERIMENTAL] UEC R5 Parked Remote Start (Default OFF!)
    uint8_t r5HoldMode   = CIM_RS_HOLD_5S;   // 0=5s, 1=8s, 2=10s (9.5s PCF7946 margin)
    uint8_t r5IdleMode   = CIM_RS_IDLE_15M;  // 1=5m, 2=10m, 3=15m (Def), 4=20m, 5=30m (2-Cycle Max)
    bool    r5HwConfirmed= false;            // Mandatory: 2003-2006 Auto + UEC Fuse 24 + Relay R5 + 15 A, >= 45 V Schottky, e.g. 15SQ045 / MBR1545

    bool operator==(const CimExtraOpts& o) const {
        return sclDelete == o.sclDelete &&
               mautoMode == o.mautoMode &&
               upBtn == o.upBtn &&
               dnBtn == o.dnBtn &&
               tcmTrigger == o.tcmTrigger &&
               tcmChime == o.tcmChime &&
               comfortOn == o.comfortOn &&
               comfortFlash == o.comfortFlash &&
               noIcm == o.noIcm &&
               pushStartOn == o.pushStartOn &&
               fob4thStartOn == o.fob4thStartOn &&
               r5TrigMode == o.r5TrigMode &&
               r5HoldMode == o.r5HoldMode &&
               r5IdleMode == o.r5IdleMode &&
               r5HwConfirmed == o.r5HwConfirmed;
    }
    bool operator!=(const CimExtraOpts& o) const { return !(*this == o); }
};

struct UecExtraOpts {
    uint8_t cornerMode      = 1U; // 0=OFF, 1=Steering + Blinker (<28 mph), 2=Blinker Only (<28 mph)
    uint8_t bulbMode        = GUNK_BULB_HALOGEN_STOCK; // 0=Stock Halogen, 1=Smart LED (Cold OFF + ~75mA ON), 2=Full LED (All Checks OFF)
    uint8_t nightVoltIdx    = 1U; // 0=12.2V, 1=12.6V, 2=13.0V, 3=13.4V
    uint8_t drlVoltIdx      = 3U; // 0=9.5V, 1=10.5V, 2=11.5V, 3=12.6V, 4=100% DC Lock (Xenon/LED)
    bool    r5RemoteStartEn = false; // [EXPERIMENTAL] Relay R5 750ms Watchdog + 32m Cap (Default OFF!)
    bool    r5HwConfirmed   = false;

    bool operator==(const UecExtraOpts& o) const {
        return cornerMode == o.cornerMode && bulbMode == o.bulbMode &&
               nightVoltIdx == o.nightVoltIdx && drlVoltIdx == o.drlVoltIdx &&
               r5RemoteStartEn == o.r5RemoteStartEn && r5HwConfirmed == o.r5HwConfirmed;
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

struct MiuExtraOpts {
    uint8_t speedWarnIdx    = 0U;   // 0=OFF, 1=75 mph (120 km/h), 2=85 mph (137 km/h)
    bool    shiftLight      = true;
    bool    turboBoostGauge = true; // 2007-2011 & BLS Facelift IPC Turbo Boost Gauge unlock
    bool    clusterHudOn    = false;// Active SW-CAN Cluster Info HUD (wheel CLR/SET/thumbwheel pages)
    uint8_t clusterHudPage  = 0U;   // GdClusterHudPage (0..4)

    bool operator==(const MiuExtraOpts& o) const {
        return speedWarnIdx == o.speedWarnIdx &&
               shiftLight == o.shiftLight &&
               turboBoostGauge == o.turboBoostGauge &&
               clusterHudOn == o.clusterHudOn &&
               clusterHudPage == o.clusterHudPage;
    }
    bool operator!=(const MiuExtraOpts& o) const { return !(*this == o); }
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
    bool          techHexLoaded = false;
    bool          techHexView   = false; // Settings -> System & Dongle Info (default OFF)
    int           activeSub  = 0; // 0=CIM, 1=UEC, 2=REC, 3=ACC, 4=BCM, 5=Doors, 6=MIU
    bool          probed[7]  = {false, false, false, false, false, false, false};
    bool          online[7]  = {false, false, false, false, false, false, false};
    bool          gunked[7]  = {false, false, false, false, false, false, false};
    char          oemSw[7][18] = {
        "12842079AA", "12772126AE", "12783250BE", "12758248CA",
        "12779986AA", "12777211AA", "12763132AA"
    };
    char          status[64] = "Ready - Connect to Vehicle OBD & Tap Read Car";
    bool          tenderConfirmed = false;

    // Active Live-Session READ CAR Profile (clears automatically when unplugged / 0V desk)
    bool          carProfileLoaded = false;
    char          carVin[18]       = "";
    uint16_t      carModelYear     = 0U;
    uint8_t       carPlatformCode  = 0U; // 1=9440 Saab 9-3, 2=9460 Cadillac BLS
    uint8_t       carCimEra        = 0U; // 1=Era A (03-05), 2=Era B (06-09), 3=Era C (10-11/BLS)
    uint32_t      lastScanUs       = 0U;

    // Guided Key Wizards A & B State (Zero Manual Hex Codes!)
    bool                  blankKeySwapReady  = false;
    bool                  shareTargetReady   = false;
    bool                  savedDonorLoaded   = false;
    bool                  savedDonorValid    = false;
    SavedSharedKeyProfile savedDonorKey{};
    char                  keyWizBanner[64]   = "Connect to Car, Turn Working Key ON & Choose Step";

    // Staged vs Baseline Module Settings state (ZERO auto-writes on row tap!)
    CimExtraOpts    cimBase{}, cimStaged{};
    UecExtraOpts    uecBase{}, uecStaged{};
    RecExtraOpts    recBase{}, recStaged{};
    Acc2StageConfig accBase{}, accStaged{};
    BcmExtraOpts    bcmBase{}, bcmStaged{};
    MiuExtraOpts    miuBase{}, miuStaged{};
    uint8_t         bcmPlatMode  = 0U; // 0=Auto (03-11 9440 default), 1=03-11 9-3 (9440), 2=98-02 OG9-3 / 98-10 OG9-5 Pin-8
    bool            cimSyncedOnce = false;
    bool          detectForDown = false; // alternates or tracks last tapped shifter picker

    // CIM & Keys: Key Backup & Slot Viewer + 5-Car Key Sharing state
    bool          viewerLoaded     = false;
    char          viewerVin[18]    = "UNKNOWN";
    char          viewerBakName[44]= "";
    uint8_t       viewerNativeCnt  = 0U;
    uint8_t       viewerNativeIds[5][4]{};
    bool          viewerVaultSaved = false;
    size_t        vaultCount       = 0U;
    IskVaultEntry vaultEntries[24]{};

    // 5-Car Key Sharing Secondary Slots (#2..#5 -> indices 0..3; Key #1 is PERMANENTLY PROTECTED)
    bool            slots5IskRead  = false;
    Cim5IskSlot     base5Isk[4]{};
    Cim5IskSlot     staged5Isk[4]{};
    uint8_t         targetSlot2To5 = 2U; // 2..5
    int             iskSourceIdx   = 0;
    uint8_t         manualIsk6[6]  = {0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U};

    // Live [Read Key in Ignition] result
    IgnKeyProbeKind probeKind      = IGN_KEY_NONE;
    uint8_t         probeIde[4]    = {};
    uint8_t         probeSlotNum   = 0U;
    int             probeVaultMatch= -1;
    char            probeSummary[44] = "Insert key in ignition & tap Read";

    // Steering Lock Delete & Old Fault Clear
    char            sclClearStatus[40] = "READY TO CLEAR";

    // Airbag & Seatbelt SRS State
    bool                   sdmScanned     = false;
    bool                   sdmOnline      = false;
    bool                   sdmShowOhms    = true;
    uint16_t               sdmTxId        = 0x250U;
    char                   sdmSwPn[18]    = "--";
    bool                   sdmCrashB0051  = false;
    uint8_t                sdmDtcCount    = 0;
    uint16_t               sdmDtcs[12]    = {};
    uint8_t                sdmDtcSym[12]  = {};
    float                  sdmOhms[10]    = {};
    gunk_vtis::SdmLoopState sdmLoopSt[10] = {};
    char                   sdmBuckleTxt[44] = "Driver: --  |  Pass: --";
    char                   sdmResetNote[64] = "";

    // Onboard Multi-Year .gpack Readiness (2003-2011 9440 & 2006-2010 9460)
    GdFastCarScanRsp                    lastFastScan{};
    gunk_gpack::GpackCarReadinessReport gpackReport{};
} s_v25;

gunk_gpack::GpackReader s_onboardGpack;
fs::File                s_spiffsGpackFile;
uint32_t                s_spiffsGpackPos = 0UL;
bool                    s_onboardGpackTried = false;
char                    s_onboardGpackSource[24] = "NONE";

bool ensureOnboardGpackOpen() {
    if (s_onboardGpack.isOpen()) return true;
    if (s_onboardGpackTried) return false;
    s_onboardGpackTried = true;
    strcpy(s_onboardGpackSource, "NONE");

    // 1. Internal 3.31 MB SPIFFS vault (/gunk_my03_11.gpack) — SD-card-free for Public & Private!
    if (backupStoreEnsureSpiffs() && SPIFFS.exists("/gunk_my03_11.gpack")) {
        if (s_spiffsGpackFile) s_spiffsGpackFile.close();
        s_spiffsGpackFile = SPIFFS.open("/gunk_my03_11.gpack", FILE_READ);
        const uint32_t sz = s_spiffsGpackFile ? static_cast<uint32_t>(s_spiffsGpackFile.size()) : 0UL;
        s_spiffsGpackPos  = 0UL;
        if (sz >= sizeof(gunk_gpack::GpackHeader)) {
            auto spiffsRead = [](uint32_t off, uint8_t* dst, size_t len) -> bool {
                if (!s_spiffsGpackFile) return false;
                if (off != s_spiffsGpackPos) {
                    if (!s_spiffsGpackFile.seek(off)) return false;
                    s_spiffsGpackPos = off;
                }
                const size_t got = s_spiffsGpackFile.read(dst, len);
                s_spiffsGpackPos += static_cast<uint32_t>(got);
                return got == len;
            };
            if (s_onboardGpack.openCustom(sz, spiffsRead, "SPIFFS", false)) {
                strcpy(s_onboardGpackSource, "SPIFFS");
                return true;
            }
        }
        if (s_spiffsGpackFile) s_spiffsGpackFile.close();
    }

    // 2. Optional onboard XIP flash slot (0 bytes in Public Clean-Room GunkDiag)
    // [GPACK_PRIVATE_XIP_HOOK]

    // 3. Optional microSD expansion slot (/GUNKYstuff/FLASHER/gunk_my03_11.gpack)
    if ((boardHalSdMounted() || boardHalReprobeSdNow()) && SD_MMC.cardType() != CARD_NONE) {
        static constexpr const char* kSdGpackPaths[2] = {
            "/GUNKYstuff/FLASHER/gunk_my03_11.gpack",
            "/FLASHER/gunk_my03_11.gpack"
        };
        for (const char* sp : kSdGpackPaths) {
            if (!SD_MMC.exists(sp)) continue;
            fs::File f = SD_MMC.open(sp, FILE_READ);
            const uint32_t sz = f ? static_cast<uint32_t>(f.size()) : 0UL;
            if (f) f.close();
            if (sz >= sizeof(gunk_gpack::GpackHeader)) {
                const std::string spStr(sp);
                auto sdRead = [spStr](uint32_t off, uint8_t* dst, size_t len) -> bool {
                    fs::File rf = SD_MMC.open(spStr.c_str(), FILE_READ);
                    if (!rf) return false;
                    if (!rf.seek(off)) { rf.close(); return false; }
                    const size_t got = rf.read(dst, len);
                    rf.close();
                    return got == len;
                };
                if (s_onboardGpack.openCustom(sz, sdRead, "SD_CARD", false)) {
                    strcpy(s_onboardGpackSource, "SD_CARD");
                    return true;
                }
            }
        }
    }
    return s_onboardGpack.isOpen();
}

bool s_inited5IskDefaults = false;

void ensure5IskDefaults() {
    if (s_inited5IskDefaults) return;
    initEmptyCim5IskSlots(s_v25.base5Isk);
    initEmptyCim5IskSlots(s_v25.staged5Isk);
    s_inited5IskDefaults = true;
}

static constexpr const char* kModFlightTag[7] = {"CIM", "REC", "UEC", "ACC", "BCM", "DOORS", "MIU"};
static constexpr const char* kModMechanicName[7] = {
    "Steering Lock & Keys (CIM)",
    "Front Fusebox & Lights (UEC)",
    "Rear Fusebox & Lights (REC)",
    "Climate & Heated Seats (ACC)",
    "Body & Locks (BCM)",
    "Driver & Passenger Doors",
    "Gauge Cluster (MIU)"
};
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
    // Hard Pyrotechnic Safety Interlock on Airbag & Seatbelt SRS (0x250 / 0x257 / 0x24C)
    if (!gunkdong_is_safe_sdm_isotp_tx(txId, txPdu, txLen)) {
        return false;
    }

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
            setStatusMsg(gunkV245IsTechHexView()
                             ? "Security Wait Timer - Keep Key ON (10s) [0x37]..."
                             : "Security Wait Timer - Keep Key ON (10s)...");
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
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    char pnCB[20]{}, pnC1[20]{}, pnC2[20]{}, pnCC[20]{};
    const bool okCB = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xCBU, pnCB, sizeof(pnCB));
    const bool okC1 = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xC1U, pnC1, sizeof(pnC1));
    const bool okC2 = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xC2U, pnC2, sizeof(pnC2));
    const bool okCC = readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xCCU, pnCC, sizeof(pnCC));
    if (!okCB && !okC1 && !okC2 && !okCC) {
        toastMsg("Steering Lock & Keys (CIM) not responding - Check Key ON");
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
                toastMsg("BLOCKED: 2010+ Steering Unit (No Downgrade)");
            } else {
                toastMsg("BLOCKED: 2003-2005 Steering Unit Incompatible");
            }
            return false;
        }
    }
    if (!secIsCompatibleCim12842079Pn(nCB, nC1, nC2, nCC)) {
        toastMsg("BLOCKED: Unrecognized Steering Unit Part Number");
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
        const uint32_t pct = (totalBytes > 0U) ? static_cast<uint32_t>((static_cast<uint64_t>(doneBytes) * 100ULL) / totalBytes) : 0U;
        snprintf(line, sizeof(line), "Loading Update Into Dongle Memory (%lu%%)...",
                 static_cast<unsigned long>(pct));
        setStatusMsg(line);
        flashFlightStep("3/6_STAGE_C6", doneBytes, line);
        return;
    }
    if (!linkAlive) {
        snprintf(line, sizeof(line), "Dongle Finishing Update on Car Battery Power...");
        setStatusMsg(line);
        flashFlightStep("C6_AUTONOMOUS", doneBytes, line);
        return;
    }
    if (msg && strcmp(msg, "sec_delay_0x37_10s5") == 0) {
        setStatusMsg(gunkV245IsTechHexView()
                         ? "Security Wait Timer - Keep Key ON (10s) [0x37]..."
                         : "Security Wait Timer - Keep Key ON (10s)...");
        flashFlightStep("4/6_SEC_0x37", doneBytes, "holding_ign_10s5");
        return;
    }
    if (state == GD_BLKX_JS_WAIT_KEY || (doneBytes == 0U && step <= 8U)) {
        setStatusMsg("Checking Key & Unlocking Module...");
        flashFlightStep("4/6_BOOT_27", 0U, msg);
        return;
    }
    const uint32_t ldrB = ctx ? ctx->loaderBytes : 867UL;
    if (doneBytes <= ldrB) {
        setStatusMsg("Preparing Module Memory - Keep Key ON...");
        flashFlightStep("5/6_ERASE", doneBytes, msg);
        return;
    }
    const uint32_t appDone = doneBytes - ldrB;
    const uint32_t appTot  = (totalBytes > ldrB) ? (totalBytes - ldrB)
                           : ((ctx && ctx->totalPayloadBytes > ldrB) ? (ctx->totalPayloadBytes - ldrB) : 1UL);
    uint32_t pct = static_cast<uint32_t>((static_cast<uint64_t>(appDone) * 100ULL) / appTot);
    if (pct > 100U) pct = 100U;
    snprintf(line, sizeof(line), "Writing Module Software - Keep Key ON (%lu%%)...", static_cast<unsigned long>(pct));
    setStatusMsg(line);
    flashFlightStep("6/6_FLASH_36", appDone, line);
}

bool streamIbusGbfModule(uint16_t txId, uint16_t chunkBytes, bool postAeF0,
                         const std::vector<uint8_t>& drvGbf,
                         const std::vector<uint8_t>& appGbf,
                         uint16_t primaryAlgo = 0xFF00U,
                         uint16_t altAlgo     = 0U) {
    gunk_vtis::ParsedGmRegTableGbf drvParsed{}, appParsed{};
    if (!gunk_vtis::parseGmRegTableGbf(drvGbf.data(), drvGbf.size(), drvParsed) ||
        !gunk_vtis::parseGmRegTableGbf(appGbf.data(), appGbf.size(), appParsed)) {
        toastMsg("INVALID MODULE SOFTWARE PACKAGE HEADER");
        return false;
    }
    std::string miuErr;
    if (txId == 0x246U && !gunk_vtis::verifyMiuOdometerWriteProtection(appParsed, &miuErr)) {
        toastMsg(miuErr.c_str());
        return false;
    }
    const uint16_t rxId = txId + 0x400U;

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool explicitBench = (s_v25.benchMode || g_dongle.isBenchOverrideEnabled()) && !ls.ecmTrafficSeen && (ls.liveRpm == 0U);

    // 1. Autonomous 4 MB C6 blkx_stage stage-to-flash (works over BOTH USB-C and paired BLE 5.0!)
    char stgErr[64] = {};
    if (gdBlkxEnsureStageFlashReady(stgErr, sizeof(stgErr))) {
        std::vector<uint8_t> gdj2Img;
        uint32_t gdj2Crc = 0U;
        uint8_t  gdj2Sha[32]{};
        std::string bErr;
        if (!gunk_vtis::buildIbusGbfGdj2Image(
                txId, chunkBytes, primaryAlgo, altAlgo, postAeF0,
                drvGbf.data(), drvGbf.size(),
                appGbf.data(), appGbf.size(),
                explicitBench, 10700U,
                gdj2Img, gdj2Crc, gdj2Sha, &bErr)) {
            toastMsg(bErr.empty() ? "FAILED BUILDING DONGLE UPDATE IMAGE" : bErr.c_str());
            return false;
        }

        HandheldStageProgCtx pctx{"IBUS", drvParsed.payload_len + appParsed.payload_len, drvParsed.payload_len};
        GdBlkxJobResult jres{};
        char runErr[64] = {};
        const bool ok = gdBlkxRunStageJobV2(GD_BLKX_JOB_IBUS_GBF_FLASH,
                                            gdj2Img.data(), static_cast<uint32_t>(gdj2Img.size()),
                                            explicitBench, 10700U,
                                            blkxSeedKeyRelayCb, nullptr, 360000UL,
                                            jres, blkxStageProgressCb, &pctx,
                                            runErr, sizeof(runErr));
        if (!ok) {
            flashFlightNoteCan(GD_BUS_IBUS_SWCAN, txId, jres.failOp, jres.nrc);
            toastMsg(runErr[0] ? runErr : "MODULE SOFTWARE UPDATE FAILED");
        }
        return ok;
    }

    // 2. Legacy wired USB-C direct fallback (only if dongle lacks 4 MB stage partition)
    if (!g_dongle.isUsbConnected()) {
        toastMsg(stgErr[0] ? stgErr : "UPDATE DONGLE FIRMWARE TO v3.0.0 FOR WIRELESS FLASH");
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

    if (!unlockModule27Handheld(GD_BUS_IBUS_SWCAN, txId, rxId, primaryAlgo, true) &&
        !(altAlgo != 0U && unlockModule27Handheld(GD_BUS_IBUS_SWCAN, txId, rxId, altAlgo, true))) {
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

    auto streamOne = [&](const std::vector<uint8_t>& gbf, const gunk_vtis::ParsedGmRegTableGbf& gp, bool trackPct) -> bool {
        uint8_t r34[6] = {0x34U, 0x00U, 0, 0, 0, 0};
        putBe32(&r34[2], gp.total_unpadded);
        if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId, r34, 6U, rx, sizeof(rx), rxLen, 35000U) ||
            rxLen < 1U || rx[0] != 0x74U) {
            return false;
        }
        lastTpMs = millis();

        std::vector<uint8_t> hdrPdu(6U + gp.hdr_len, 0U);
        hdrPdu[0] = 0x36U;
        hdrPdu[1] = 0x80U;
        putBe32(&hdrPdu[2], 0UL);
        memcpy(&hdrPdu[6], gbf.data(), gp.hdr_len);
        if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId,
                                     hdrPdu.data(), static_cast<uint16_t>(hdrPdu.size()),
                                     rx, sizeof(rx), rxLen, 10000U) ||
            rxLen < 1U || rx[0] != 0x76U) {
            return false;
        }
        lastTpMs = millis();

        std::vector<uint8_t> pdu(6U + chunkBytes, 0xFFU);
        uint32_t off = 0U;
        uint32_t blkIdx = 0U;
        while (off < gp.payload_len) {
            pumpIdleTp();
            const uint32_t rem = gp.payload_len - off;
            const uint32_t n   = (rem > chunkBytes) ? chunkBytes : rem;
            memset(pdu.data() + 6U, 0xFF, chunkBytes);
            pdu[0] = 0x36U;
            pdu[1] = 0x80U;
            putBe32(&pdu[2], gp.hdr_len + blkIdx * static_cast<uint32_t>(chunkBytes));
            memcpy(&pdu[6], gbf.data() + gp.hdr_len + off, n);
            if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId,
                                         pdu.data(), static_cast<uint16_t>(6U + chunkBytes),
                                         rx, sizeof(rx), rxLen, 10000U) ||
                rxLen < 1U || rx[0] != 0x76U) {
                return false;
            }
            lastTpMs = millis();
            off += n;
            blkIdx++;
            if (trackPct) {
                char pmsg[64];
                snprintf(pmsg, sizeof(pmsg), "Writing Module Software - Keep Key ON (%lu%%)...",
                         static_cast<unsigned long>((static_cast<uint64_t>(off) * 100ULL) / gp.payload_len));
                setStatusMsg(pmsg);
                flashFlightStep("6/6_IBUS_36", off, pmsg);
            }
        }
        return true;
    };

    if (!streamOne(drvGbf, drvParsed, false)) {
        restoreNormalComm3x(GD_BUS_IBUS_SWCAN, txId);
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(250));
    if (!streamOne(appGbf, appParsed, true)) {
        restoreNormalComm3x(GD_BUS_IBUS_SWCAN, txId);
        return false;
    }
    const uint8_t reqA2[1] = {0xA2U};
    if (!handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, txId, rxId, reqA2, 1U, rx, sizeof(rx), rxLen, 1500U) ||
        !boot_guard::verifyStageCGmlanA2(rx, rxLen)) {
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
                                    std::vector<uint8_t>& outStock179k,
                                    uint32_t wantTargetPn = 12842079UL) {
    outLoader867.clear();
    outStock179k.clear();

    // 0. Primary SD-card-free onboard .gpack lookup (SPIFFS / Internal Flash / SD .gpack)
    if (ensureOnboardGpackOpen()) {
        for (size_t i = 0U; i < s_onboardGpack.cals().size(); ++i) {
            const gunk_gpack::GpackCalEntry& ce = s_onboardGpack.cals()[i];
            if (ce.fmod_idx != GD_FMOD_CIM || ce.target_sw_pn != wantTargetPn) continue;
            std::vector<uint8_t> rawLdr, rawApp;
            if (s_onboardGpack.extractBlob(ce.loader_blob_idx, rawLdr) &&
                s_onboardGpack.extractBlob(ce.app_blob_idx, rawApp)) {
                uint8_t hdr20[20]{};
                bool hadHdr = false;
                if (cim_patches::extractCimMod749Loader867(rawLdr, outLoader867) &&
                    cim_patches::extractCimApp179kFromGbfOrBin(rawApp, outStock179k, hdr20, hadHdr) &&
                    outLoader867.size() == CIM_MOD749_LOADER_SIZE_BYTES &&
                    outStock179k.size() == CIM_APP_FLASH_SIZE_BYTES) {
                    return true;
                }
                outLoader867.clear();
                outStock179k.clear();
            }
        }
    }

    const char* appFilePrimary = "/GUNKYstuff/FLASHER/01_MOD6186_12842079AA.gbf";
    const char* zipMatchSub    = "12842079";
    if (wantTargetPn == 12805099UL) {
        appFilePrimary = "/GUNKYstuff/FLASHER/01_MOD5893_12805099AD.gbf";
        zipMatchSub    = "12805099";
    } else if (wantTargetPn == 12804200UL) {
        appFilePrimary = "/GUNKYstuff/FLASHER/01_MOD3842_12804200AA.gbf";
        zipMatchSub    = "12804200";
    } else if (wantTargetPn == 12805566UL) {
        appFilePrimary = "/GUNKYstuff/FLASHER/01_MOD3766_12805566AB.gbf";
        zipMatchSub    = "12805566";
    } else if (wantTargetPn == 12821667UL) {
        appFilePrimary = "/GUNKYstuff/FLASHER/01_MOD4586_12821667BA.gbf";
        zipMatchSub    = "12821667";
    }

    // 1. Case-insensitive search across /GUNKYstuff/FLASHER/ and /FLASHER/ for raw .gbf files
    std::vector<uint8_t> rawApp, rawLdr;
    if (readRawSdFile(appFilePrimary, rawApp)) {
        uint8_t hdr20[20]{};
        bool hadHdr = false;
        (void)cim_patches::extractCimApp179kFromGbfOrBin(rawApp, outStock179k, hdr20, hadHdr);
    }
    if (readRawSdFile("/GUNKYstuff/FLASHER/02_MOD749_12789509AA.gbf", rawLdr)) {
        (void)cim_patches::extractCimMod749Loader867(rawLdr, outLoader867);
    }

    // 2. Case-insensitive fallback to CIM .zip bundles in /GUNKYstuff/FLASHER/ or /FLASHER/
    if (outStock179k.empty() &&
        (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_MULTI_2003-2011.zip", zipMatchSub, rawApp) ||
         (wantTargetPn == 12842079UL &&
          extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "01_MOD6186", rawApp)))) {
        uint8_t hdr20[20]{};
        bool hadHdr = false;
        (void)cim_patches::extractCimApp179kFromGbfOrBin(rawApp, outStock179k, hdr20, hadHdr);
    }
    if (outLoader867.empty() &&
        (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_MULTI_2003-2011.zip", "02_MOD749", rawLdr) ||
         extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "02_MOD749", rawLdr) ||
         extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "MOD867", rawLdr))) {
        (void)cim_patches::extractCimMod749Loader867(rawLdr, outLoader867);
    }
    return (outLoader867.size() == CIM_MOD749_LOADER_SIZE_BYTES) &&
           (outStock179k.size() == CIM_APP_FLASH_SIZE_BYTES);
}

bool loadIbusModuleGbfsFromSd(int gunkIdx, std::vector<uint8_t>& outDrv, std::vector<uint8_t>& outApp,
                              uint32_t* outMatchedSwPn = nullptr) {
    outDrv.clear();
    outApp.clear();
    if (outMatchedSwPn) *outMatchedSwPn = 0UL;

    // 0. Primary SD-card-free onboard .gpack lookup across 2003-2011 (9440) & 2006-2010 (9460)
    if (ensureOnboardGpackOpen() && gunkIdx >= 1 && gunkIdx <= 6) {
        static constexpr uint8_t kGunkToFmod[7] = {
            GD_FMOD_CIM, GD_FMOD_REC, GD_FMOD_UEC, GD_FMOD_ACC, GD_FMOD_BCM, GD_FMOD_DDM, GD_FMOD_MIU
        };
        const uint8_t fm   = kGunkToFmod[gunkIdx];
        const uint8_t plat = (s_v25.carPlatformCode == 2U) ? 2U : 1U;
        const bool isConv  = (strlen(s_v25.carVin) >= 6U && s_v25.carVin[5] == '6');
        const uint32_t liveHw = s_v25.lastFastScan.mods[fm].hw_pn;
        const uint32_t liveSw = s_v25.lastFastScan.mods[fm].sw_pn;
        int calIdx = s_v25.gpackReport.mods[fm].onboard_cal_found
                         ? s_v25.gpackReport.mods[fm].matched_cal_idx
                         : -1;
        if (calIdx < 0) {
            calIdx = s_onboardGpack.findMatchingCalForModule(
                fm, plat, s_v25.carModelYear ? s_v25.carModelYear : 2006U,
                isConv, liveHw, liveSw, 0U);
        }
        if (calIdx >= 0 && static_cast<size_t>(calIdx) < s_onboardGpack.cals().size()) {
            const gunk_gpack::GpackCalEntry& ce = s_onboardGpack.cals()[static_cast<size_t>(calIdx)];
            if (s_onboardGpack.extractBlob(ce.loader_blob_idx, outDrv) &&
                s_onboardGpack.extractBlob(ce.app_blob_idx, outApp)) {
                if (outMatchedSwPn) *outMatchedSwPn = ce.target_sw_pn;
                return true;
            }
            outDrv.clear();
            outApp.clear();
        }
    }
    if (gunkIdx == 1) { // 05_REC (9440 Saab 9-3 12772126AE or 9460 Cadillac BLS 12764433AD)
        if (s_v25.carPlatformCode == 2U &&
            readRawSdFile("/GUNKYstuff/FLASHER/02_MOD1887_12802267IB.gbf", outDrv) &&
            readRawSdFile("/GUNKYstuff/FLASHER/01_MOD5929_12764433AD.gbf", outApp)) {
            return true;
        }
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD1887_12802267IB.gbf", outDrv) &&
             (readRawSdFile("/GUNKYstuff/FLASHER/01_MOD4758_12772126AE.GBF", outApp) ||
              readRawSdFile("/GUNKYstuff/FLASHER/01_MOD4758_12772126AE.gbf", outApp))) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "01_MOD", outApp))) {
            return true;
        }
    } else if (gunkIdx == 2) { // 04_UEC
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD2410_12798092FB.gbf", outDrv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD5402_12783250BE.gbf", outApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "01_MOD", outApp))) {
            return true;
        }
    } else if (gunkIdx == 3) { // 16_ACC
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD122_12794630AA.gbf", outDrv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD2022_12758248CA.gbf", outApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "12758248CA", outApp))) {
            return true;
        }
    } else if (gunkIdx == 4) { // 06_BCM
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD1886_12769702AC.gbf", outDrv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD5329_12779986AA.gbf", outApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_BCM_12779986.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_BCM_12779986.zip", "01_MOD", outApp))) {
            return true;
        }
    } else if (gunkIdx == 5) { // 17_DDM
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD1891_12798490AD.gbf", outDrv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD4867_12777211AA.gbf", outApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_DDM_12777211.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_DDM_12777211.zip", "01_MOD", outApp))) {
            return true;
        }
    } else if (gunkIdx == 6) { // 08_MIU
        if ((readRawSdFile("/GUNKYstuff/FLASHER/02_MOD125_12758905AA.gbf", outDrv) &&
             readRawSdFile("/GUNKYstuff/FLASHER/01_MOD2493_12763132AA.gbf", outApp)) ||
            (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_MIU_12763132.zip", "02_MOD", outDrv) &&
             extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_MIU_12763132.zip", "01_MOD", outApp))) {
            return true;
        }
    }
    return false;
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
    setStatusMsg("Saving Key & Immobilizer Backup...");
    flashFlightStep("2/6_BACKUP_93LC66", 0U, "reading_23_slices");
    uint8_t plain512[512]{};
    Cim93Lc66::Report rep{};
    char savedPath[128]{};
    if (!readLiveCim512AndSaveBackup(outVin, plain512, rep, savedPath, sizeof(savedPath))) {
        toastMsg("ABORTED: Key & Immobilizer Backup Failed");
        return false;
    }
    setStatusMsg("Key & Immobilizer Backup Saved");
    flashFlightStep("2/6_BACKUP_OK", 512U, savedPath);
    return true;
}

static bool verifyLiveCimMultiYearPnGateHandheld(uint32_t& outTargetCalPn) {
    outTargetCalPn = 0UL;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    auto isotpCb = [](uint8_t bus, uint16_t txId, uint16_t rxId,
                      const uint8_t* txPdu, uint16_t txLen,
                      std::vector<uint8_t>& rxOut, uint8_t* outNrc, uint32_t timeoutMs) -> bool {
        rxOut.clear();
        uint8_t rxBuf[128]{};
        uint16_t rxLen = 0U;
        if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs, outNrc)) {
            return false;
        }
        rxOut.assign(rxBuf, rxBuf + rxLen);
        return true;
    };
    const gunk_vtis::SpsTargetDef cimTarget{"03_CIM", "Steering Lock & Keys (CIM)", 0U, 0x245U, 0x645U, 0x0365U};
    gunk_vtis::LiveEcuSpsInfo live{};
    if (!gunk_vtis::gatherLiveEcuSpsInfo(cimTarget, isotpCb, live)) {
        toastMsg("CONNECT TO VEHICLE OBD PORT & TURN KEY ON");
        return false;
    }
    uint32_t canonPn = 0UL;
    const uint8_t era = gunk_vtis::classifyCimHardwareEra(live, &canonPn);
    if (era == 0U || canonPn == 0UL) {
        toastMsg("BLOCKED: Unrecognized Steering Unit Part Number");
        return false;
    }
    const gunk_vtis::CrossFlashVerdict verd = gunk_vtis::evaluateMultiYearCimCrossFlashShield(live, canonPn);
    if (!verd.allowed) {
        toastMsg(verd.reason.c_str());
        return false;
    }
    outTargetCalPn   = canonPn;
    s_v25.carCimEra  = era;
    return true;
}

bool flashOnePassCimHandheld() {
    setStatusMsg("Checking Key & Part Number...");
    flashFlightStep("1/6_VERIFY_PN", 0U, "checking_multi_era_cim");
    uint32_t targetCalPn = 12842079UL;
    if (!verifyLiveCimMultiYearPnGateHandheld(targetCalPn)) {
        return false;
    }
    flashFlightStep("1/6_CIM_OK", 0U, "pn_verified");

    char vinBuf[18]{};
    if (!ensureCim512BackupAndKeyGateHandheld(vinBuf)) {
        return false;
    }

    std::vector<uint8_t> loader867, stock179k, patched179k;
    if (!loadCimLoaderAndStockAppFromSd(loader867, stock179k, targetCalPn)) {
        toastMsg("MISSING MATCHING STEERING PACKAGE ON MEMORY CARD");
        return false;
    }

    {
        char vErr[64] = {};
        if (!secVaultSelfTest0365(vErr, sizeof(vErr))) {
            toastMsg("SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
            return false;
        }
    }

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
    uint32_t detPn = 0UL;
    uint8_t  detEra = 0U;
    if (!cim_patches::buildMultiEraGunkCim179k(
            stock179k.data(), stock179k.size(),
            /*restoreStock=*/false, nullptr,
            hasPopulatedLive5Isk ? liveSlots : nullptr,
            patched179k, &detPn, &detEra, crcs, wErr) ||
        detPn != targetCalPn) {
        memset(liveSlots, 0, sizeof(liveSlots));
        toastMsg("STEERING UPGRADE CHECKSUM / ERA VERIFICATION FAILED");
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

    uint32_t recheckPn = 0UL;
    if (!verifyLiveCimMultiYearPnGateHandheld(recheckPn) || recheckPn != targetCalPn) {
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
        setStatusMsg("Loading Update Into Dongle Memory (0%)...");
        flashFlightStep("3/6_STAGE_C6", 0U, "building_gdj2");

        const uint32_t imgCap = 4096UL + static_cast<uint32_t>(loader867.size() + patched179k.size());
        uint8_t* imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!imgBuf) imgBuf = static_cast<uint8_t*>(heap_caps_malloc(imgCap, MALLOC_CAP_8BIT));
        if (!imgBuf) {
            toastMsg("OUT OF MEMORY PREPARING UPDATE IMAGE");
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
            toastMsg("FAILED BUILDING DONGLE UPDATE IMAGE");
            return false;
        }

        HandheldStageProgCtx pctx{"CIM", CIM_MOD749_LOADER_SIZE_BYTES + CIM_APP_FLASH_SIZE_BYTES,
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
            toastMsg(runErr[0] ? runErr : "STEERING UNIT UPDATE FAILED");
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
    setStatusMsg("Checking Key & Unlocking Module...");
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
        toastMsg("STEERING UNIT REJECTED PROGRAMMING MODE");
        return false;
    }

    const uint8_t physA503[8] = {0x02U, 0xA5U, 0x03U, 0, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x245UL, physA503, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(350));

    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U, true)) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("STEERING UNIT SECURITY UNLOCK FAILED");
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
    setStatusMsg("Loading Flash Helper Into Steering Unit...");
    flashFlightStep("4/6_MOD749_UPLOAD", 0U, "req34_mod749");
    uint8_t req34L[6] = {0x34U, 0x00U, 0, 0, 0, 0};
    putBe32(&req34L[2], CIM_MOD749_LOADER_SIZE_BYTES);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, req34L, 6U, rx, sizeof(rx), rxLen, 2000U) ||
        rxLen < 1U || rx[0] != 0x74U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("FLASH HELPER REQUEST REJECTED");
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
            toastMsg("FLASH HELPER TRANSFER FAILED");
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
        toastMsg("FLASH HELPER START FAILED");
        return false;
    }
    lastTpMs = millis();
    vTaskDelay(pdMS_TO_TICKS(250));

    // 3. Erase M16C Application Flash ONLY (0x0D0000..0x0FBDFF = 0x0002BE00; 45 s 0x78 budget)
    setStatusMsg("Preparing Module Memory - Keep Key ON...");
    flashFlightStep("5/6_ERASE_0D0000", 0U, "req34_02be00");
    uint8_t erase34[6] = {0x34U, 0x00U, 0, 0, 0, 0};
    putBe32(&erase34[2], CIM_APP_FLASH_SIZE_BYTES);
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, erase34, 6U, rx, sizeof(rx), rxLen, 45000UL) ||
        rxLen < 1U || rx[0] != 0x74U) {
        restoreNormalComm3x(GD_BUS_PBUS_500K, 0x245U);
        toastMsg("STEERING UNIT MEMORY ERASE REJECTED");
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
            toastMsg("STEERING UNIT SOFTWARE WRITE FAILED");
            return false;
        }
        curOff += 256UL;
        if ((curOff & 0x1FFFUL) == 0UL || lastBlk) {
            char pmsg[64];
            snprintf(pmsg, sizeof(pmsg), "Writing Module Software - Keep Key ON (%lu%%)...",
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
        toastMsg("CHECKSUM VERIFICATION FAILED BEFORE RESTART");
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

// ---- Centralized Live-Vehicle Connection Gate & Exclusive Bus Silence -------
struct ScopedHandheldExclusiveWriteLock {
    ScopedHandheldExclusiveWriteLock() {
        (void)g_dongle.setDiagLock(true, true);
    }
    ~ScopedHandheldExclusiveWriteLock() {
        (void)g_dongle.setDiagLock(false, false);
    }
};

gunk_vtis::IsotpTransceiveFn makeHandheldVtisIsotpCb() {
    return [](uint8_t bus, uint16_t txId, uint16_t rxId,
              const uint8_t* txPdu, uint16_t txLen,
              std::vector<uint8_t>& rxOut, uint8_t* outNrc, uint32_t timeoutMs) -> bool {
        rxOut.clear();
        if (outNrc) *outNrc = 0U;
        uint8_t rxBuf[128]{};
        uint16_t rxLen = 0U;
        if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs, outNrc)) {
            return false;
        }
        rxOut.assign(rxBuf, rxBuf + rxLen);
        return true;
    };
}

gunk_vtis::SeedKeySolverFn makeHandheldVtisKeySolverCb() {
    return [](uint16_t algo, uint16_t seed, uint16_t& outKey) -> bool {
        char err[32]{};
        return secVaultCalcSeedKey(seed, algo, outKey, err, sizeof(err)) && (seed == 0U || outKey != 0U);
    };
}

gunk_vtis::SleepMsFn makeHandheldVtisSleepCb() {
    return [](uint32_t ms) {
        if (ms > 0U) vTaskDelay(pdMS_TO_TICKS(ms));
    };
}

gunk_vtis::LiveVehicleGateState captureHandheldLiveGateState() {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool linkLive = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    if (!linkLive || ls.vbatMv < 6000U) {
        s_v25.carProfileLoaded = false;
    } else if (!s_v25.carProfileLoaded && strlen(ls.snoopedVin) == 17U && (ls.pbusOnline || ls.ibusOnline)) {
        strncpy(s_v25.carVin, ls.snoopedVin, 17U);
        s_v25.carVin[17]       = '\0';
        s_v25.carPlatformCode  = gunk_vtis::classifyVehiclePlatformFromVin(s_v25.carVin);
        s_v25.carProfileLoaded = true;
    }

    gunk_vtis::LiveVehicleGateState st{};
    st.link_active        = linkLive;
    st.live_vbat_mv       = ls.vbatMv;
    st.ign_on_hint        = ls.ignKeyOn || (ls.ign060Word != 0U);
    st.live_rpm           = ls.liveRpm;
    st.live_speed_kph10   = ls.liveSpeedKph10;
    st.car_profile_loaded = s_v25.carProfileLoaded;
    strncpy(st.profile_vin, s_v25.carVin, 17U);
    st.profile_vin[17] = '\0';
    return st;
}

void syncPostWriteRegistryF8() {
    if (!s_v25.carProfileLoaded) return;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.vbatMv < 10200U || ls.liveRpm > 0U) return;
    (void)gunk_vtis::gunkFastReadCarAndManifest(
        nullptr, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(),
        makeHandheldVtisSleepCb(), ls.vbatMv, /*runStage2LiveVerify=*/true, /*autoSyncBackToCimF8=*/true);
}

void ensureSavedDonorKeyLoaded() {
    if (s_v25.savedDonorLoaded) return;
    s_v25.savedDonorLoaded = true;
    s_v25.savedDonorValid  = false;
    Preferences p;
    if (p.begin("gd_shkey", true)) {
        SavedSharedKeyProfile tmp{};
        if (p.getBytes("donor", &tmp, sizeof(tmp)) == sizeof(tmp) &&
            tmp.magic == 0x4B53U && tmp.version == 1U &&
            tmp.crc16 == computeRegCrc16Ccitt(reinterpret_cast<const uint8_t*>(&tmp), 32U)) {
            s_v25.savedDonorKey   = tmp;
            s_v25.savedDonorValid = true;
        }
        p.end();
    }
}

void persistSavedDonorKey(const SavedSharedKeyProfile& prof) {
    s_v25.savedDonorKey    = prof;
    s_v25.savedDonorValid  = true;
    s_v25.savedDonorLoaded = true;
    Preferences p;
    if (p.begin("gd_shkey", false)) {
        p.putBytes("donor", &prof, sizeof(prof));
        p.end();
    }
}

bool flashOnePassModuleByIndex(int modIdx) {
    const uint8_t reqBus = (modIdx == 0) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
    static constexpr uint16_t kGateTxs[7] = {0x245U, 0x249U, 0x24FU, 0x245U, 0x242U, 0x243U, 0x246U};
    const uint16_t reqTx = (modIdx >= 0 && modIdx < 7) ? kGateTxs[modIdx] : 0x245U;
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(reqBus, reqTx, reqTx + 0x400U, true, true, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return false;
    }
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
    if (ls.vbatMv < 10700U) {
        toastMsg("CONNECT 12V MAINTAINER (VBAT >= 10.7V)");
        return false;
    }

    auto buildUecBlkFromStaged = [&](const UecExtraOpts& u) -> GunkModOptionBlock {
        const uint8_t vreg = (u.drlVoltIdx >= 4U) ? GUNK_VREG_DC_100_LOCK
                           : ((u.nightVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6);
        const bool r5On = u.r5RemoteStartEn && u.r5HwConfirmed;
        GunkModOptionBlock b = gunk_fw::makeUecOptionBlock(
            u.cornerMode != 0U, 28U, true, 25U, true,
            u.bulbMode, u.bulbMode, u.bulbMode, vreg, r5On);
        b.param8 = static_cast<uint8_t>((u.cornerMode & 0x03U) |
                                        ((u.drlVoltIdx & 0x07U) << 2U) |
                                        ((u.nightVoltIdx & 0x03U) << 5U) |
                                        0x80U);
        b.param7 = r5On ? kUecOptP7R5ArmMagic : static_cast<uint8_t>(u.nightVoltIdx & 0x03U);
        finalizeGunkOptionBlock(b, kGunkModIdUec,
                                (u.cornerMode != 0U) || (u.bulbMode != 0U) || (vreg != 0U) || r5On);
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
    static constexpr uint16_t kFlashTxs[7] = {0x245U, 0x249U, 0x24FU, 0x245U, 0x242U, 0x243U, 0x246U};
    const uint16_t flashTx = (modIdx >= 0 && modIdx < 7) ? kFlashTxs[modIdx] : 0x245U;
    s_v25.flashWriteActive = true;
    flashFlightBeginJob(kModFlightTag[(modIdx >= 0 && modIdx < 7) ? modIdx : 0], flashBus, flashTx, "gunk_1pass_flash");
    (void)g_dongle.setDiagLock(true, true);
    bool ok = false;
    if (modIdx == 0) {
        ok = flashOnePassCimHandheld();
    } else if (modIdx == 1) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (loadIbusModuleGbfsFromSd(1, drv, rawApp) &&
            gunk_fw::buildPatchedAnyRecGbf(rawApp, false, buildRecBlkFromStaged(s_v25.recStaged), modApp, wErr)) {
            char gErr[160]{};
            const uint32_t addr = boot_guard::rdBe32Ind(modApp.data() + 12);
            const uint32_t slen = boot_guard::rdBe32Ind(modApp.data() + 16);
            if (!boot_guard::verifyNoBootloaderOverlap(boot_guard::GUNK_GUARD_ECU_REC, addr, slen,
                                                       boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
                toastMsg(gErr);
            } else {
                ok = streamIbusGbfModule(0x249U, 240U, true, drv, modApp, 0xFF00U, 0x0349U);
            }
        } else {
            toastMsg("MISSING REAR FUSEBOX (REC) PACKAGE ON MEMORY CARD");
        }
    } else if (modIdx == 2) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (loadIbusModuleGbfsFromSd(2, drv, rawApp) &&
            gunk_fw::buildPatchedUec12783250Be(rawApp, false, buildUecBlkFromStaged(s_v25.uecStaged), modApp, wErr)) {
            char gErr[160]{};
            const uint32_t addr = boot_guard::rdBe32Ind(modApp.data() + 12);
            const uint32_t slen = boot_guard::rdBe32Ind(modApp.data() + 16);
            if (!boot_guard::verifyNoBootloaderOverlap(boot_guard::GUNK_GUARD_ECU_UEC, addr, slen,
                                                       boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
                toastMsg(gErr);
            } else {
                ok = streamIbusGbfModule(0x24FU, 240U, true, drv, modApp, 0xFF00U, 0x034FU);
            }
        } else {
            toastMsg("MISSING FRONT FUSEBOX (UEC) PACKAGE ON MEMORY CARD");
        }
    } else if (modIdx == 3) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (loadIbusModuleGbfsFromSd(3, drv, rawApp) &&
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
                ok = streamIbusGbfModule(0x245U, 512U, false, drv, modApp, 0xFF00U, 0U);
            }
        } else {
            toastMsg("MISSING CLIMATE UNIT (ACC) PACKAGE ON MEMORY CARD");
        }
    } else {
        toastMsg("USE CHANGE MODULE SETTINGS FOR CODING OPTIONS");
    }
    (void)g_dongle.setDiagLock(false, false);
    s_v25.flashWriteActive = false;
    flashFlightEndJob(ok, s_v25.status);

    if (ok) {
        if (modIdx >= 0 && modIdx < 7) s_v25.gunked[modIdx] = true;
        setStatusMsg("Clearing Neighbor Fault Codes & Syncing Car Registry...");
        gunkV245SweepPostFlashTransientUCodes(1500U);
        syncPostWriteRegistryF8();
        setStatusMsg("Custom Upgrade Complete - Neighbor Faults Cleared");
        toastMsg(modIdx == 0 ? "STEERING UNIT UPGRADED (LOCK DELETE ACTIVE)"
                             : "CUSTOM UPGRADE COMPLETE & FAULTS CLEARED");
    }
    return ok;
}

// Background Background Calibrator Restore Factory Stock Software (03_CIM + I-Bus UEC/REC/ACC/BCM/Doors/MIU)
void jobOfflineSpsProgramCim(int);

void jobRestoreFactoryStockBySubMod(int subMod) {
    uint8_t gateBus = GD_BUS_PBUS_500K;
    uint16_t gateTx = 0x245U;
    int gateGIdx    = 0;
    extern void getSubModBusAndTx(int, uint8_t&, uint16_t&, int&);
    if (subMod == 0)      { gateBus = GD_BUS_PBUS_500K;  gateTx = 0x245U; gateGIdx = 0; }
    else if (subMod == 1) { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x24FU; gateGIdx = 2; }
    else if (subMod == 2) { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x249U; gateGIdx = 1; }
    else if (subMod == 3) { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x245U; gateGIdx = 3; }
    else if (subMod == 4) { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x242U; gateGIdx = 4; }
    else if (subMod == 5) { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x243U; gateGIdx = 5; }
    else                  { gateBus = GD_BUS_IBUS_SWCAN; gateTx = 0x246U; gateGIdx = 6; }
    (void)gateGIdx;

    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(gateBus, gateTx, gateTx + 0x400U, true, true, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    if (!s_v25.tenderConfirmed) { toastMsg("CONFIRM 12V BATTERY CHARGER FIRST"); return; }

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
        toastMsg("STOP ENGINE (0 RPM) BEFORE RESTORING SOFTWARE");
        return;
    }
    if (ls.vbatMv < 10700U) {
        toastMsg("CONNECT 12V BATTERY CHARGER (>= 10.7V)");
        return;
    }

    if (subMod == 0) {
        // Restore stock 12842079AA via background Background Calibrator + Cross-Flash Shield + Key Backup + blkx_stage
        jobOfflineSpsProgramCim(1);
        return;
    }

    // Map activeSub (1=UEC->2, 2=REC->1, 3=ACC->3, 4=BCM->4, 5=Doors->5, 6=MIU->6)
    const int gIdx = (subMod == 1) ? 2 : ((subMod == 2) ? 1 : subMod);
    static constexpr const char* kSpsTags[7]  = {"03_CIM", "05_REC", "04_UEC", "16_ACC", "06_BCM", "17_DDM", "08_MIU"};
    static constexpr uint32_t    kStockPns[7] = {12842079UL, 12772126UL, 12783250UL, 12758248UL, 12779986UL, 12777211UL, 12763132UL};
    static constexpr uint16_t    kTxs[7]      = {0x245U, 0x249U, 0x24FU, 0x245U, 0x242U, 0x243U, 0x246U};
    static constexpr uint16_t    kAlgos[7]    = {0x0365U, 0xFF00U, 0xFF00U, 0xFF00U, 0x0342U, 0x0339U, 0xFF00U};
    static constexpr uint16_t    kAltAlgos[7] = {0U, 0x0349U, 0x034FU, 0U, 0U, 0U, 0x0341U};

    if (gIdx < 1 || gIdx >= 7) return;
    std::vector<uint8_t> drv, stockApp;
    uint32_t matchedTargetPn = 0UL;
    if (!loadIbusModuleGbfsFromSd(gIdx, drv, stockApp, &matchedTargetPn)) {
        // For BCM / Doors, fall back to restoring saved stock coding backup if no full GBF package is onboard/SD
        if (subMod == 4 || subMod == 5) {
            extern void jobRestoreStockBcmSettings(int);
            jobRestoreStockBcmSettings(0);
            return;
        }
        toastMsg("FACTORY STOCK PACKAGE NOT FOUND ONBOARD OR ON SD");
        return;
    }
    const uint32_t shieldTargetPn = (matchedTargetPn != 0UL) ? matchedTargetPn : kStockPns[gIdx];

    setStatusMsg("Checking Key & Part Number...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());

    const gunk_vtis::SpsTargetDef* tDef = gunk_vtis::findSaab93SpsTarget(kSpsTags[gIdx], 1U, kTxs[gIdx]);
    if (tDef) {
        gunk_vtis::LiveEcuSpsInfo live{};
        auto isotpCb = [](uint8_t bus, uint16_t txId, uint16_t rxId,
                          const uint8_t* txPdu, uint16_t txLen,
                          std::vector<uint8_t>& rxOut, uint8_t* outNrc, uint32_t timeoutMs) -> bool {
            rxOut.clear();
            uint8_t rxBuf[128]{};
            uint16_t rxLen = 0U;
            if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs, outNrc)) {
                return false;
            }
            rxOut.assign(rxBuf, rxBuf + rxLen);
            return true;
        };
        if (!gunk_vtis::gatherLiveEcuSpsInfo(*tDef, isotpCb, live)) {
            toastMsg("MODULE NOT RESPONDING - CHECK KEY IS ON");
            return;
        }
        const gunk_vtis::CrossFlashVerdict shield = gunk_vtis::evaluateIbusModuleCrossFlashShield(kSpsTags[gIdx], shieldTargetPn, live);
        if (!shield.allowed) {
            toastMsg(shield.reason.c_str());
            return;
        }
    }

    const uint16_t chunkB = (gIdx == 3 || gIdx == 6) ? 512U : 240U;
    const bool postAe     = (gIdx == 1 || gIdx == 2);

    s_v25.flashWriteActive = true;
    flashFlightBeginJob(kModFlightTag[gIdx], GD_BUS_IBUS_SWCAN, kTxs[gIdx], "restore_stock_sps");
    (void)g_dongle.setDiagLock(true, true);
    const bool ok = streamIbusGbfModule(kTxs[gIdx], chunkB, postAe, drv, stockApp, kAlgos[gIdx], kAltAlgos[gIdx]);
    (void)g_dongle.setDiagLock(false, false);
    s_v25.flashWriteActive = false;
    flashFlightEndJob(ok, s_v25.status);

    if (ok) {
        s_v25.gunked[gIdx] = false;
        setStatusMsg("Clearing Neighbor Fault Codes & Syncing Car Registry...");
        gunkV245SweepPostFlashTransientUCodes(1500U);
        syncPostWriteRegistryF8();
        setStatusMsg("Factory Stock Software Restored");
        toastMsg("FACTORY STOCK SOFTWARE RESTORED");
    }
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

// Sub-250ms Two-Stage READ CAR + On-CIM DID 0xF8 Gunked Sweep & Auto-Heal
void jobCheckCarModules(int arg) {
    const bool silentAuto = (arg != 0);
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!((ls.usbAttached || ls.bleConnected) && ls.protoReady) || ls.vbatMv < 8000U) {
        s_v25.carProfileLoaded = false;
        setStatusMsg(gunk_vtis::kLiveCarGateBlockMsg);
        if (!silentAuto) toastMsg(gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }

    setStatusMsg("Reading Car & Module Status...");
    ScopedHandheldExclusiveWriteLock busSilence;

    auto cobsFastRpc = [](uint8_t cmd, const void* pay, uint16_t payLen,
                          uint8_t& outRspCmd, std::vector<uint8_t>& outRsp, uint32_t timeoutMs) -> bool {
        uint8_t rbuf[256]{};
        uint16_t got = 0U;
        if (!g_dongle.rpc(cmd, pay, payLen, GD_RSP_FAST_CAR_SCAN, rbuf, sizeof(rbuf), got, timeoutMs)) {
            return false;
        }
        outRspCmd = GD_RSP_FAST_CAR_SCAN;
        outRsp.assign(rbuf, rbuf + got);
        return true;
    };

    const gunk_vtis::FastCarManifestResult fast = gunk_vtis::gunkFastReadCarAndManifest(
        cobsFastRpc, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(),
        makeHandheldVtisSleepCb(), ls.vbatMv, /*runStage2LiveVerify=*/true, /*autoSyncBackToCimF8=*/true);

    if (!fast.ok || fast.scan.cim_online == 0U) {
        s_v25.carProfileLoaded = false;
        setStatusMsg(gunk_vtis::kLiveCarGateBlockMsg);
        if (!silentAuto) toastMsg(gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }

    s_v25.carProfileLoaded = true;
    s_v25.lastFastScan     = fast.scan;
    strncpy(s_v25.carVin, fast.scan.vin, 17U);
    s_v25.carVin[17]      = '\0';
    s_v25.carModelYear    = fast.scan.model_year;
    s_v25.carPlatformCode = fast.scan.platform_code;
    s_v25.carCimEra       = fast.scan.cim_era;
    s_v25.lastScanUs      = fast.scan.stage1_us + fast.scan.stage2_us;

    if (ensureOnboardGpackOpen()) {
        s_v25.gpackReport = gunk_gpack::evaluateCarAgainstGpack(s_onboardGpack, fast.scan);
    } else {
        s_v25.gpackReport = {};
    }

    if (strlen(s_v25.carVin) == 17U) {
        (void)handheldGarageRecordDetectedVin(s_v25.carVin, WIZ_PLAT_9440,
                                              s_v25.carModelYear ? s_v25.carModelYear : 2006U);
    }

    // Map GD_FMOD_* (0=CIM, 1=UEC, 2=REC, 3=ACC, 4=BCM, 5=MIU, 6=DDM) -> s_v25 gunkIdx (0=CIM, 1=REC, 2=UEC, 3=ACC, 4=BCM, 5=Doors, 6=MIU)
    static constexpr uint8_t kFmodToGunkIdx[7] = {0U, 2U, 1U, 3U, 4U, 6U, 5U};
    int onlineCnt = 0;
    int customCnt = 0;
    for (uint8_t fm = 0U; fm < 7U; ++fm) {
        const uint8_t gi      = kFmodToGunkIdx[fm];
        const bool    isOn    = (fast.scan.live_online_mask16 & (1U << fm)) != 0U;
        const bool    isGunk  = (fast.scan.live_gunked_mask16 & (1U << fm)) != 0U;
        s_v25.probed[gi]      = true;
        s_v25.online[gi]      = isOn;
        s_v25.gunked[gi]      = isGunk;
        const uint32_t swPn   = fast.scan.mods[fm].sw_pn ? fast.scan.mods[fm].sw_pn : fast.scan.mods[fm].hw_pn;
        if (swPn != 0UL) {
            snprintf(s_v25.oemSw[gi], sizeof(s_v25.oemSw[gi]), "%lu", static_cast<unsigned long>(swPn));
        }
        if (isOn)   onlineCnt++;
        if (isGunk) customCnt++;
    }

    // Also pull current Cluster Info HUD config from GunkDong
    {
        GdClusterHudCfg hcfg{};
        uint16_t got = 0U;
        if (g_dongle.rpc(GD_CMD_CLUSTER_HUD_GET, nullptr, 0U, GD_RSP_CLUSTER_HUD_CFG, &hcfg, sizeof(hcfg), got, 200U) &&
            got >= 4U) {
            s_v25.miuBase.clusterHudOn     = (hcfg.hud_enable != 0U);
            s_v25.miuBase.clusterHudPage   = static_cast<uint8_t>(hcfg.active_page % GD_CHUD_PAGE_COUNT);
            s_v25.miuStaged.clusterHudOn   = s_v25.miuBase.clusterHudOn;
            s_v25.miuStaged.clusterHudPage = s_v25.miuBase.clusterHudPage;
        }
    }

    // Background Auto-SAS on existing working /tech2/gunk_tech2_work.bin whenever live VIN is read with key ON!
    // Never probe an empty SD slot or clone a 32 MB master image during background Auto-READ CAR.
    if (fast.scan.ign_on != 0U && strlen(s_v25.carVin) == 17U) {
        if (boardHalSdMounted()) {
            Spi2Guard guard(true);
            if (SD.exists(SAS_WORKING_CARD_PATH)) {
                uint8_t ssa714[gunk_vtis::kTech2SsaRecordBytes]{};
                if (sasReadSsaNoLock(SAS_WORKING_CARD_PATH, ssa714)) {
                    gunk_vtis::SasGrantSummary sasSum{};
                    if (gunk_vtis::authorizeOfflineSsa714(
                            ssa714, s_v25.carVin, makeHandheldVtisKeySolverCb(),
                            nullptr, true, sasSum)) {
                        File wf = SD.open(SAS_WORKING_CARD_PATH, "r+");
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

    if (s_v25.gpackReport.pack_loaded &&
        (s_v25.gpackReport.stock_updates_ready_cnt > 0U || s_v25.gpackReport.gunk_upgrades_ready_cnt > 0U)) {
        setStatusMsg(s_v25.gpackReport.headline.c_str());
    } else {
        setStatusMsg(fast.summary.c_str());
    }
    char msg[64];
    if (s_v25.gpackReport.pack_loaded && s_v25.gpackReport.stock_updates_ready_cnt > 0U) {
        snprintf(msg, sizeof(msg), "%u %s (%u Stock Update%s Ready)",
                 static_cast<unsigned>(s_v25.carModelYear ? s_v25.carModelYear : 2006U),
                 (s_v25.carPlatformCode == 2U) ? "BLS" : "9-3",
                 static_cast<unsigned>(s_v25.gpackReport.stock_updates_ready_cnt),
                 (s_v25.gpackReport.stock_updates_ready_cnt == 1U) ? "" : "s");
    } else {
        snprintf(msg, sizeof(msg), "%u %s (%d Online, %d Custom)",
                 static_cast<unsigned>(s_v25.carModelYear ? s_v25.carModelYear : 2006U),
                 (s_v25.carPlatformCode == 2U) ? "9460" : "9440",
                 onlineCnt, customCnt);
    }
    if (!silentAuto) {
        toastMsg(msg);
    }
}

void jobFlashModuleOrAll(int arg) {
    if (arg < 0) {
        int done = 0;
        for (int i = 0; i < 4; ++i) {
            if (!s_v25.gunked[i] && flashOnePassModuleByIndex(i)) done++;
        }
        char msg[56];
        snprintf(msg, sizeof(msg), "ALL CUSTOM UPGRADES DONE (%d MODULE%s)", done, (done == 1) ? "" : "S");
        toastMsg(msg);
    } else {
        (void)flashOnePassModuleByIndex(arg);
    }
}

void ensureTechHexLoaded() {
    if (s_v25.techHexLoaded) return;
    s_v25.techHexLoaded = true;
    Preferences prefs;
    if (prefs.begin("gd_ux", true)) {
        s_v25.techHexView = prefs.getBool("tech_hex", false);
        prefs.end();
    } else {
        s_v25.techHexView = false;
    }
}

// Read-only passive wheel button listener: populates staged picker in RAM ONLY — ZERO writes to CIM!
void jobDetectWheelButtonReadOnly(int forDown) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg(forDown ? "Press Steering Wheel Button for Downshift (-)..."
                         : "Press Steering Wheel Button for Upshift (+)...");
    (void)g_dongle.pulseHvwu(160U);
    const bool bleSniff = g_dongle.isBleLinkActive();
    if (bleSniff) {
        const uint16_t kWheelId290 = 0x290U;
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, false);
        (void)g_dongle.configureRawCanFilter(
            GD_RAW_FLT_ENABLE_IBUS | GD_RAW_FLT_USE_EXPLICIT, 16U, &kWheelId290, 1U);
    } else {
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    }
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
    if (bleSniff) {
        (void)g_dongle.disableRawCanStream();
    }
    if (gotBtn == CIM_WBTN_OFF) {
        toastMsg("NO STEERING WHEEL BUTTON DETECTED");
        return;
    }
    const uint8_t other = forDown ? s_v25.cimStaged.upBtn : s_v25.cimStaged.dnBtn;
    if (gotBtn == other) {
        toastMsg("UPSHIFT & DOWNSHIFT MUST USE DIFFERENT BUTTONS");
        return;
    }
    if (forDown) s_v25.cimStaged.dnBtn = gotBtn;
    else         s_v25.cimStaged.upBtn = gotBtn;
    if (s_v25.cimStaged.mautoMode == CIM_MAUTO_UI_OFF) {
        s_v25.cimStaged.mautoMode = CIM_MAUTO_UI_ACTIVE_MGATE;
    }
    s_v25.detectForDown = !forDown;

    char msg[60];
    snprintf(msg, sizeof(msg), "Staged %s: %s (Tap Save Settings)",
             forDown ? "Down (-)" : "Up (+)", cimWheelBtnPlainLabelA(gotBtn));
    toastMsg(msg);
}

// Map activeSub (0=CIM, 1=UEC, 2=REC, 3=ACC, 4=BCM, 5=Doors, 6=MIU) -> bus, txId & gunkIdx
void getSubModBusAndTx(int subMod, uint8_t& outBus, uint16_t& outTx, int& outGunkIdx) {
    if (subMod == 0)      { outBus = GD_BUS_PBUS_500K;  outTx = 0x245U; outGunkIdx = 0; }
    else if (subMod == 1) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x24FU; outGunkIdx = 2; }
    else if (subMod == 2) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x249U; outGunkIdx = 1; }
    else if (subMod == 3) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x245U; outGunkIdx = 3; }
    else if (subMod == 4) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x242U; outGunkIdx = 4; }
    else if (subMod == 5) { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x243U; outGunkIdx = 5; }
    else                  { outBus = GD_BUS_IBUS_SWCAN; outTx = 0x246U; outGunkIdx = 6; }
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

    setStatusMsg("Checking Key & Reading Module Settings...");
    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
    }

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;

    if (subMod == 4 || subMod == 5) {
        if (subMod == 4 && isHandheldEffectiveOgPin8()) {
            toastMsg("OLDER 9-3 / 9-5 BODY: CHOOSE SETTINGS & SAVE");
            return;
        }
        bool gotAny = false;
        BcmExtraOpts b = s_v25.bcmBase;
        const uint8_t req08[2] = {0x1AU, 0x08U};
        const uint8_t req41[2] = {0x1AU, 0x41U};
        if (handheldIsotpTransceive(bus, 0x242U, 0x642U, req08, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            b.euFobWindows  = (rx[2] & 0x04U) != 0U;
            b.speedAutoLock = (rx[2] & 0x10U) != 0U;
            gotAny = true;
        } else if (handheldIsotpTransceive(bus, 0x242U, 0x642U, req41, 2U, rx, sizeof(rx), rxLen, 700U) &&
                   rxLen >= 4U && rx[0] == 0x5AU) {
            b.speedAutoLock = (rx[2] & 0x01U) != 0U;
            b.euFobWindows  = (rx[3] & 0x04U) != 0U;
            gotAny = true;
        }
        const uint8_t req62[2] = {0x1AU, 0x62U};
        for (uint16_t dTx : k9440DoorTxs) {
            if (handheldIsotpTransceive(bus, dTx, dTx + 0x400U, req62, 2U, rx, sizeof(rx), rxLen, 450U) &&
                rxLen >= 3U && rx[0] == 0x5AU) {
                b.doorAntiPinch = (rx[2] != 0U) || (rxLen > 3U && rx[3] != 0U);
                gotAny = true;
                break;
            }
        }
        const uint8_t req04[2] = {0x1AU, 0x04U};
        if (handheldIsotpTransceive(bus, 0x24FU, 0x64FU, req04, 2U, rx, sizeof(rx), rxLen, 500U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            b.drlMode = static_cast<uint8_t>(rx[2] & 0x03U);
            if (b.drlMode > 2U) b.drlMode = 0U;
            gotAny = true;
        }
        if (!gotAny) {
            toastMsg(subMod == 5 ? "DOOR MODULES NOT RESPONDING - CHECK KEY ON"
                                 : "BODY MODULE NOT RESPONDING - CHECK KEY ON");
            return;
        }
        s_v25.bcmBase   = b;
        s_v25.bcmStaged = b;
        toastMsg(subMod == 5 ? "READ CURRENT DOOR SETTINGS"
                             : "READ CURRENT BODY & LOCK SETTINGS");
        return;
    }

    if (subMod == 6) {
        const uint8_t req41[2] = {0x1AU, 0x41U};
        if (!handheldIsotpTransceive(bus, 0x246U, 0x646U, req41, 2U, rx, sizeof(rx), rxLen, 700U) ||
            rxLen < 3U || rx[0] != 0x5AU) {
            toastMsg("GAUGE CLUSTER NOT RESPONDING - CHECK KEY ON");
            return;
        }
        MiuExtraOpts m{};
        m.speedWarnIdx = static_cast<uint8_t>(rx[2] & 0x03U);
        if (m.speedWarnIdx > 2U) m.speedWarnIdx = 0U;
        m.shiftLight   = (rx[2] & 0x08U) != 0U;
        s_v25.miuBase   = m;
        s_v25.miuStaged = m;
        s_v25.online[6] = true;
        toastMsg("READ CURRENT GAUGE CLUSTER SETTINGS");
        return;
    }

    const uint8_t reqF7[2] = {0x1AU, kGunkOptDid};
    GunkModOptionBlock blk{};
    if (!handheldIsotpTransceive(bus, tx, rxId, reqF7, 2U, rx, sizeof(rx), rxLen, 800U) ||
        rxLen < 18U || rx[0] != 0x5AU || !validateGunkOptionBlock(&rx[2], 16U, &blk)) {
        toastMsg("CUSTOM UPGRADE NOT INSTALLED ON THIS MODULE YET");
        return;
    }
    if (gIdx >= 0 && gIdx < 7) s_v25.gunked[gIdx] = true;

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
        c.tcmTrigger        = (blk.param7 <= 3U) ? blk.param7 : CIM_TCM_BTN_OFF;
        c.pushStartOn       = (blk.param8 == 0U) || ((blk.param8 & kCimOptP8PushStartEn) != 0U);
        c.fob4thStartOn     = (blk.param8 == 0U) || ((blk.param8 & kCimOptP8Fob4thStartEn) != 0U);
        {
            const CimR5RemoteStartConfig r5 = decodeCimR5RemoteStartConfig(blk);
            c.r5HwConfirmed = r5.hwChecklistConfirmed;
            c.r5TrigMode    = r5.enabled ? r5.triggerMode : CIM_RS_TRIG_OFF;
            c.r5HoldMode    = r5.holdSecMode;
            c.r5IdleMode    = r5.idleMinMode;
        }
        s_v25.cimBase       = c;
        s_v25.cimStaged     = c;
        s_v25.cimSyncedOnce = true;
        toastMsg("READ CURRENT STEERING & KEY SETTINGS");
    } else if (subMod == 1) {
        UecExtraOpts u{};
        u.r5RemoteStartEn = isUecR5RemoteStartEnabled(blk);
        u.r5HwConfirmed   = u.r5RemoteStartEn;
        if ((blk.param8 & 0x80U) != 0U) {
            u.cornerMode   = static_cast<uint8_t>(blk.param8 & 0x03U);
            if (u.cornerMode > 2U) u.cornerMode = 1U;
            u.drlVoltIdx   = static_cast<uint8_t>((blk.param8 >> 2U) & 0x07U);
            if (u.drlVoltIdx > 4U) u.drlVoltIdx = 3U;
            u.nightVoltIdx = u.r5RemoteStartEn
                                 ? static_cast<uint8_t>((blk.param8 >> 5U) & 0x03U)
                                 : static_cast<uint8_t>(blk.param7 & 0x03U);
        } else {
            u.cornerMode   = ((blk.flags & 0x01U) != 0U) ? 1U : 0U;
            u.nightVoltIdx = (blk.param6 == GUNK_VREG_NIGHT_13V4) ? 3U : 1U;
            u.drlVoltIdx   = (blk.param6 == GUNK_VREG_DC_100_LOCK) ? 4U : 3U;
        }
        u.bulbMode      = (blk.param4 <= 2U) ? blk.param4 : 0U;
        s_v25.uecBase   = u;
        s_v25.uecStaged = u;
        toastMsg("READ CURRENT FRONT LIGHTING SETTINGS");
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
        toastMsg("READ CURRENT REAR LIGHTING SETTINGS");
    } else if (subMod == 3) {
        const Acc2StageConfig a = decodeAcc2StageOptionBlock(blk);
        s_v25.accBase   = a;
        s_v25.accStaged = a;
        toastMsg("READ CURRENT CLIMATE & SEAT SETTINGS");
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
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_IBUS_SWCAN, 0x242U, 0x642U, true, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    std::vector<uint8_t> raw;
    if (!readRawSdFile(kBcmStockBakPath, raw) || raw.size() != sizeof(BcmStockBackupBlob)) {
        toastMsg("NO SAVED FACTORY SETTINGS BACKUP FOUND");
        return;
    }
    BcmStockBackupBlob bak{};
    memcpy(&bak, raw.data(), sizeof(bak));
    if (bak.magic != 0x42434D42UL) {
        toastMsg("SAVED FACTORY BACKUP FILE IS INVALID");
        return;
    }
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;
    uint32_t restCnt = 0U;

    if (bak.bcmLen > 0U && bak.bcmLen <= 8U) {
        (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, bak.bcmTx, bak.bcmTx + 0x400U, 0x0342U);
        uint8_t pdu[10]{0x3BU, bak.bcmDid};
        memcpy(&pdu[2], bak.bcmData, bak.bcmLen);
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, bak.bcmTx, bak.bcmTx + 0x400U,
                                    pdu, static_cast<uint16_t>(2U + bak.bcmLen), rx, sizeof(rx), rxLen, 900U) &&
            rxLen >= 1U && rx[0] == 0x7BU) {
            restCnt++;
        }
    }
    if (bak.uec04Valid) {
        (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, 0xFF00U);
        const uint8_t pdu[3] = {0x3BU, 0x04U, bak.uec04Byte};
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, pdu, 3U, rx, sizeof(rx), rxLen, 800U) &&
            rxLen >= 1U && rx[0] == 0x7BU) {
            restCnt++;
        }
    }
    for (int d = 0; d < 4; ++d) {
        if (bak.doorLen[d] > 0U && bak.doorLen[d] <= 4U) {
            (void)unlockModule27Handheld(GD_BUS_IBUS_SWCAN, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U, 0x0339U);
            uint8_t pdu[6]{0x3BU, 0x62U};
            memcpy(&pdu[2], bak.doorData[d], bak.doorLen[d]);
            if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U,
                                        pdu, static_cast<uint16_t>(2U + bak.doorLen[d]), rx, sizeof(rx), rxLen, 700U) &&
                rxLen >= 1U && rx[0] == 0x7BU) {
                restCnt++;
            }
        }
    }
    toastMsg(restCnt > 0U ? "RESTORED FACTORY BODY & DOOR SETTINGS"
                          : "RESTORE FAILED - CHECK KEY IS ON");
}

void jobApplyConfirmedExtraModSettings(int subMod) {
    uint8_t bus = GD_BUS_PBUS_500K;
    uint16_t tx = 0x245U;
    int gIdx = 0;
    getSubModBusAndTx(subMod, bus, tx, gIdx);
    const uint16_t rxId = tx + 0x400U;

    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(bus, tx, rxId, true, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;

    setStatusMsg("Saving Module Settings - Keep Key ON...");
    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
    }

    uint8_t rx[32]{};
    uint16_t rxLen = 0U;

    if (subMod == 4 || subMod == 5) {
        if (subMod == 4 && isHandheldEffectiveOgPin8()) {
            s_v25.bcmBase.pin8TwiceLock = s_v25.bcmStaged.pin8TwiceLock;
            s_v25.bcmBase.pin8DiceMode  = s_v25.bcmStaged.pin8DiceMode;
            toastMsg("SAVED BODY & LOCK SETTINGS");
            return;
        }
        BcmStockBackupBlob bak{};
        bak.magic  = 0x42434D42UL;
        bak.bcmTx  = 0x242U;
        bak.bcmDid = 0x08U;

        const uint8_t r08[2] = {0x1AU, 0x08U};
        const uint8_t r41[2] = {0x1AU, 0x41U};
        if (handheldIsotpTransceive(bus, 0x242U, 0x642U, r08, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            bak.bcmLen = static_cast<uint8_t>(min<uint16_t>(8U, rxLen - 2U));
            memcpy(bak.bcmData, &rx[2], bak.bcmLen);
        } else if (handheldIsotpTransceive(bus, 0x242U, 0x642U, r41, 2U, rx, sizeof(rx), rxLen, 700U) &&
                   rxLen >= 4U && rx[0] == 0x5AU) {
            bak.bcmDid = 0x41U;
            bak.bcmLen = static_cast<uint8_t>(min<uint16_t>(8U, rxLen - 2U));
            memcpy(bak.bcmData, &rx[2], bak.bcmLen);
        }

        const uint8_t r04[2] = {0x1AU, 0x04U};
        if (handheldIsotpTransceive(bus, 0x24FU, 0x64FU, r04, 2U, rx, sizeof(rx), rxLen, 550U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            bak.uec04Valid = 1U;
            bak.uec04Byte  = rx[2];
        }

        const uint8_t r62[2] = {0x1AU, 0x62U};
        for (int d = 0; d < 4; ++d) {
            if (handheldIsotpTransceive(bus, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U, r62, 2U, rx, sizeof(rx), rxLen, 450U) &&
                rxLen >= 3U && rx[0] == 0x5AU) {
                bak.doorLen[d] = static_cast<uint8_t>(min<uint16_t>(4U, rxLen - 2U));
                memcpy(bak.doorData[d], &rx[2], bak.doorLen[d]);
            }
        }
        bak.pin8Twice = s_v25.bcmBase.pin8TwiceLock ? 1U : 0U;
        bak.pin8Dice  = s_v25.bcmBase.pin8DiceMode;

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
            if (handheldIsotpTransceive(bus, bak.bcmTx, bak.bcmTx + 0x400U,
                                        bcmCfg, static_cast<uint16_t>(2U + bak.bcmLen), rx, sizeof(rx), rxLen, 900U) &&
                rxLen >= 1U && rx[0] == 0x7BU) {
                wrCnt++;
            }
        }

        if (subMod == 4 && bak.uec04Valid) {
            const uint8_t new04 = static_cast<uint8_t>((bak.uec04Byte & 0xFCU) | (s_v25.bcmStaged.drlMode & 0x03U));
            const uint8_t pdu04[3] = {0x3BU, 0x04U, new04};
            (void)unlockModule27Handheld(bus, 0x24FU, 0x64FU, 0xFF00U, 0x034FU);
            if (handheldIsotpTransceive(bus, 0x24FU, 0x64FU, pdu04, 3U, rx, sizeof(rx), rxLen, 800U) &&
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
                if (handheldIsotpTransceive(bus, k9440DoorTxs[d], k9440DoorTxs[d] + 0x400U,
                                            dPdu, static_cast<uint16_t>(2U + bak.doorLen[d]), rx, sizeof(rx), rxLen, 700U) &&
                    rxLen >= 1U && rx[0] == 0x7BU) {
                    wrCnt++;
                }
            }
        }

        if (wrCnt == 0U) {
            toastMsg("MODULE SETTINGS SAVE REJECTED - CHECK KEY ON");
            return;
        }
        s_v25.bcmBase = s_v25.bcmStaged;
        toastMsg(subMod == 5 ? "SAVED DOOR & WINDOW SETTINGS"
                             : "SAVED BODY & LOCK SETTINGS");
        return;
    }

    if (subMod == 6) {
        // 1. Update GunkDong SW-CAN Cluster Info HUD (2007-2011 9440 & 9460 IPC)
        {
            GdClusterHudCfg hcfg{};
            hcfg.hud_enable     = s_v25.miuStaged.clusterHudOn ? 1U : 0U;
            hcfg.active_page    = static_cast<uint8_t>(s_v25.miuStaged.clusterHudPage % GD_CHUD_PAGE_COUNT);
            hcfg.comfort_blinks = 3U;
            hcfg.units_flags    = isHandheldTempUnitFahrenheit()
                                      ? static_cast<uint8_t>(GD_CHUD_UNIT_FAHRENHEIT | GD_CHUD_UNIT_PSI | GD_CHUD_UNIT_HP_LBFT)
                                      : 0U;
            GdClusterHudCfg hack{};
            uint16_t got = 0U;
            (void)g_dongle.rpc(GD_CMD_CLUSTER_HUD_CFG, &hcfg, sizeof(hcfg), GD_RSP_CLUSTER_HUD_CFG, &hack, sizeof(hack), got, 250U);
        }

        // 2. Apply Facelift IPC / MIU $3B 0x41 options with strict odometer EEPROM write-protection
        const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
        std::string ipcMsg;
        if (gunk_vtis::executeFaceliftIpcFeatureUnlock(
                gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb(),
                s_v25.miuStaged.turboBoostGauge, s_v25.miuStaged.shiftLight,
                s_v25.miuStaged.speedWarnIdx, ipcMsg)) {
            s_v25.miuBase = s_v25.miuStaged;
            syncPostWriteRegistryF8();
            toastMsg("SAVED GAUGE CLUSTER & HUD SETTINGS");
            return;
        }

        static constexpr uint8_t kMiuAlertDid = 0x41U;
        if (!gunk_vtis::isAllowedMiuWriteDid3B(kMiuAlertDid)) {
            toastMsg("PROTECTED GAUGE CLUSTER MEMORY BLOCKED");
            return;
        }
        uint8_t curByte = 0U;
        const uint8_t r41[2] = {0x1AU, kMiuAlertDid};
        if (handheldIsotpTransceive(bus, 0x246U, 0x646U, r41, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            curByte = rx[2];
        }
        if (!unlockModule27Handheld(bus, 0x246U, 0x646U, 0xFF00U, 0x0341U)) {
            toastMsg("GAUGE CLUSTER SECURITY UNLOCK FAILED");
            return;
        }
        const uint8_t nextByte = static_cast<uint8_t>(
            (curByte & 0xF4U) |
            (s_v25.miuStaged.speedWarnIdx & 0x03U) |
            (s_v25.miuStaged.shiftLight ? 0x08U : 0x00U));
        const uint8_t pdu[3] = {0x3BU, kMiuAlertDid, nextByte};
        if (handheldIsotpTransceive(bus, 0x246U, 0x646U, pdu, 3U, rx, sizeof(rx), rxLen, 900U) &&
            rxLen >= 1U && rx[0] == 0x7BU) {
            s_v25.miuBase = s_v25.miuStaged;
            syncPostWriteRegistryF8();
            toastMsg("SAVED GAUGE CLUSTER & HUD SETTINGS");
        } else {
            toastMsg("GAUGE CLUSTER SETTINGS REJECTED");
        }
        return;
    }

    GunkModOptionBlock blk{};
    if (subMod == 0) {
        const CimExtraOpts& c = s_v25.cimStaged;
        if (c.r5TrigMode != CIM_RS_TRIG_OFF && !c.r5HwConfirmed) {
            toastMsg("CONFIRM FUSE 24 + R5 + 15A DIODE (->R11:86)");
            return;
        }
        const uint8_t effUp = (c.mautoMode == CIM_MAUTO_UI_OFF) ? CIM_WBTN_OFF : c.upBtn;
        const uint8_t effDn = (c.mautoMode == CIM_MAUTO_UI_OFF) ? CIM_WBTN_OFF : c.dnBtn;
        if (effUp != CIM_WBTN_OFF && effUp == effDn) {
            toastMsg("UPSHIFT & DOWNSHIFT MUST USE DIFFERENT BUTTONS");
            return;
        }
        const uint8_t effMute = (c.mautoMode == CIM_MAUTO_UI_FULLTIME)
                                    ? CIM_MAUTO_MUTE_ALWAYS
                                    : CIM_MAUTO_MUTE_MGATE_AUTO;
        blk = makeDefaultCimOptionBlock(c.comfortOn, c.comfortFlash, 0U, true, true,
                                        effUp, effDn, effMute,
                                        c.noIcm, false, c.tcmTrigger, c.tcmChime,
                                        c.sclDelete);
        blk.param8 = static_cast<uint8_t>((c.pushStartOn ? kCimOptP8PushStartEn : 0U) |
                                          (c.fob4thStartOn ? kCimOptP8Fob4thStartEn : 0U) |
                                          (5U << 4U));
        CimR5RemoteStartConfig r5{};
        r5.enabled              = (c.r5TrigMode != CIM_RS_TRIG_OFF) && c.r5HwConfirmed;
        r5.hwChecklistConfirmed = c.r5HwConfirmed;
        r5.triggerMode          = (c.r5TrigMode == CIM_RS_TRIG_OFF) ? CIM_RS_TRIG_5X_LOCK : c.r5TrigMode;
        r5.holdSecMode          = c.r5HoldMode;
        r5.idleMinMode          = c.r5IdleMode;
        encodeCimR5RemoteStartConfig(blk, r5);
        finalizeGunkOptionBlock(blk, kGunkModIdCim, c.comfortOn);
    } else if (subMod == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        if (u.r5RemoteStartEn && !u.r5HwConfirmed) {
            toastMsg("CONFIRM FUSE 24 + R5 + 15A DIODE (->R11:86)");
            return;
        }
        const uint8_t vreg = (u.drlVoltIdx >= 4U) ? GUNK_VREG_DC_100_LOCK
                           : ((u.nightVoltIdx >= 2U) ? GUNK_VREG_NIGHT_13V4 : GUNK_VREG_BULB_SAVER_12V6);
        const bool r5On = u.r5RemoteStartEn && u.r5HwConfirmed;
        blk = gunk_fw::makeUecOptionBlock(u.cornerMode != 0U, 28U, true, 25U, true,
                                          u.bulbMode, u.bulbMode, u.bulbMode, vreg, r5On);
        blk.param8 = static_cast<uint8_t>((u.cornerMode & 0x03U) |
                                          ((u.drlVoltIdx & 0x07U) << 2U) |
                                          ((u.nightVoltIdx & 0x03U) << 5U) |
                                          0x80U);
        blk.param7 = r5On ? kUecOptP7R5ArmMagic : static_cast<uint8_t>(u.nightVoltIdx & 0x03U);
        finalizeGunkOptionBlock(blk, kGunkModIdUec,
                                (u.cornerMode != 0U) || (u.bulbMode != 0U) || (vreg != 0U) || r5On);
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
    const uint16_t f7PrimaryAlgo = (subMod == 0) ? 0x0365U : 0xFF00U;
    const uint16_t f7AltAlgo     = (subMod == 1) ? 0x034FU : ((subMod == 2) ? 0x0349U : 0U);
    if (!unlockModule27Handheld(bus, tx, rxId, f7PrimaryAlgo, f7AltAlgo)) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "27_unlock_failed");
        toastMsg("SECURITY UNLOCK FAILED - CHECK KEY ON");
        return;
    }
    uint8_t req3B[18]{};
    req3B[0] = 0x3BU;
    req3B[1] = kGunkOptDid;
    memcpy(&req3B[2], &blk, 16U);
    if (handheldIsotpTransceive(bus, tx, rxId, req3B, 18U, rx, sizeof(rx), rxLen, 900U) &&
        rxLen >= 2U && rx[0] == 0x7BU) {
        // Cooperative Dual-Module R5 Sync between Steering (CIM) and Front Fusebox (UEC)
        if (subMod == 0 || subMod == 1) {
            const bool wantR5 = (subMod == 0)
                ? ((s_v25.cimStaged.r5TrigMode != CIM_RS_TRIG_OFF) && s_v25.cimStaged.r5HwConfirmed)
                : (s_v25.uecStaged.r5RemoteStartEn && s_v25.uecStaged.r5HwConfirmed);
            const uint8_t pBus   = (subMod == 0) ? GD_BUS_IBUS_SWCAN : GD_BUS_PBUS_500K;
            const uint16_t pTx   = (subMod == 0) ? 0x24FU : 0x245U;
            const uint16_t pRxId = pTx + 0x400U;
            if (pBus == GD_BUS_IBUS_SWCAN) {
                (void)g_dongle.pulseHvwu(160U);
                (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
            } else {
                (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
            }
            const uint8_t reqP1A[2] = {0x1AU, kGunkOptDid};
            uint8_t prx[32]{};
            uint16_t prxLen = 0U;
            GunkModOptionBlock pBlk{};
            bool pSynced = false;
            if (handheldIsotpTransceive(pBus, pTx, pRxId, reqP1A, 2U, prx, sizeof(prx), prxLen, 800U) &&
                prxLen >= 18U && prx[0] == 0x5AU && prx[1] == kGunkOptDid &&
                validateGunkOptionBlock(&prx[2], 16U, &pBlk)) {
                if (subMod == 0) {
                    setUecR5RemoteStartEnabled(pBlk, wantR5);
                    finalizeGunkOptionBlock(pBlk, kGunkModIdUec, ((pBlk.mod_id_en & 0x80U) != 0U) || wantR5);
                } else {
                    CimR5RemoteStartConfig r5 = decodeCimR5RemoteStartConfig(pBlk);
                    r5.enabled              = wantR5;
                    r5.hwChecklistConfirmed = wantR5;
                    if (wantR5 && r5.triggerMode == CIM_RS_TRIG_OFF) r5.triggerMode = CIM_RS_TRIG_5X_LOCK;
                    encodeCimR5RemoteStartConfig(pBlk, r5);
                    finalizeGunkOptionBlock(pBlk, kGunkModIdCim, (pBlk.mod_id_en & 0x80U) != 0U);
                }
                const uint16_t pAlgo = (subMod == 0) ? 0xFF00U : 0x0365U;
                const uint16_t pAlt  = (subMod == 0) ? 0x034FU : 0U;
                if (unlockModule27Handheld(pBus, pTx, pRxId, pAlgo, pAlt)) {
                    uint8_t pReq3B[18]{0x3BU, kGunkOptDid};
                    memcpy(&pReq3B[2], &pBlk, 16U);
                    if (handheldIsotpTransceive(pBus, pTx, pRxId, pReq3B, 18U, prx, sizeof(prx), prxLen, 900U) &&
                        prxLen >= 2U && prx[0] == 0x7BU) {
                        pSynced = true;
                        s_v25.gunked[(subMod == 0) ? 2 : 0] = true;
                    }
                }
            }
            if (wantR5 && !pSynced) {
                // Fail-safe rollback so neither module stays half-armed!
                if (bus == GD_BUS_PBUS_500K) {
                    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
                } else {
                    (void)g_dongle.pulseHvwu(160U);
                    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
                }
                GunkModOptionBlock rb = blk;
                if (subMod == 0) {
                    CimR5RemoteStartConfig offCfg{};
                    offCfg.enabled = false;
                    encodeCimR5RemoteStartConfig(rb, offCfg);
                } else {
                    setUecR5RemoteStartEnabled(rb, false);
                }
                uint8_t rb3B[18]{0x3BU, kGunkOptDid};
                memcpy(&rb3B[2], &rb, 16U);
                (void)unlockModule27Handheld(bus, tx, rxId, f7PrimaryAlgo, f7AltAlgo);
                (void)handheldIsotpTransceive(bus, tx, rxId, rb3B, 18U, rx, sizeof(rx), rxLen, 900U);
                s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_OFF;
                s_v25.uecStaged.r5RemoteStartEn = false;
                s_v25.flashWriteActive = false;
                flashFlightEndJob(false, "r5_partner_not_upgraded");
                toastMsg("UPGRADE BOTH STEERING & FRONT FUSEBOX FIRST");
                return;
            }
            s_v25.uecStaged.r5RemoteStartEn = wantR5;
            s_v25.uecStaged.r5HwConfirmed   = wantR5 || s_v25.uecStaged.r5HwConfirmed;
            s_v25.uecBase.r5RemoteStartEn   = wantR5;
            s_v25.uecBase.r5HwConfirmed     = s_v25.uecStaged.r5HwConfirmed;
            if (!wantR5) s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_OFF;
            else if (s_v25.cimStaged.r5TrigMode == CIM_RS_TRIG_OFF) s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_5X_LOCK;
            s_v25.cimStaged.r5HwConfirmed   = wantR5 || s_v25.cimStaged.r5HwConfirmed;
            s_v25.cimBase.r5TrigMode        = s_v25.cimStaged.r5TrigMode;
            s_v25.cimBase.r5HwConfirmed     = s_v25.cimStaged.r5HwConfirmed;
        }
        s_v25.flashWriteActive = false;
        flashFlightEndJob(true, "applied_f7_ok");
        if (gIdx >= 0 && gIdx < 7) s_v25.gunked[gIdx] = true;
        if (subMod == 0)      { s_v25.cimBase = s_v25.cimStaged; s_v25.cimSyncedOnce = true; }
        else if (subMod == 1) { s_v25.uecBase = s_v25.uecStaged; }
        else if (subMod == 2) { s_v25.recBase = s_v25.recStaged; }
        else if (subMod == 3) { s_v25.accBase = s_v25.accStaged; }
        syncPostWriteRegistryF8();

        char ok[60];
        snprintf(ok, sizeof(ok), "SETTINGS SAVED (%lu ms)",
                 static_cast<unsigned long>(millis() - t0));
        toastMsg(ok);
    } else {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "3b_f7_rejected");
        toastMsg("INSTALL CUSTOM UPGRADE ON THIS MODULE FIRST");
    }
}

void jobTestUecR5Relay2s(int) {
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, false, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
        toastMsg("ENGINE MUST BE OFF FOR 2S RELAY R5 TEST");
        return;
    }
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
    if (!unlockModule27Handheld(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, 0xFF00U, 0x034FU)) {
        toastMsg("FRONT FUSEBOX SECURITY UNLOCK FAILED");
        return;
    }
    const GunkRemoteStartDiagCmd cmd = makeRemoteStartDiagCmd(GUNK_RS_OP_UEC_R5_TEST_2S);
    uint8_t pdu[10]{0x3BU, kGunkRemoteStartDid};
    memcpy(&pdu[2], &cmd, sizeof(cmd));
    uint8_t rx[32]{};
    uint16_t rxLen = 0U;
    if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, pdu, sizeof(pdu), rx, sizeof(rx), rxLen, 900U) &&
        rxLen >= 2U && rx[0] == 0x7BU) {
        toastMsg("R5 RELAY ACTIVE FOR 2.0S (AUTO-OFF AT 2S)");
        return;
    }
    const uint8_t r1A[2] = {0x1AU, kGunkRemoteStartDid};
    if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU, r1A, 2U, rx, sizeof(rx), rxLen, 650U) &&
        rxLen >= 10U && rx[0] == 0x5AU) {
        GunkRemoteStartDiagStatus st{};
        memcpy(&st, &rx[2], sizeof(st));
        toastMsg(gunkRsAbortCodeLabelA(st.abortCode));
        return;
    }
    toastMsg("R5 TEST BLOCKED - CHECK HOOD CLOSED & ENGINE OFF");
}

void jobToggleCimParkedRemoteStart(int) {
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_PBUS_500K, 0x245U, 0x645U, false, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const uint8_t r1A[2] = {0x1AU, kGunkRemoteStartDid};
    uint8_t rx[32]{};
    uint16_t rxLen = 0U;
    bool statusKnown = false;
    bool active = false;
    if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, r1A, 2U, rx, sizeof(rx), rxLen, 650U) &&
        rxLen >= 10U && rx[0] == 0x5AU) {
        GunkRemoteStartDiagStatus st{};
        memcpy(&st, &rx[2], sizeof(st));
        statusKnown = true;
        active = (st.state >= GUNK_CIM_RS_WAKE_WAIT_BUS && st.state <= GUNK_CIM_RS_RUNNING_GUARDED);
    }
    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
        toastMsg("STEERING SECURITY UNLOCK FAILED");
        return;
    }
    // M-13: If $1A 0xFC status read failed/timed out (!statusKnown), ALWAYS send REMOTE_STOP (never blind START)!
    const bool wantStop = (!statusKnown) || active;
    const GunkRemoteStartDiagCmd cmd = makeRemoteStartDiagCmd(wantStop ? GUNK_RS_OP_REMOTE_STOP : GUNK_RS_OP_REMOTE_START);
    uint8_t pdu[10]{0x3BU, kGunkRemoteStartDid};
    memcpy(&pdu[2], &cmd, sizeof(cmd));
    if (!handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, pdu, sizeof(pdu), rx, sizeof(rx), rxLen, 900U) ||
        rxLen < 2U || rx[0] != 0x7BU) {
        toastMsg("REQUIRES 2003-2006 AUTO STEERING UPGRADE");
        return;
    }
    delay(80);
    if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, r1A, 2U, rx, sizeof(rx), rxLen, 650U) &&
        rxLen >= 10U && rx[0] == 0x5AU) {
        GunkRemoteStartDiagStatus st{};
        memcpy(&st, &rx[2], sizeof(st));
        if (wantStop || st.abortCode == GUNK_RS_ABORT_USER_STOP) {
            toastMsg("REMOTE START STOPPED - RELAY R5 OPEN");
            return;
        }
        if (st.state >= GUNK_CIM_RS_WAKE_WAIT_BUS && st.state <= GUNK_CIM_RS_RUNNING_GUARDED) {
            toastMsg("REMOTE START ACTIVE (UNLOCK + KEY ON TO DRIVE)");
            return;
        }
        toastMsg(gunkRsAbortCodeLabelA(st.abortCode));
        return;
    }
    toastMsg(wantStop ? "REMOTE START STOP SENT" : "REMOTE START COMMAND SENT");
}

void refreshIskVaultCache() {
    s_v25.vaultCount = iskVaultLoadAll(s_v25.vaultEntries, 24U);
    if (s_v25.iskSourceIdx > static_cast<int>(s_v25.vaultCount)) {
        s_v25.iskSourceIdx = 0;
    }
}

// Card 1 Worker: Read & Save Key & Immobilizer Backup + Key Slot Viewer
void jobReadCim93Lc66Viewer(int) {
    ensure5IskDefaults();
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Saving Key & Immobilizer Backup...");
    uint8_t plain512[512]{};
    Cim93Lc66::Report rep{};
    char vinBuf[18]{};
    char savedPath[128]{};
    if (!readLiveCim512AndSaveBackup(vinBuf, plain512, rep, savedPath, sizeof(savedPath))) {
        toastMsg("KEY BACKUP READ FAILED - CHECK KEY IS ON");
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
    toastMsg("KEY & IMMOBILIZER BACKUP SAVED");
}

// Card 2 Worker: [Read Key in Ignition] (Live Transponder ID + Lock State + Saved Key Vault Match -> Staged Only!)
void jobReadKeyInIgnition(int) {
    ensure5IskDefaults();
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Checking Key in Ignition Switch...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    refreshIskVaultCache();

    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t reqVin[2] = {0x1AU, 0x90U};
    if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqVin, 2U, rx, sizeof(rx), rxLen, 700U) &&
        rxLen >= 19U && rx[0] == 0x5AU) {
        memcpy(s_v25.viewerVin, &rx[2], 17U);
        s_v25.viewerVin[17] = '\0';
    }

    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
        toastMsg("SECURITY UNLOCK FAILED - CHECK KEY IN IGNITION");
        return;
    }

    uint8_t rawIdeLe[4]{};
    uint8_t ideBe[4]{};
    const bool gotIde = readCim23SlicePbus(0x100909UL, 4U, rawIdeLe);
    if (gotIde) {
        ideBe[0] = rawIdeLe[3];
        ideBe[1] = rawIdeLe[2];
        ideBe[2] = rawIdeLe[1];
        ideBe[3] = rawIdeLe[0];
    }

    uint8_t keyBuf6[6]{};
    bool sawMikron = false;
    if (readCim23SlicePbus(0x100919UL, 6U, keyBuf6)) {
        static constexpr uint8_t kMikron[6] = {0x4DU, 0x49U, 0x4BU, 0x52U, 0x4FU, 0x4EU};
        sawMikron = (memcmp(keyBuf6, kMikron, 6U) == 0);
        memset(keyBuf6, 0, sizeof(keyBuf6));
    }
    uint8_t immoSt1 = 0U;
    const uint8_t req10[2] = {0x1AU, 0x10U};
    if (handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, req10, 2U, rx, sizeof(rx), rxLen, 600U) &&
        rxLen >= 4U && rx[0] == 0x5AU) {
        immoSt1 = rx[3];
    }

    uint8_t rec08Slice[21]{};
    if (readCim23SlicePbus(0x101352UL, 21U, rec08Slice)) {
        memcpy(s_v25.viewerNativeIds, rec08Slice, 20U);
        s_v25.viewerNativeCnt = (rec08Slice[20] <= 5U) ? rec08Slice[20] : 5U;
    }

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
        strcpy(s_v25.probeSummary, "NO KEY DETECTED IN IGNITION");
        toastMsg("INSERT KEY INTO IGNITION & RETRY");
        return;
    }

    for (uint8_t s = 0U; s < s_v25.viewerNativeCnt && s < 5U; ++s) {
        if (memcmp(ideBe, s_v25.viewerNativeIds[s], 4U) == 0) {
            s_v25.probeKind    = IGN_KEY_NATIVE_CAR;
            s_v25.probeSlotNum = static_cast<uint8_t>(s + 1U);
            snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                     (s == 0U) ? "CAR MASTER KEY #1 [PROTECTED]" : "CAR FACTORY KEY #%u",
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
                     "SHARED KEY ALREADY IN SLOT #%u", static_cast<unsigned>(i + 2U));
            toastMsg(s_v25.probeSummary);
            return;
        }
    }

    if (sawMikron || ((immoSt1 & 0x20U) != 0U)) {
        s_v25.probeKind = IGN_KEY_VIRGIN;
        strcpy(s_v25.probeSummary, "NEW BLANK KEY - TAP PROGRAM NEW KEY");
        toastMsg("NEW BLANK KEY DETECTED - READY TO PROGRAM");
        return;
    }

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
                 "MATCHED SAVED CAR %.8s -> SLOT #%u",
                 s_v25.vaultEntries[vmIdx].vin,
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg("MATCHED SAVED CAR VAULT - TAP SAVE TO CAR");
    } else {
        snprintf(s_v25.probeSummary, sizeof(s_v25.probeSummary),
                 "DONOR CAR KEY -> PICK CAR FOR #%u",
                 static_cast<unsigned>(s_v25.targetSlot2To5));
        toastMsg("DONOR CAR KEY - SELECT DONOR CAR & STAGE");
    }
}

// Card 2 Worker: Save Shared Multi-Car Key Slots #2..#5 ONLY after confirmation!
void jobApplyConfirmed5IskSlots(int) {
    ensure5IskDefaults();
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_PBUS_500K, 0x245U, 0x645U, true, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    setStatusMsg("Saving Shared Multi-Car Keys #2..#5...");
    s_v25.flashWriteActive = true;
    flashFlightBeginJob("CIM_5ISK_WRITE", GD_BUS_PBUS_500K, 0x245U, "write_f8_f9");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "27_unlock_failed");
        toastMsg("SECURITY UNLOCK FAILED - CHECK KEY ON");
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
        toastMsg("INSTALL STEERING CUSTOM UPGRADE FIRST");
        return;
    }

    Cim5IskSlot verifySlots[4]{};
    if (!readLive5IskSlotsFromCim(verifySlots) ||
        memcmp(verifySlots, s_v25.staged5Isk, sizeof(verifySlots)) != 0) {
        s_v25.flashWriteActive = false;
        flashFlightEndJob(false, "5isk_verify_mismatch");
        toastMsg("SHARED KEY VERIFICATION MISMATCH");
        return;
    }
    s_v25.flashWriteActive = false;
    flashFlightEndJob(true, "5isk_saved_ok");

    memcpy(s_v25.base5Isk, s_v25.staged5Isk, sizeof(s_v25.base5Isk));
    s_v25.slots5IskRead = true;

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
    toastMsg("SHARED MULTI-CAR KEYS SAVED & VERIFIED");
}

// Card 4 Worker: [Clear Old Steering Lock Faults]
void jobClearOldSclFaults(int) {
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_PBUS_500K, 0x245U, 0x645U, true, false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U) {
        toastMsg("STOP ENGINE BEFORE CLEARING FAULTS");
        return;
    }
    setStatusMsg("Clearing Old Steering Lock Faults...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    uint8_t rx[64]{};
    uint16_t rxLen = 0U;
    const uint8_t req04[1] = {0x04U};
    const uint8_t req14[1] = {0x14U};
    const uint8_t reqA4[1] = {0xA4U};
    const bool ok04 = handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, req04, 1U, rx, sizeof(rx), rxLen, 800U) &&
                      rxLen >= 1U && rx[0] == 0x44U;
    const bool ok14 = handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, req14, 1U, rx, sizeof(rx), rxLen, 800U) &&
                      rxLen >= 1U && rx[0] == 0x54U;
    const bool okA4 = handheldIsotpTransceive(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqA4, 1U, rx, sizeof(rx), rxLen, 800U) &&
                      rxLen >= 1U && rx[0] == 0xE4U;
    if (!ok04 && !ok14 && !okA4) {
        strcpy(s_v25.sclClearStatus, "STEERING UNIT OFFLINE");
        toastMsg("STEERING UNIT NOT RESPONDING - CHECK KEY ON");
        return;
    }
    strcpy(s_v25.sclClearStatus, "CLEARED (0 LOCK FAULTS)");
    toastMsg("OLD STEERING LOCK FAULTS CLEARED");
}

void appendUniqueSdmDtc(uint16_t raw, uint8_t sym) {
    if (raw == 0x0000U || raw == 0xFFFFU) return;
    for (uint8_t i = 0U; i < s_v25.sdmDtcCount; ++i) {
        if (s_v25.sdmDtcs[i] == raw) return;
    }
    if (s_v25.sdmDtcCount < 12U) {
        s_v25.sdmDtcs[s_v25.sdmDtcCount]   = raw;
        s_v25.sdmDtcSym[s_v25.sdmDtcCount] = sym;
        s_v25.sdmDtcCount++;
    }
    if (raw == 0x8051U || raw == 0x8052U || raw == 0x8053U) {
        s_v25.sdmCrashB0051 = true;
    }
}

void parseSdmA9IsoTpPayload(const uint8_t* pdu, uint16_t len) {
    if (!pdu || len < 4U) return;
    if (pdu[0] == 0xE9U && pdu[1] == 0x81U) {
        size_t pos = 2U;
        while (pos + 2U < len) {
            const uint16_t raw = (static_cast<uint16_t>(pdu[pos]) << 8U) | pdu[pos + 1U];
            const uint8_t  sym = pdu[pos + 2U];
            if (raw != 0U) appendUniqueSdmDtc(raw, sym);
            pos += ((pos + 3U < len && (len - 2U) % 4U == 0U) ? 4U : 3U);
        }
    } else if (pdu[0] == 0x81U && len >= 4U) {
        const uint16_t raw = (static_cast<uint16_t>(pdu[1]) << 8U) | pdu[2];
        if (raw != 0U) appendUniqueSdmDtc(raw, pdu[3]);
    }
}

void parseSdmUudt550Frame(const uint8_t* data, uint8_t dlc) {
    if (!data || dlc < 4U) return;
    if (data[0] == 0x81U || data[0] == 0xE9U) {
        const uint8_t off = (data[0] == 0xE9U && dlc >= 5U && data[1] == 0x81U) ? 2U : 1U;
        if (off + 2U < dlc) {
            const uint16_t raw = (static_cast<uint16_t>(data[off]) << 8U) | data[off + 1U];
            const uint8_t  sym = data[off + 2U];
            if (raw != 0U) appendUniqueSdmDtc(raw, sym);
        }
    }
}

void jobSdmAirbagReadOrClear(int doClear) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool hasKlineHw = ls.hasKline7 || ls.hasKline8;
    if (doClear) {
        if (!hasKlineHw || ls.pbusActive || ls.ibusActive) {
            char gateErr[64]{};
            if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_IBUS_SWCAN, 0x250U, 0x650U, true, false, gateErr, sizeof(gateErr))) {
                toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
                return;
            }
        } else if (!g_dongle.isCarConnectedNow()) {
            toastMsg(gunk_vtis::kLiveCarGateBlockMsg);
            return;
        }
    } else if (!g_dongle.isCarConnectedNow()) {
        toastMsg(gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    ScopedHandheldExclusiveWriteLock busSilence;
    g_dongle.getLiveState(ls);
    if (doClear) {
        if (s_v25.sdmCrashB0051) {
            toastMsg("CRASH DATA LATCHED - AIRBAG MODULE MUST BE REPLACED");
            return;
        }
        if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
            toastMsg("STOP CAR & ENGINE BEFORE RESETTING AIRBAG LIGHT");
            return;
        }
    }

    setStatusMsg(doClear ? "Resetting Airbag Light & Re-Checking..."
                         : "Scanning Airbag & Seatbelt Wiring...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());

    const uint16_t kSdmTxs[3] = {0x250U, 0x24CU, 0x257U};
    uint16_t activeTx = 0U;
    for (uint16_t cand : kSdmTxs) {
        if (readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xC1U, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn)) ||
            readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xCBU, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn))) {
            activeTx = cand;
            break;
        }
    }
    if (activeTx == 0U && hasKlineHw) {
        // Fallback: OG 9-3 / 900 / 9-5 K-Line Pin 7 / Pin 8 SRS Airbag (0x58 @ KWP2000 or 8192-baud KW82)
        SaabDiag::SaabDiagVM vm(g_dongle);
        const uint8_t kPins[2] = {7U, 8U};
        bool klineOk = false;
        bool isKw82  = false;
        uint8_t usedPin = 7U;
        for (uint8_t pi = 0U; pi < 2U && !klineOk; ++pi) {
            const uint8_t pin = kPins[pi];
            if ((pin == 7U && !ls.hasKline7) || (pin == 8U && !ls.hasKline8)) continue;
            vm.selectKlineChannel("SRS", (pin == 8U) ? SaabDiag::BusType::KLINE_PIN8 : SaabDiag::BusType::KLINE_PIN7, pin, 0x58U, 0xF1U);
            if (vm.kwpFastInit() || vm.kwpFiveBaudInit(0x58U)) {
                klineOk = true;
                isKw82  = false;
                usedPin = pin;
            } else if (vm.kw82FiveBaudInit(0x58U, 8192UL)) {
                klineOk = true;
                isKw82  = true;
                usedPin = pin;
            }
        }
        if (klineOk) {
            s_v25.sdmOnline      = true;
            s_v25.sdmTxId        = 0x0058U;
            s_v25.sdmDtcCount    = 0U;
            s_v25.sdmCrashB0051  = false;
            s_v25.sdmResetNote[0]= '\0';
            snprintf(s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn), "K-LINE PIN %u SRS", static_cast<unsigned>(usedPin));

            uint8_t krx[64]{};
            size_t  krl = 0U;
            if (doClear) {
                if (isKw82) {
                    const uint8_t clrKw82[1] = {0x04U};
                    (void)vm.kw82Transceive(clrKw82, 1U, krx, krl, 450U);
                } else {
                    const uint8_t clrKwp[3] = {0x14U, 0xFFU, 0x00U};
                    (void)vm.kwpTransceive(clrKwp, 3U, krx, krl, 450U);
                }
                vTaskDelay(pdMS_TO_TICKS(250));
            }
            krl = 0U;
            if (isKw82) {
                const uint8_t rdKw82[1] = {0x03U};
                if (vm.kw82Transceive(rdKw82, 1U, krx, krl, 500U) && krl >= 3U) {
                    for (size_t pos = 1U; (pos + 2U) <= krl; pos += 2U) {
                        const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(krx[pos]) << 8U) | krx[pos + 1U]);
                        if (raw != 0x0000U) appendUniqueSdmDtc(raw, 0x00U);
                    }
                }
                const uint8_t endKw82[1] = {0xA0U};
                (void)vm.kw82Transceive(endKw82, 1U, krx, krl, 160U);
            } else {
                const uint8_t rdKwp[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
                if (vm.kwpTransceive(rdKwp, 4U, krx, krl, 500U) && krl >= 2U && krx[0] == 0x58U) {
                    const uint8_t cnt = krx[1];
                    for (uint8_t i = 0U; i < cnt && (2U + i * 3U + 2U) < krl; ++i) {
                        const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(krx[2U + i * 3U]) << 8U) | krx[3U + i * 3U]);
                        if (raw != 0x0000U) appendUniqueSdmDtc(raw, krx[4U + i * 3U]);
                    }
                }
                const uint8_t stop82[1] = {0x82U};
                (void)vm.kwpTransceive(stop82, 1U, krx, krl, 180U);
            }
            (void)g_dongle.closeKline();
            s_v25.sdmScanned = true;
            if (doClear && s_v25.sdmDtcCount == 0U) {
                setStatusMsg("Airbag Light Reset - K-Line SRS Healthy");
                toastMsg("AIRBAG LIGHT OFF - SYSTEM HEALTHY");
            } else if (s_v25.sdmDtcCount == 0U) {
                setStatusMsg("Airbag Light OFF - K-Line SRS Healthy");
                toastMsg("AIRBAG LIGHT OFF - SYSTEM HEALTHY");
            } else {
                char msg[56];
                snprintf(msg, sizeof(msg), "Airbag Light ON - %u Active Fault%s",
                         static_cast<unsigned>(s_v25.sdmDtcCount),
                         (s_v25.sdmDtcCount == 1U) ? "" : "s");
                setStatusMsg(msg);
                toastMsg(msg);
            }
            return;
        }
        (void)g_dongle.closeKline();
    }
    if (activeTx == 0U) {
        s_v25.sdmScanned = true;
        s_v25.sdmOnline  = false;
        toastMsg("AIRBAG MODULE NOT RESPONDING - CHECK KEY ON");
        return;
    }
    s_v25.sdmOnline = true;
    s_v25.sdmTxId   = activeTx;

    auto sdmIsotpCb = [](uint8_t bus, uint16_t txId, uint16_t rxId,
                         const uint8_t* txPdu, uint16_t txLen,
                         std::vector<uint8_t>& rxOut, uint8_t* outNrc, uint32_t timeoutMs) -> bool {
        rxOut.clear();
        if (!gunkdong_is_safe_sdm_isotp_tx(txId, txPdu, txLen)) return false;
        uint8_t rxBuf[128]{};
        uint16_t rxLen = 0U;
        if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs, outNrc)) {
            return false;
        }
        rxOut.assign(rxBuf, rxBuf + rxLen);
        return true;
    };

    if (doClear) {
        bool used04 = false;
        bool used14 = false;
        (void)gunk_vtis::sendSdmClearRequestGmw3110(activeTx, sdmIsotpCb, used04, used14);
        vTaskDelay(pdMS_TO_TICKS(350));
    }

    s_v25.sdmDtcCount    = 0U;
    s_v25.sdmCrashB0051  = false;
    s_v25.sdmResetNote[0]= '\0';
    const uint16_t rxIsoId  = activeTx + 0x400U; // 0x650
    const uint16_t rxUudtId = activeTx + 0x300U; // 0x550

    uint8_t rx[128]{};
    uint16_t rxLen = 0U;

    // 1. Primary GMW3110 $A9 81 1A capturing BOTH 0x550 UUDT AND 0x650 ISO-TP!
    const uint8_t reqA9[3] = {0xA9U, 0x81U, 0x1AU};
    if (g_dongle.isBleLinkActive() && gdBlkxBufferedBleActive()) {
        GdBlkxIsoParams ip{};
        ip.bus           = GD_BUS_IBUS_SWCAN;
        ip.txId          = activeTx;
        ip.rxId          = rxIsoId;
        ip.funcId        = 0x101U;
        ip.p2Ms          = 550U;
        ip.p2StarMs      = 2500UL;
        ip.flags         = GD_BLKX_RQF_ANY_SID;
        ip.burstCanId    = rxUudtId;
        ip.burstExpect   = 0U;
        ip.burstQuietMs  = 90U;
        ip.burstMaxFrames= 32U;
        GdBlkxIsoResult bRes{};
        (void)gdBlkxIsotpRequest(
            ip, reqA9, 3U, rx, sizeof(rx), bRes,
            [](const GdBlkxCanRec& rec, void*) {
                parseSdmUudt550Frame(rec.data, rec.dlc);
            },
            nullptr);
        if (bRes.status == GD_BLKX_OK && bRes.respLen >= 4U) {
            parseSdmA9IsoTpPayload(rx, bRes.respLen);
        }
    } else {
        g_dongle.clearSniffer();
        if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, reqA9, 3U, rx, sizeof(rx), rxLen, 450U) &&
            rxLen >= 4U) {
            parseSdmA9IsoTpPayload(rx, rxLen);
        }
        vTaskDelay(pdMS_TO_TICKS(65));
        GunkSnifferLine lines[48]{};
        const size_t nLines = g_dongle.copySnifferLines(lines, 48U, GD_BUS_IBUS_SWCAN);
        for (size_t li = 0U; li < nLines; ++li) {
            if (lines[li].id == rxUudtId) {
                parseSdmUudt550Frame(lines[li].data, lines[li].dlc);
            } else if (lines[li].id == rxIsoId && lines[li].dlc >= 5U && (lines[li].data[0] & 0xF0U) == 0x00U) {
                const uint8_t sfLen = static_cast<uint8_t>(lines[li].data[0] & 0x0FU);
                if (sfLen >= 4U && (1U + sfLen) <= lines[li].dlc) {
                    parseSdmA9IsoTpPayload(&lines[li].data[1], sfLen);
                }
            }
        }
    }

    // 2. Fallback $18 00 FF 00 if module variant uses KWP-style status read
    if (s_v25.sdmDtcCount == 0U) {
        const uint8_t req18[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, req18, 4U, rx, sizeof(rx), rxLen, 650U) &&
            rxLen >= 2U && rx[0] == 0x58U) {
            const uint8_t cnt = rx[1];
            for (uint8_t i = 0U; i < cnt && (2U + i * 3U + 2U) < rxLen; ++i) {
                const uint16_t raw = (static_cast<uint16_t>(rx[2U + i * 3U]) << 8U) | rx[3U + i * 3U];
                appendUniqueSdmDtc(raw, rx[4U + i * 3U]);
            }
        }
    }

    // 3. Live Squib / Igniter Loop Resistances ($22 0x0021..0x002A -> 0x2501..0x250A -> $21 01 fallback)
    size_t specCnt = 0U;
    const gunk_vtis::SdmSquibSpec* specs = gunk_vtis::getSaab93SdmSquibSpecs(specCnt);
    bool gotAny22 = false;
    for (size_t s = 0U; s < 10U && s < specCnt; ++s) {
        s_v25.sdmOhms[s]   = 0.0f;
        s_v25.sdmLoopSt[s] = gunk_vtis::SdmLoopState::NOT_EQUIPPED;

        const uint8_t p1[3] = {
            0x22U,
            static_cast<uint8_t>((specs[s].pid22_primary >> 8U) & 0xFFU),
            static_cast<uint8_t>(specs[s].pid22_primary & 0xFFU)
        };
        uint8_t nrc = 0U;
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, p1, 3U, rx, sizeof(rx), rxLen, 320U, &nrc) &&
            rxLen >= 4U && rx[0] == 0x62U) {
            s_v25.sdmLoopSt[s] = gunk_vtis::classifySdmLoopRawByte(rx[3], true, s_v25.sdmOhms[s]);
            gotAny22 = true;
            continue;
        }
        const uint8_t p2[3] = {
            0x22U,
            static_cast<uint8_t>((specs[s].pid22_alt >> 8U) & 0xFFU),
            static_cast<uint8_t>(specs[s].pid22_alt & 0xFFU)
        };
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, p2, 3U, rx, sizeof(rx), rxLen, 320U, &nrc) &&
            rxLen >= 4U && rx[0] == 0x62U) {
            s_v25.sdmLoopSt[s] = gunk_vtis::classifySdmLoopRawByte(rx[3], true, s_v25.sdmOhms[s]);
            gotAny22 = true;
        }
    }
    if (!gotAny22) {
        const uint8_t req21[2] = {0x21U, 0x01U};
        if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, req21, 2U, rx, sizeof(rx), rxLen, 650U) &&
            rxLen >= 12U && rx[0] == 0x61U) {
            for (size_t s = 0U; s < 10U; ++s) {
                s_v25.sdmLoopSt[s] = gunk_vtis::classifySdmLoopRawByte(rx[2U + s], true, s_v25.sdmOhms[s]);
            }
        }
    }

    // 4. Seat Occupancy & Belt Buckle Switches ($22 00 30)
    const uint8_t req30[3] = {0x22U, 0x00U, 0x30U};
    if (handheldIsotpTransceive(GD_BUS_IBUS_SWCAN, activeTx, rxIsoId, req30, 3U, rx, sizeof(rx), rxLen, 320U) &&
        rxLen >= 4U && rx[0] == 0x62U) {
        const bool drvBelt  = (rx[3] & 0x01U) != 0U;
        const bool passBelt = (rxLen >= 5U) ? ((rx[4] & 0x01U) != 0U) : ((rx[3] & 0x02U) != 0U);
        snprintf(s_v25.sdmBuckleTxt, sizeof(s_v25.sdmBuckleTxt),
                 "Drv:%s | Pass:%s",
                 drvBelt ? "Buckled" : "Unbuckled",
                 passBelt ? "Buckled" : "Unbuckled");
    }

    s_v25.sdmScanned = true;
    if (s_v25.sdmCrashB0051) {
        strcpy(s_v25.sdmResetNote, "Crash Event Latched - Replace Airbag Module");
        toastMsg("CRASH DATA LATCHED - REPLACE AIRBAG MODULE");
    } else if (doClear && s_v25.sdmDtcCount == 0U) {
        s_v25.sdmResetNote[0] = '\0';
        setStatusMsg("Airbag Light Reset - System Healthy");
        toastMsg("AIRBAG LIGHT OFF - SYSTEM HEALTHY");
    } else if (doClear && s_v25.sdmDtcCount > 0U) {
        strcpy(s_v25.sdmResetNote, "Fix open plug / high resistance below, then tap Reset");
        setStatusMsg(s_v25.sdmResetNote);
        toastMsg("LIGHT CANNOT CLEAR YET - FIX WIRING FAULT BELOW");
    } else if (s_v25.sdmDtcCount == 0U) {
        setStatusMsg("Airbag Light OFF - All Loops Healthy");
        toastMsg("AIRBAG LIGHT OFF - SYSTEM HEALTHY");
    } else {
        char msg[56];
        snprintf(msg, sizeof(msg), "Airbag Light ON - %u Active Fault%s",
                 static_cast<unsigned>(s_v25.sdmDtcCount),
                 (s_v25.sdmDtcCount == 1U) ? "" : "s");
        setStatusMsg(msg);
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

// CIM-Native Push-to-Start & Zero-Hex-Code Guided Key Wizard Workers
void jobStartEnginePushNow(int) {
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const gunk_vtis::CimPushStartResult r = gunk_vtis::executeCimStartEngineCommand(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb());
    setStatusMsg(r.message.c_str());
    toastMsg(r.message.c_str());
}

void jobGuidedAddBlankKeyStep1(int) {
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const auto saveBakCb = [](const uint8_t raw512[512], const char* vin17, std::string& outNote) -> bool {
        char path[128]{};
        const bool ok = backupStoreSaveUniqueCimEeprom(vin17, raw512, nullptr, path, sizeof(path), nullptr);
        outNote = path;
        return ok;
    };
    const gunk_vtis::GuidedKeyWizardResult r = gunk_vtis::executeAddBlankKeyStep1PrepareSwap(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb(), saveBakCb);
    s_v25.blankKeySwapReady = r.ok;
    const char* msg = r.ok ? r.ui_prompt.c_str() : r.error.c_str();
    strncpy(s_v25.keyWizBanner, msg, sizeof(s_v25.keyWizBanner) - 1U);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobGuidedAddBlankKeyStep2(int) {
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const gunk_vtis::GuidedKeyWizardResult r = gunk_vtis::executeAddBlankKeyStep2ProgramNewKey(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb(), nullptr, false);
    if (r.ok) s_v25.blankKeySwapReady = false;
    const char* msg = r.ok ? r.ui_prompt.c_str() : r.error.c_str();
    strncpy(s_v25.keyWizBanner, msg, sizeof(s_v25.keyWizBanner) - 1U);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobGuidedShareKeyStep1CopyDonor(int) {
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const gunk_vtis::GuidedKeyWizardResult r = gunk_vtis::executeShareKeyStep1CopyFromDonorCar(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb());
    if (r.ok) {
        persistSavedDonorKey(r.saved_donor);
    }
    const char* msg = r.ok ? r.ui_prompt.c_str() : r.error.c_str();
    strncpy(s_v25.keyWizBanner, msg, sizeof(s_v25.keyWizBanner) - 1U);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobGuidedShareKeyStep2PrepTarget(int) {
    ensureSavedDonorKeyLoaded();
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const auto saveBakCb = [](const uint8_t raw512[512], const char* vin17, std::string& outNote) -> bool {
        char path[128]{};
        const bool ok = backupStoreSaveUniqueCimEeprom(vin17, raw512, nullptr, path, sizeof(path), nullptr);
        outNote = path;
        return ok;
    };
    const gunk_vtis::GuidedKeyWizardResult r = gunk_vtis::executeShareKeyStep2PrepareTargetSwap(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb(),
        saveBakCb, s_v25.savedDonorKey);
    s_v25.shareTargetReady = r.ok;
    const char* msg = r.ok ? r.ui_prompt.c_str() : r.error.c_str();
    strncpy(s_v25.keyWizBanner, msg, sizeof(s_v25.keyWizBanner) - 1U);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobGuidedShareKeyStep3PairTarget(int) {
    ensureSavedDonorKeyLoaded();
    ScopedHandheldExclusiveWriteLock busSilence;
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    const gunk_vtis::LiveVehicleGateState gst = captureHandheldLiveGateState();
    const gunk_vtis::GuidedKeyWizardResult r = gunk_vtis::executeShareKeyStep3CommitSwappedDonorKey(
        gst, makeHandheldVtisIsotpCb(), makeHandheldVtisKeySolverCb(), makeHandheldVtisSleepCb(),
        s_v25.savedDonorKey, s_v25.targetSlot2To5);
    if (r.ok) {
        s_v25.shareTargetReady = false;
        Cim5IskSlot live5[4]{};
        if (readLive5IskSlotsFromCim(live5)) {
            memcpy(s_v25.base5Isk, live5, sizeof(live5));
            memcpy(s_v25.staged5Isk, live5, sizeof(live5));
            s_v25.slots5IskRead = true;
        }
    }
    const char* msg = r.ok ? r.ui_prompt.c_str() : r.error.c_str();
    strncpy(s_v25.keyWizBanner, msg, sizeof(s_v25.keyWizBanner) - 1U);
    setStatusMsg(msg);
    toastMsg(msg);
}

} // namespace

bool gunkV245HasLoadedCarProfile() {
    (void)captureHandheldLiveGateState();
    return s_v25.carProfileLoaded;
}

const char* gunkV245LoadedCarVin() {
    return s_v25.carVin;
}

void gunkV245NotifyCarProfileLoaded(const char* vin17, uint16_t modelYear, uint8_t platformCode) {
    if (!vin17 || strlen(vin17) < 17U) return;
    strncpy(s_v25.carVin, vin17, 17U);
    s_v25.carVin[17]       = '\0';
    if (modelYear != 0U)    s_v25.carModelYear    = modelYear;
    if (platformCode != 0U) s_v25.carPlatformCode = platformCode;
    else                    s_v25.carPlatformCode = gunk_vtis::classifyVehiclePlatformFromVin(s_v25.carVin);
    s_v25.carProfileLoaded = true;
}

void gunkV245PollAutoReadCarTick(uint32_t nowMs) {
    static bool     s_autoTriedThisWake = false;
    static uint32_t s_lastAutoTryMs     = 0U;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool linkUp = g_dongle.isUsbConnected() || ls.bleConnected;
    if (!linkUp || ls.vbatMv < 6000U) {
        s_autoTriedThisWake = false;
        if (s_v25.carProfileLoaded) {
            s_v25.carProfileLoaded = false;
            s_v25.carVin[0]        = '\0';
            icm2UiMarkAllDirty();
        }
        return;
    }
    // Parked / sleeping car zero-bus-wake guard: require passive pbus_active == 1 (never VBAT >= 11.0V alone!)
    if (!ls.pbusActive) {
        if (!ls.pbusOnline) {
            s_autoTriedThisWake = false;
        }
        return;
    }
    if (!s_v25.carProfileLoaded && !s_autoTriedThisWake && !s_v25.busy && !s_v25.flashWriteActive &&
        ls.vbatMv >= 11000U &&
        (s_lastAutoTryMs == 0U || (nowMs - s_lastAutoTryMs) >= 7500UL)) {
        s_autoTriedThisWake = true;
        s_lastAutoTryMs     = nowMs ? nowMs : 1U;
        runAsyncJob(jobCheckCarModules, 1);
    }
}

bool gunkV245CheckLiveCarUiPreGate(bool isFlashOp, char* outReason, size_t reasonCap) {
    const gunk_vtis::LiveVehicleGateState st = captureHandheldLiveGateState();
    const uint16_t minMv = isFlashOp ? 10700U : 10500U;
    if (!st.link_active || st.live_vbat_mv < 6000U) {
        if (outReason && reasonCap) snprintf(outReason, reasonCap, "%s", gunk_vtis::kLiveCarGateBlockMsg);
        return false;
    }
    if (st.live_speed_kph10 > 0U) {
        if (outReason && reasonCap) snprintf(outReason, reasonCap, "VEHICLE MUST BE PARKED (0 KM/H)");
        return false;
    }
    if (st.live_vbat_mv < minMv) {
        if (outReason && reasonCap) {
            snprintf(outReason, reasonCap, "LOW VEHICLE BATTERY (%.2f V < %.2f V)",
                     static_cast<double>(st.live_vbat_mv) / 1000.0,
                     static_cast<double>(minMv) / 1000.0);
        }
        return false;
    }
    if (!st.car_profile_loaded) {
        if (outReason && reasonCap) {
            snprintf(outReason, reasonCap, "%s - TAP READ CAR FIRST", gunk_vtis::kLiveCarGateBlockMsg);
        }
        return false;
    }
    return true;
}

bool gunkV245RequireLiveVehicleReadyWorker(uint8_t bus, uint16_t txId, uint16_t rxId,
                                           bool requireIgnOn, bool isFlashOp,
                                           char* outReason, size_t reasonCap) {
    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, !g_dongle.isBleLinkActive());
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, !g_dongle.isBleLinkActive());
    }
    gunk_vtis::LiveVehicleGateReq req{};
    req.target_bus       = bus;
    req.target_tx_id     = txId;
    req.target_rx_id     = rxId;
    req.require_ign_on   = requireIgnOn;
    req.require_car_read = true;
    req.is_flash_op      = isFlashOp;
    const gunk_vtis::LiveVehicleGateState st = captureHandheldLiveGateState();
    const gunk_vtis::LiveVehicleGateVerdict v = gunk_vtis::evaluateLiveVehicleReady(req, st, makeHandheldVtisIsotpCb());
    if (!v.ok && outReason && reasonCap) {
        snprintf(outReason, reasonCap, "%s", v.ui_message.c_str());
    }
    return v.ok;
}

void gunkV245TriggerStartEngineNow() {
    char gateErr[64]{};
    if (!gunkV245CheckLiveCarUiPreGate(false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    runAsyncJob(jobStartEnginePushNow, 0);
}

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
    const uint8_t clr04[1] = {0x04U};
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
            if (!handheldIsotpTransceive(nb.bus, nb.tx, rxId, clr04, 1U, rx, sizeof(rx), rxLen, 400U) ||
                rxLen < 1U || rx[0] != 0x44U) {
                (void)handheldIsotpTransceive(nb.bus, nb.tx, rxId, clr14, 1U, rx, sizeof(rx), rxLen, 450U);
            }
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

bool gunkV245IsTechHexView() {
    ensureTechHexLoaded();
    return s_v25.techHexView;
}

void gunkV245SetTechHexView(bool enable) {
    ensureTechHexLoaded();
    s_v25.techHexView = enable;
    Preferences prefs;
    if (prefs.begin("gd_ux", false)) {
        prefs.putBool("tech_hex", enable);
        prefs.end();
    }
    icm2UiMarkAllDirty();
}

bool gunkV245ToggleTechHexView() {
    gunkV245SetTechHexView(!gunkV245IsTechHexView());
    return s_v25.techHexView;
}

// =============================================================================
// 1. MODULE UPGRADES & OPTIONS (SCR_GUNK_MODULES_V25 — Unified 7-Module Mechanic Hub)
// =============================================================================
const char* gunkV245SelectedModuleHeaderTitle() {
    switch (s_v25.activeSub) {
        case 0:  return "STEERING & KEYS (CIM)";
        case 1:  return "FRONT LIGHTS (UEC)";
        case 2:  return "REAR LIGHTS (REC)";
        case 3:  return "CLIMATE & SEATS (ACC)";
        case 4:  return "BODY & LOCKS (BCM)";
        case 5:  return "DOOR CONTROLS";
        case 6:  return "GAUGE CLUSTER (MIU)";
        default: return "MODULE OPTIONS";
    }
}

int gunkV245BuildModulesRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool usbOk      = g_dongle.isUsbConnected();
    const bool bleStageOk = !usbOk && ls.bleConnected && gdBlkxStageFlashReady();
    const bool hexOn      = gunkV245IsTechHexView();

    char linkVal[28];
    if (usbOk) {
        if (ls.vbatMv > 0U) snprintf(linkVal, sizeof(linkVal), "USB %.1fV", static_cast<double>(ls.vbatMv) * 0.001);
        else                strcpy(linkVal, "USB READY");
    } else if (bleStageOk) {
        if (ls.vbatMv > 0U) snprintf(linkVal, sizeof(linkVal), "WIRELESS %.1fV", static_cast<double>(ls.vbatMv) * 0.001);
        else                strcpy(linkVal, "WIRELESS OK");
    } else if (ls.bleConnected) {
        strcpy(linkVal, "UPDATE DONGLE");
    } else {
        strcpy(linkVal, "CONNECT");
    }

    pushRow(outRows, n, maxRows, "Dongle Connection & Battery", linkVal, false, true, false, false, true,
            (usbOk || bleStageOk) ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "12V Battery Charger Connected", s_v25.tenderConfirmed ? "CONFIRMED" : "TAP CONFIRM", true);

    const bool carOk = gunkV245HasLoadedCarProfile();
    if (carOk) {
        const uint16_t my = (s_v25.carModelYear >= 1998U && s_v25.carModelYear <= 2015U) ? s_v25.carModelYear : 2006U;
        const char* plat  = (s_v25.carPlatformCode == 2U) ? "9460" : "9440";
        const char* eng   = "2.0T";
        if (strlen(s_v25.carVin) >= 8U) {
            switch (toupper(static_cast<unsigned char>(s_v25.carVin[7]))) {
                case 'F': eng = "1.8t"; break;
                case 'N': eng = "2.0t"; break;
                case 'Y': eng = "2.0T"; break;
                case 'U':
                case 'R': eng = "2.8T"; break;
                case 'W':
                case 'V':
                case 'Z':
                case 'P': eng = "1.9D"; break;
                default:  eng = "2.0T"; break;
            }
        }
        const char* tail = (strlen(s_v25.carVin) >= 17U) ? (s_v25.carVin + 13) : "LIVE";
        char carBan[44];
        snprintf(carBan, sizeof(carBan), "%u %s %s \xC2\xB7 VIN ...%s",
                 static_cast<unsigned>(my), plat, eng, tail);
        pushRow(outRows, n, maxRows, carBan, s_v25.busy ? "WORKING..." : "RE-SCAN",
                true, false, false, false, true, kColGreenSwatch);
    } else {
        pushRow(outRows, n, maxRows, "Vehicle Locked - Tap Read Car",
                s_v25.busy ? "WORKING..." : "READ CAR",
                true, false, false, false, true, kColAmberSwatch);
    }

    static constexpr int kSubToGunkIdx[7] = {0, 2, 1, 3, 4, 5, 6};
    static constexpr uint8_t kSubToFmod[7] = {
        GD_FMOD_CIM, GD_FMOD_UEC, GD_FMOD_REC, GD_FMOD_ACC, GD_FMOD_BCM, GD_FMOD_DDM, GD_FMOD_MIU
    };
    static constexpr const char* kSubHexTags[7] = {"0x245", "0x24F", "0x249", "0x245", "0x242", "0x243", "0x246"};
    (void)ensureOnboardGpackOpen();
    for (int sub = 0; sub < 7; ++sub) {
        const int gi = kSubToGunkIdx[sub];
        const uint8_t fm = kSubToFmod[sub];
        const bool dirty = gunkV245HasUnsavedExtraChanges(sub);
        const auto& gm = s_v25.gpackReport.mods[fm];
        const bool isGunk = ((sub <= 3) && s_v25.gunked[gi]) ||
                            (carOk && ((s_v25.lastFastScan.live_gunked_mask16 & (1U << fm)) != 0U));
        char lbl[44];
        if (hexOn) {
            snprintf(lbl, sizeof(lbl), "%s [%s]", kModMechanicName[sub], kSubHexTags[sub]);
        } else {
            strncpy(lbl, kModMechanicName[sub], sizeof(lbl) - 1U);
            lbl[sizeof(lbl) - 1U] = '\0';
        }
        const char* badge = "LOCKED";
        if (!carOk) {
            badge = "LOCKED";
        } else if (dirty) {
            badge = "UNSAVED*";
        } else if (isGunk) {
            badge = "GUNKED (v3)";
        } else if (s_v25.gpackReport.pack_loaded && gm.online && gm.onboard_cal_found) {
            if (gm.stock_update_available)      badge = "STOCK - UPDATE";
            else if (gm.gunk_upgrade_available) badge = "UPGRADE READY";
            else                                badge = "LATEST STOCK";
        } else if (s_v25.online[gi]) {
            badge = (sub <= 3) ? "UPGRADE READY" : "LATEST STOCK";
        } else {
            badge = "OFFLINE";
        }
        pushRow(outRows, n, maxRows, lbl, badge, false, !carOk, carOk);
    }

    pushRow(outRows, n, maxRows, "Install All Custom Upgrades",
            carOk ? "1-TAP ALL" : "READ CAR 1ST", carOk, !carOk);
    return n;
}

bool gunkV245ActivateModulesRow(int rowIdx, bool& outOpenModuleActionMenu) {
    outOpenModuleActionMenu = false;
    if (rowIdx == 1) {
        s_v25.tenderConfirmed = !s_v25.tenderConfirmed;
        icm2UiMarkAllDirty();
        return true;
    }
    if (rowIdx == 2) {
        runAsyncJob(jobCheckCarModules, 0);
        return true;
    }
    if (!gunkV245HasLoadedCarProfile()) {
        toastMsg("CONNECT TO CAR, KEY ON & TAP READ CAR");
        return false;
    }
    if (rowIdx >= 3 && rowIdx <= 9) {
        s_v25.activeSub         = rowIdx - 3;
        outOpenModuleActionMenu = true;
        return true;
    }
    if (rowIdx == 10) {
        runAsyncJob(jobFlashModuleOrAll, -1);
        return true;
    }
    return false;
}

// =============================================================================
// 2. PER-MODULE ACTION MENU (SCR_EXTRA_FACTORY_V25) & STAGED SETTINGS (SCR_EXTRA_FACTORY_MOD)
// =============================================================================
int gunkV245GetActiveExtraSubMod() { return s_v25.activeSub; }
void gunkV245SetActiveExtraSubMod(int modIdx) {
    if (modIdx >= 0 && modIdx <= 6) s_v25.activeSub = modIdx;
}

const char* gunkV245ExtraSubScreenTitle() {
    switch (s_v25.activeSub) {
        case 0:  return "STEERING & KEY SETTINGS";
        case 1:  return "FRONT LIGHT SETTINGS";
        case 2:  return "REAR LIGHT SETTINGS";
        case 3:  return "CLIMATE & SEAT SETTINGS";
        case 4:  return "BODY & LOCK SETTINGS";
        case 5:  return "DOOR & WINDOW SETTINGS";
        case 6:  return "GAUGE CLUSTER SETTINGS";
        default: return "MODULE SETTINGS";
    }
}

bool gunkV245HasUnsavedExtraChanges(int modIdx) {
    if (modIdx < 0) {
        for (int i = 0; i < 7; ++i) {
            if (gunkV245HasUnsavedExtraChanges(i)) return true;
        }
        return false;
    }
    switch (modIdx) {
        case 0:  return s_v25.cimStaged != s_v25.cimBase;
        case 1:  return s_v25.uecStaged != s_v25.uecBase;
        case 2:  return s_v25.recStaged != s_v25.recBase;
        case 3:  return s_v25.accStaged != s_v25.accBase;
        case 4:
        case 5:
            return isHandheldEffectiveOgPin8()
                       ? !s_v25.bcmStaged.eqOgPin8(s_v25.bcmBase)
                       : !s_v25.bcmStaged.eq9440(s_v25.bcmBase);
        case 6:  return s_v25.miuStaged != s_v25.miuBase;
        default: return false;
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
    const int sub = (s_v25.activeSub >= 0 && s_v25.activeSub < 7) ? s_v25.activeSub : 0;
    static constexpr int kSubToGunkIdx[7] = {0, 2, 1, 3, 4, 5, 6};
    static constexpr uint8_t kSubToFmod[7] = {
        GD_FMOD_CIM, GD_FMOD_UEC, GD_FMOD_REC, GD_FMOD_ACC, GD_FMOD_BCM, GD_FMOD_DDM, GD_FMOD_MIU
    };
    const int gi = kSubToGunkIdx[sub];
    const uint8_t fm = kSubToFmod[sub];
    const bool dirty = gunkV245HasUnsavedExtraChanges(sub);
    const bool isCustom = (sub <= 3) && s_v25.gunked[gi];
    const auto& gm = s_v25.gpackReport.mods[fm];
    const bool hasStockUpd = s_v25.gpackReport.pack_loaded && gm.online && gm.stock_update_available && !isCustom;

    char swVal[28];
    snprintf(swVal, sizeof(swVal), "%s %s",
             s_v25.oemSw[gi],
             isCustom ? "[CUSTOM]" : (hasStockUpd ? "[UPDATE]" : "[STOCK]"));

    pushRow(outRows, n, maxRows, "Current Software & Part No.", swVal, false, true, false, false, true,
            isCustom ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "12V Battery Charger Connected",
            s_v25.tenderConfirmed ? "CONFIRMED" : "TAP CONFIRM", true);

    if (sub <= 3) {
        pushRow(outRows, n, maxRows, "Install Custom Upgrade",
                isCustom ? "RE-INSTALL" : "INSTALL", true);
    } else {
        pushRow(outRows, n, maxRows, "Install Custom Upgrade",
                "USE SETTINGS", false, true);
    }

    pushRow(outRows, n, maxRows, "Change Module Settings",
            dirty ? "UNSAVED*" : "CONFIGURE", false, false, true);
    pushRow(outRows, n, maxRows,
            hasStockUpd ? "Update to Latest Factory Software" : "Restore Factory Stock Software",
            hasStockUpd ? "UPDATE READY" : "RESTORE", true);
    return n;
}

bool gunkV245ActivateExtraHubRow(int rowIdx, bool& outOpenSettingsSubmenu) {
    outOpenSettingsSubmenu = false;
    const int sub = (s_v25.activeSub >= 0 && s_v25.activeSub < 7) ? s_v25.activeSub : 0;
    static constexpr int kSubToGunkIdx[7] = {0, 2, 1, 3, 4, 5, 6};
    const int gi = kSubToGunkIdx[sub];

    if (rowIdx == 1) {
        s_v25.tenderConfirmed = !s_v25.tenderConfirmed;
        icm2UiMarkAllDirty();
        return true;
    }
    if (rowIdx == 2) {
        if (sub <= 3) {
            runAsyncJob(jobFlashModuleOrAll, gi);
        } else {
            outOpenSettingsSubmenu = true;
        }
        return true;
    }
    if (rowIdx == 3) {
        outOpenSettingsSubmenu = true;
        return true;
    }
    if (rowIdx == 4) {
        runAsyncJob(jobRestoreFactoryStockBySubMod, sub);
        return true;
    }
    return false;
}

int gunkV245BuildExtraModRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    const int sub = s_v25.activeSub;
    const bool dirty = gunkV245HasUnsavedExtraChanges(sub);

    if (sub == 0) {
        const CimExtraOpts& c = s_v25.cimStaged;
        pushRow(outRows, n, maxRows,
                dirty ? "Unsaved Settings (Tap Save Below)" : "Steering Column Lock Status",
                dirty ? "UNSAVED" : (c.sclDelete ? "UNPLUG OK" : "FACTORY LOCK"),
                false, true, false, false, true,
                dirty ? kColAmberSwatch : kColGreenSwatch);
        pushRow(outRows, n, maxRows, "Read Current Car Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Steering Lock Delete", c.sclDelete ? "ON (Default)" : "OFF");
        pushRow(outRows, n, maxRows, "Steering Wheel Gear Shifters", kMautoModeNames[c.mautoMode % 3U]);
        pushRow(outRows, n, maxRows, "Upshift Button (+)", cimWheelBtnPlainLabelA(c.upBtn));
        pushRow(outRows, n, maxRows, "Downshift Button (-)", cimWheelBtnPlainLabelA(c.dnBtn));
        pushRow(outRows, n, maxRows, "Detect Wheel Button Press",
                s_v25.detectForDown ? "FOR DOWN (-)" : "FOR UP (+)", true);
        pushRow(outRows, n, maxRows, "Sport / Winter Mode Shortcut", kTcmTriggerNames[c.tcmTrigger % 4U]);
        pushRow(outRows, n, maxRows, "Sport / Winter Chime", c.tcmChime ? "ON" : "OFF");
        char blVal[16];
        if (!c.comfortOn) strcpy(blVal, "OFF");
        else              snprintf(blVal, sizeof(blVal), "%ux", static_cast<unsigned>(c.comfortFlash));
        pushRow(outRows, n, maxRows, "Lane-Change Tap Blinkers", blVal);
        pushRow(outRows, n, maxRows, "Aftermarket Radio (No Factory Screen)", c.noIcm ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Push-to-Start ([ Start Engine ] Btn)", c.pushStartOn ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Key Fob 4th-Button Hold Start (5s)", c.fob4thStartOn ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Start Engine Now (Key Must Be ON)", "START", true);
        static constexpr const char* kRsTrigNames[4] = {"OFF (Default)", "5x Fob LOCK", "Long 4th-Btn", "Both Triggers"};
        static constexpr const char* kRsHoldNames[3] = {"5s (Default)", "8s", "10s"};
        char idleLbl[20];
        const uint8_t idleM = cimRsIdleModeToMinutes(c.r5IdleMode);
        snprintf(idleLbl, sizeof(idleLbl), (idleM == 15U) ? "15 Min (Def)" : ((idleM == 30U) ? "30 Min (2-Cyc)" : "%u Min"),
                 static_cast<unsigned>(idleM));
        pushRow(outRows, n, maxRows, "[EXP] UEC R5 Remote Start", kRsTrigNames[c.r5TrigMode % 4U]);
        pushRow(outRows, n, maxRows, "[EXP] 4th-Btn Hold Time", kRsHoldNames[c.r5HoldMode % 3U]);
        pushRow(outRows, n, maxRows, "[EXP] Idle Auto-Shutoff", idleLbl);
        pushRow(outRows, n, maxRows, "[EXP] Fuse 24 + R5 + 15A Diode (->R11:86)", c.r5HwConfirmed ? "CONFIRMED" : "NO (Locked)");
        pushRow(outRows, n, maxRows, "[EXP] Test R5 Relay (2s Off)", "2S TEST", true);
        pushRow(outRows, n, maxRows, "[EXP] Remote Start / Stop", "RUN/STOP", true);
        pushRow(outRows, n, maxRows, "Save Settings to Steering Unit", dirty ? "SAVE*" : "SAVE", true);
        return n;
    }

    pushRow(outRows, n, maxRows,
            dirty ? "Unsaved Settings (Tap Save Below)" : "Current Module Settings",
            dirty ? "UNSAVED" : "SYNCED",
            false, true, false, false, true,
            dirty ? kColAmberSwatch : kColGreenSwatch);

    if (sub == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        pushRow(outRows, n, maxRows, "Read Current Car Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Cornering Fog Lights (<28 mph)", kUecCornerNames[u.cornerMode % 3U]);
        pushRow(outRows, n, maxRows, "Front Bulb Type (LED / Halogen)", kBulbNames[u.bulbMode % 3U]);
        pushRow(outRows, n, maxRows, "Headlight Night Voltage", kNightVoltNames[u.nightVoltIdx % 4U]);
        pushRow(outRows, n, maxRows, "Daytime Running Light Saver", kDrlVoltNames[u.drlVoltIdx % 5U]);
        pushRow(outRows, n, maxRows, "[EXP] UEC R5 Remote Start", u.r5RemoteStartEn ? "ON (750ms+32m)" : "OFF (Default)");
        pushRow(outRows, n, maxRows, "[EXP] Fuse 24 + R5 + 15A Diode (->R11:86)", u.r5HwConfirmed ? "CONFIRMED" : "NO (Locked)");
        pushRow(outRows, n, maxRows, "[EXP] Test R5 Relay (2s Off)", "2S TEST", true);
        pushRow(outRows, n, maxRows, "Save Settings to Front Fusebox", dirty ? "SAVE*" : "SAVE", true);
    } else if (sub == 2) {
        const RecExtraOpts& r = s_v25.recStaged;
        pushRow(outRows, n, maxRows, "Read Current Car Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "3x Center Brake Light Tap Pulse", r.chmsl3xTap ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Hard-Braking Strobe Flash", r.panicStrobe ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Rear Bulb Type (LED / Halogen)", kBulbNames[r.bulbMode % 3U]);
        pushRow(outRows, n, maxRows, "Rear Tail Light Voltage Saver", kNightVoltNames[r.rearVoltIdx % 4U]);
        pushRow(outRows, n, maxRows, "Save Settings to Rear Fusebox", dirty ? "SAVE*" : "SAVE", true);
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

        pushRow(outRows, n, maxRows, "Read Current Car Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Automatic Warmup Climate Preset", effOn ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "--- COLD ENGINE STARTUP ---", "", false, true);
        pushRow(outRows, n, maxRows, "Startup Cabin Temp", t1Val, false, false, false, true);
        pushRow(outRows, n, maxRows, "Startup Fan Speed", kAccFanLabels[a.stage1Fan <= 8U ? a.stage1Fan : 8U], false, false, false, true);
        pushRow(outRows, n, maxRows, "Startup Airflow Vents", kAccAirflowLabels[a.stage1Airflow % 7U]);
        pushRow(outRows, n, maxRows, "Startup A/C Compressor", kAccAcLabels[a.stage1Ac % 3U]);
        pushRow(outRows, n, maxRows, "Startup Air Recirculation", kAccRecircLabels[a.stage1Recirc % 3U]);
        pushRow(outRows, n, maxRows, "Startup Rear Defroster", a.stage1RearDefrost ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Startup Heated Seats", kAccSeat1Labels[a.stage1SeatHeat % 4U]);
        pushRow(outRows, n, maxRows, "--- ONCE ENGINE WARMS UP ---", "", false, true);
        pushRow(outRows, n, maxRows, "Warmup Coolant Temp", cltVal, false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Cabin Temp", t2Val, false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Fan Speed", kAccFanLabels[a.stage2Fan <= 9U ? a.stage2Fan : 9U], false, false, false, true);
        pushRow(outRows, n, maxRows, "Warm Airflow Vents", kAccAirflowLabels[a.stage2Airflow % 7U]);
        pushRow(outRows, n, maxRows, "Warm A/C Compressor", kAccAcLabels[a.stage2Ac % 3U]);
        pushRow(outRows, n, maxRows, "Warm Rear Defroster", kAccRdefLabels[a.stage2RearDefrost % 3U]);
        pushRow(outRows, n, maxRows, "Auto Window Venting", kAccWinLabels[a.winMode % 5U]);
        pushRow(outRows, n, maxRows, "Windows to Vent", doorLbl);
        pushRow(outRows, n, maxRows, "Window Safety Speed Limit", a.parkedOnlyWindows ? "Parked 0 mph" : "<15 mph");
        pushRow(outRows, n, maxRows, "Cancel When Any Climate Btn Pressed", a.touchToCancel ? "ON (Recommended)" : "OFF");
        pushRow(outRows, n, maxRows, "Save Settings to Climate Unit", dirty ? "SAVE*" : "SAVE", true);
    } else if (sub == 4) {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        const bool effOg = isHandheldEffectiveOgPin8();
        const char* platVal = (s_v25.bcmPlatMode == 0U)
                                  ? (effOg ? "Auto: 98-02 9-3 / 9-5" : "Auto: 03-14 9-3 / BLS")
                                  : ((s_v25.bcmPlatMode == 1U) ? "03-14 9-3 / BLS" : "98-02 9-3 / 98-10 9-5");
        pushRow(outRows, n, maxRows, "Vehicle Generation", platVal);
        pushRow(outRows, n, maxRows, "Read Current Car Settings", s_v25.busy ? "WAIT" : "READ", true);
        if (!effOg) {
            pushRow(outRows, n, maxRows, "Auto Door Lock While Driving", b.speedAutoLock ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Key Fob Hold Window Close", b.euFobWindows ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Window Anti-Pinch Safety", b.doorAntiPinch ? "ON (4 Doors)" : "OFF");
            pushRow(outRows, n, maxRows, "Daytime Running Lights", kDrlModeNames[b.drlMode % 3U]);
            pushRow(outRows, n, maxRows, "Undo to Saved Factory Coding", "RESTORE", true);
            pushRow(outRows, n, maxRows, "Save Settings to Body Module", dirty ? "SAVE*" : "SAVE", true);
        } else {
            pushRow(outRows, n, maxRows, "Auto Door Lock While Driving", b.pin8TwiceLock ? "ON" : "OFF");
            pushRow(outRows, n, maxRows, "Lock Chirp & Heated Seats", kPin8DiceNames[b.pin8DiceMode % 3U]);
            pushRow(outRows, n, maxRows, "Undo to Saved Factory Coding", "RESTORE", true);
            pushRow(outRows, n, maxRows, "Save Settings to Body Module", dirty ? "SAVE*" : "SAVE", true);
        }
    } else if (sub == 5) {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        pushRow(outRows, n, maxRows, "Read Current Door Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Window Anti-Pinch Protection", b.doorAntiPinch ? "ON (All Doors)" : "OFF");
        pushRow(outRows, n, maxRows, "Key Fob Comfort Window Roll-Up", b.euFobWindows ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Undo to Saved Factory Coding", "RESTORE", true);
        pushRow(outRows, n, maxRows, "Save Settings to Door Modules", dirty ? "SAVE*" : "SAVE", true);
    } else if (sub == 6) {
        static constexpr const char* kChudPageNames[5] = {
            "Boost / Vacuum",
            "Coolant & Out Temp",
            "Battery Volts & RPM",
            "Torque & Horsepower",
            "Ethanol % / DPF Load"
        };
        const MiuExtraOpts& m = s_v25.miuStaged;
        pushRow(outRows, n, maxRows, "Read Current Cluster Settings", s_v25.busy ? "WAIT" : "READ", true);
        pushRow(outRows, n, maxRows, "Cluster Info HUD (07-11 / BLS)", m.clusterHudOn ? "ON (Wheel CLR/SET)" : "OFF");
        pushRow(outRows, n, maxRows, "Cluster Info HUD Page", kChudPageNames[m.clusterHudPage % 5U]);
        pushRow(outRows, n, maxRows, "Facelift Turbo Boost Gauge", m.turboBoostGauge ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Gear Shift Up Indicator", m.shiftLight ? "ON" : "OFF");
        pushRow(outRows, n, maxRows, "Odometer Memory Protection", "LOCKED [SAFE]", false, true);
        pushRow(outRows, n, maxRows, "Save Settings to Gauge Cluster", dirty ? "SAVE*" : "SAVE", true);
    }
    return n;
}

// STRICT STAGED-APPLY: mutates RAM ONLY; sets outWantApplyConfirmModal=true ONLY when user taps Save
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
            setStatusMsg(c.sclDelete ? "Staged: Safe to Unplug Steering Lock"
                                     : "Staged: Factory Steering Lock Required");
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
            c.pushStartOn = !c.pushStartOn;
        } else if (rowIdx == 12) {
            c.fob4thStartOn = !c.fob4thStartOn;
        } else if (rowIdx == 13) {
            gunkV245TriggerStartEngineNow();
            return true;
        } else if (rowIdx == 14) {
            const uint8_t nxt = static_cast<uint8_t>((c.r5TrigMode + 1U) % 4U);
            if (nxt != CIM_RS_TRIG_OFF && !c.r5HwConfirmed) {
                toastMsg("CONFIRM FUSE 24 + R5 + 15A DIODE (->R11:86)");
            } else {
                c.r5TrigMode = nxt;
                s_v25.uecStaged.r5RemoteStartEn = (nxt != CIM_RS_TRIG_OFF);
                if (nxt == CIM_RS_TRIG_4TH_HOLD || nxt == CIM_RS_TRIG_BOTH) {
                    setStatusMsg("Note: Panic alarm disabled while 4th-Button trigger is armed & locked");
                }
            }
        } else if (rowIdx == 15) {
            c.r5HoldMode = static_cast<uint8_t>((c.r5HoldMode + 1U) % 3U);
        } else if (rowIdx == 16) {
            static constexpr uint8_t kNextIdle[6] = {
                CIM_RS_IDLE_20M, CIM_RS_IDLE_10M, CIM_RS_IDLE_15M, CIM_RS_IDLE_20M, CIM_RS_IDLE_30M, CIM_RS_IDLE_5M
            };
            c.r5IdleMode = kNextIdle[c.r5IdleMode <= 5U ? c.r5IdleMode : 3U];
        } else if (rowIdx == 17) {
            c.r5HwConfirmed = !c.r5HwConfirmed;
            s_v25.uecStaged.r5HwConfirmed = c.r5HwConfirmed;
            if (!c.r5HwConfirmed) {
                c.r5TrigMode = CIM_RS_TRIG_OFF;
                s_v25.uecStaged.r5RemoteStartEn = false;
            }
            setStatusMsg(c.r5HwConfirmed
                             ? "Confirmed: 03-06 Auto + Fuse 24 + R5 + 15A >=45V Schottky (15SQ045/MBR1545 ->R11:86)"
                             : "Experimental R5 Remote Start Locked (Default OFF)");
        } else if (rowIdx == 18) {
            runAsyncJob(jobTestUecR5Relay2s, 0);
            return true;
        } else if (rowIdx == 19) {
            runAsyncJob(jobToggleCimParkedRemoteStart, 0);
            return true;
        } else if (rowIdx == 20) {
            outWantApplyConfirmModal = true;
            return true;
        }
    } else if (sub == 1) {
        UecExtraOpts& u = s_v25.uecStaged;
        if (rowIdx == 2)      u.cornerMode   = static_cast<uint8_t>((u.cornerMode + 1U) % 3U);
        else if (rowIdx == 3) {
            u.bulbMode = static_cast<uint8_t>((u.bulbMode + 1U) % 3U);
            setStatusMsg((u.bulbMode == 1U) ? "Staged Smart LED: Flicker Check OFF, Dead-Bulb Alert ON"
                       : ((u.bulbMode == 2U) ? "Staged Full LED: All Bulb Outage Alerts OFF"
                                             : "Staged Factory Halogen Bulb Checks"));
        }
        else if (rowIdx == 4) u.nightVoltIdx = static_cast<uint8_t>((u.nightVoltIdx + 1U) % 4U);
        else if (rowIdx == 5) u.drlVoltIdx   = static_cast<uint8_t>((u.drlVoltIdx + 1U) % 5U);
        else if (rowIdx == 6) {
            if (!u.r5RemoteStartEn && !u.r5HwConfirmed) {
                toastMsg("CONFIRM FUSE 24 + R5 + 15A DIODE (->R11:86)");
            } else {
                u.r5RemoteStartEn = !u.r5RemoteStartEn;
                if (!u.r5RemoteStartEn) s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_OFF;
                else if (s_v25.cimStaged.r5TrigMode == CIM_RS_TRIG_OFF) s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_5X_LOCK;
            }
        }
        else if (rowIdx == 7) {
            u.r5HwConfirmed = !u.r5HwConfirmed;
            s_v25.cimStaged.r5HwConfirmed = u.r5HwConfirmed;
            if (!u.r5HwConfirmed) {
                u.r5RemoteStartEn = false;
                s_v25.cimStaged.r5TrigMode = CIM_RS_TRIG_OFF;
            }
        }
        else if (rowIdx == 8) { runAsyncJob(jobTestUecR5Relay2s, 0); return true; }
        else if (rowIdx == 9) { outWantApplyConfirmModal = true; return true; }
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
    } else if (sub == 4) {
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
    } else if (sub == 5) {
        BcmExtraOpts& b = s_v25.bcmStaged;
        if (rowIdx == 2)      b.doorAntiPinch = !b.doorAntiPinch;
        else if (rowIdx == 3) b.euFobWindows  = !b.euFobWindows;
        else if (rowIdx == 4) { runAsyncJob(jobRestoreStockBcmSettings, 0); return true; }
        else if (rowIdx == 5) { outWantApplyConfirmModal = true; return true; }
    } else if (sub == 6) {
        MiuExtraOpts& m = s_v25.miuStaged;
        if (rowIdx == 2)      m.clusterHudOn    = !m.clusterHudOn;
        else if (rowIdx == 3) m.clusterHudPage  = static_cast<uint8_t>((m.clusterHudPage + 1U) % 5U);
        else if (rowIdx == 4) m.turboBoostGauge = !m.turboBoostGauge;
        else if (rowIdx == 5) m.shiftLight      = !m.shiftLight;
        else if (rowIdx == 7) { outWantApplyConfirmModal = true; return true; }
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
        snprintf(outSubtitle, subCap, "SAVE SETTINGS TO STEERING UNIT?");
        char mautoTxt[40];
        if (c.mautoMode == CIM_MAUTO_UI_OFF) {
            strcpy(mautoTxt, "Shifters:OFF");
        } else {
            snprintf(mautoTxt, sizeof(mautoTxt), "%s(%s/%s)",
                     (c.mautoMode == CIM_MAUTO_UI_FULLTIME) ? "FullTime" : "M-Gate",
                     cimWheelBtnPlainLabelA(c.upBtn),
                     cimWheelBtnPlainLabelA(c.dnBtn));
        }
        snprintf(outQuestion, qCap, "LockDelete:%s | %s",
                 c.sclDelete ? "ON" : "OFF", mautoTxt);
        char blTxt[12];
        if (!c.comfortOn) strcpy(blTxt, "OFF");
        else snprintf(blTxt, sizeof(blTxt), "%ux", static_cast<unsigned>(c.comfortFlash));
        static constexpr const char* kShortTrig[4] = {"OFF", "Fog2x=S", "Fog2x/3x", "Cruise"};
        snprintf(outDetail, detCap, "Sport:%s | Blink:%s | [EXP]R5:%s(%um)",
                 kShortTrig[c.tcmTrigger % 4U],
                 blTxt,
                 (c.r5TrigMode != CIM_RS_TRIG_OFF && c.r5HwConfirmed) ? "ON" : "OFF",
                 static_cast<unsigned>(cimRsIdleModeToMinutes(c.r5IdleMode)));
    } else if (sub == 1) {
        const UecExtraOpts& u = s_v25.uecStaged;
        snprintf(outSubtitle, subCap, "SAVE SETTINGS TO FRONT FUSEBOX?");
        snprintf(outQuestion, qCap, "Corner:%s | %s",
                 kUecCornerNames[u.cornerMode % 3U], kBulbNames[u.bulbMode % 3U]);
        snprintf(outDetail, detCap, "Night:%s | DRL:%s | [EXP]R5:%s",
                 kNightVoltNames[u.nightVoltIdx % 4U], kDrlVoltNames[u.drlVoltIdx % 5U],
                 (u.r5RemoteStartEn && u.r5HwConfirmed) ? "ON" : "OFF");
    } else if (sub == 2) {
        const RecExtraOpts& r = s_v25.recStaged;
        snprintf(outSubtitle, subCap, "SAVE SETTINGS TO REAR FUSEBOX?");
        snprintf(outQuestion, qCap, "3xBrake:%s | Panic:%s | %s",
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
        snprintf(outSubtitle, subCap, "SAVE WARMUP PRESET TO CLIMATE UNIT?");
        snprintf(outQuestion, qCap, "%s | Start:%s %s | @%s:%s",
                 effOn ? "ON" : "OFF",
                 t1, kAccFanLabels[a.stage1Fan <= 8U ? a.stage1Fan : 8U],
                 clt, kAccFanLabels[a.stage2Fan <= 9U ? a.stage2Fan : 9U]);
        snprintf(outDetail, detCap, "Warm:%s %s | Win:%s | BtnCancel:%s",
                 t2, kAccAirflowLabels[a.stage2Airflow % 7U],
                 kAccWinLabels[a.winMode % 5U],
                 a.touchToCancel ? "ON" : "OFF");
    } else if (sub == 5) {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        snprintf(outSubtitle, subCap, "SAVE SETTINGS TO DOOR MODULES?");
        snprintf(outQuestion, qCap, "Anti-Pinch:%s | Fob Windows:%s",
                 b.doorAntiPinch ? "ON" : "OFF", b.euFobWindows ? "ON" : "OFF");
        snprintf(outDetail, detCap, "Saves factory backup before updating all 4 doors");
    } else if (sub == 6) {
        const MiuExtraOpts& m = s_v25.miuStaged;
        snprintf(outSubtitle, subCap, "SAVE SETTINGS TO GAUGE CLUSTER?");
        snprintf(outQuestion, qCap, "Cluster HUD:%s | Boost:%s | Shift:%s",
                 m.clusterHudOn ? "ON" : "OFF",
                 m.turboBoostGauge ? "ON" : "OFF",
                 m.shiftLight ? "ON" : "OFF");
        snprintf(outDetail, detCap, "Odometer memory remains permanently write-protected");
    } else {
        const BcmExtraOpts& b = s_v25.bcmStaged;
        if (!isHandheldEffectiveOgPin8()) {
            snprintf(outSubtitle, subCap, "SAVE BODY & LOCK SETTINGS?");
            snprintf(outQuestion, qCap, "AutoLock:%s | FobWin:%s | DRL:%s",
                     b.speedAutoLock ? "ON" : "OFF", b.euFobWindows ? "ON" : "OFF",
                     kDrlModeNames[b.drlMode % 3U]);
            snprintf(outDetail, detCap, "Auto-saves original coding backup | Door Safety:%s",
                     b.doorAntiPinch ? "ON" : "OFF");
        } else {
            snprintf(outSubtitle, subCap, "SAVE PRE-2007 BODY SETTINGS?");
            snprintf(outQuestion, qCap, "Auto Speed-Lock:%s | Chirp:%s",
                     b.pin8TwiceLock ? "ON" : "OFF", kPin8DiceNames[b.pin8DiceMode % 3U]);
            snprintf(outDetail, detCap, "1998-2002 9-3 / 1998-2010 9-5 Body & Locks");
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
    bool openSub = false;
    (void)gunkV245ActivateExtraHubRow(rowIdx, openSub);
}

// =============================================================================
// 3. STEERING LOCK & KEYS: KEY BACKUP & SLOT VIEWER (Key #1 Permanently Protected)
// =============================================================================
int gunkV245BuildCimKeyViewerRows(GunkV245MenuRowOut* outRows, int maxRows) {
    ensure5IskDefaults();
    int n = 0;
    pushRow(outRows, n, maxRows, "Save Key Backup & Read Key Slots", s_v25.busy ? "WAIT" : "BACKUP", true);
    pushRow(outRows, n, maxRows, "Vehicle VIN", s_v25.viewerLoaded ? s_v25.viewerVin : "TAP BACKUP ABOVE", false, true);

    char vVal[28];
    if (s_v25.viewerVaultSaved) {
        snprintf(vVal, sizeof(vVal), "%u CAR(S) SAVED", static_cast<unsigned>(s_v25.vaultCount ? s_v25.vaultCount : 1U));
    } else {
        strcpy(vVal, "READY");
    }
    pushRow(outRows, n, maxRows, "Saved Multi-Car Key Vault", vVal, false, true);

    for (uint8_t s = 0U; s < 5U; ++s) {
        char lbl[40], val[28];
        if (s == 0U) {
            strcpy(lbl, "Key #1 (Primary Master Key)");
            if (s_v25.viewerLoaded && s_v25.viewerNativeCnt >= 1U) {
                snprintf(val, sizeof(val), "%02X%02X%02X%02X [SAFE]",
                         s_v25.viewerNativeIds[0][0], s_v25.viewerNativeIds[0][1],
                         s_v25.viewerNativeIds[0][2], s_v25.viewerNativeIds[0][3]);
            } else {
                strcpy(val, "PROTECTED");
            }
        } else {
            snprintf(lbl, sizeof(lbl), "Factory Key Slot #%u", static_cast<unsigned>(s + 1U));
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
        snprintf(lbl, sizeof(lbl), "Shared Multi-Car Key #%u", static_cast<unsigned>(i + 2U));
        if (s_v25.slots5IskRead && isCim5IskSlotPopulated(s_v25.base5Isk[i])) {
            snprintf(val, sizeof(val), "ID %02X%02X%02X%02X",
                     s_v25.base5Isk[i].ide[0], s_v25.base5Isk[i].ide[1],
                     s_v25.base5Isk[i].ide[2], s_v25.base5Isk[i].ide[3]);
        } else {
            strcpy(val, s_v25.slots5IskRead ? "EMPTY" : "READ FIRST");
        }
        pushRow(outRows, n, maxRows, lbl, val, false, true);
    }

    pushRow(outRows, n, maxRows, "Full Steering Unit Master Backup", "WIZARD", false, false, true);
    return n;
}

void gunkV245ActivateCimKeyViewerRow(int rowIdx, bool& outOpenMasterBackupWiz) {
    outOpenMasterBackupWiz = false;
    char gateErr[64]{};
    if (!gunkV245CheckLiveCarUiPreGate(false, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : "CONNECT TO CAR, KEY ON & TAP READ CAR");
        return;
    }
    if (rowIdx == 0) {
        runAsyncJob(jobReadCim93Lc66Viewer, 0);
    } else if (rowIdx == 12) {
        outOpenMasterBackupWiz = true;
    }
}

// =============================================================================
// 4. STEERING LOCK & KEYS: ZERO-HEX-CODE GUIDED KEY WIZARDS (Add Blank Key + Share Across 2-5 Cars)
// =============================================================================
bool gunkV245HasUnsaved5IskChanges() {
    ensure5IskDefaults();
    return memcmp(s_v25.staged5Isk, s_v25.base5Isk, sizeof(s_v25.base5Isk)) != 0;
}

bool gunkV245IsCim5IskStepperRow(int) {
    return false; // Zero manual hex-code entry rows!
}

int gunkV245BuildCim5IskRows(GunkV245MenuRowOut* outRows, int maxRows) {
    ensure5IskDefaults();
    ensureSavedDonorKeyLoaded();
    int n = 0;
    const bool hexOn = gunkV245IsTechHexView();
    const bool dirty = gunkV245HasUnsaved5IskChanges();

    pushRow(outRows, n, maxRows, "Read Key Currently in Ignition", s_v25.busy ? "WORKING..." : "READ KEY", true);

    char ideVal[28];
    if (s_v25.probeKind == IGN_KEY_NONE) {
        strcpy(ideVal, "KEY ON");
    } else if (s_v25.probeKind == IGN_KEY_NO_TRANSP) {
        strcpy(ideVal, "NO KEY");
    } else if (hexOn) {
        snprintf(ideVal, sizeof(ideVal), "%02X%02X%02X%02X",
                 s_v25.probeIde[0], s_v25.probeIde[1], s_v25.probeIde[2], s_v25.probeIde[3]);
    } else {
        strcpy(ideVal, (s_v25.probeKind == IGN_KEY_VIRGIN) ? "BLANK KEY" : "DETECTED");
    }
    pushRow(outRows, n, maxRows, s_v25.probeSummary, ideVal, false, true, false, false, true,
            (s_v25.probeKind == IGN_KEY_VIRGIN || s_v25.probeKind == IGN_KEY_NATIVE_CAR) ? kColGreenSwatch : kColAmberSwatch);

    // Wizard A: Add New Blank Key (Zero Hex Codes)
    pushRow(outRows, n, maxRows, "Add Blank Key 1/2: Backup & Unlock Swap",
            s_v25.blankKeySwapReady ? "SWAP NOW" : "STEP 1", true);
    pushRow(outRows, n, maxRows, "Add Blank Key 2/2: Pair New Key #2",
            s_v25.blankKeySwapReady ? "READY!" : "STEP 2", true);

    // Wizard B: Share Existing Key Across 2-5 Cars (Zero Hex Codes)
    pushRow(outRows, n, maxRows, "Share Key 1/3: Copy Key From Donor Car", "COPY KEY", true);

    char donorVal[28];
    if (s_v25.savedDonorValid && strlen(s_v25.savedDonorKey.donorVin) >= 17U) {
        snprintf(donorVal, sizeof(donorVal), "VIN ...%s", s_v25.savedDonorKey.donorVin + 13);
    } else {
        strcpy(donorVal, "NONE SAVED");
    }
    pushRow(outRows, n, maxRows, "Saved Donor Car Key", donorVal, false, true, false, false, true,
            s_v25.savedDonorValid ? kColGreenSwatch : kColAmberSwatch);

    char slotVal[20];
    snprintf(slotVal, sizeof(slotVal), "Slot #%u (Key #1 Safe)", static_cast<unsigned>(s_v25.targetSlot2To5));
    pushRow(outRows, n, maxRows, "Target Shared Key Slot", slotVal);

    pushRow(outRows, n, maxRows, "Share Key 2/3: Unlock Target Car Swap",
            s_v25.shareTargetReady ? "SWAP NOW" : "STEP 2", true);
    pushRow(outRows, n, maxRows, "Share Key 3/3: Pair Swapped Donor Key",
            s_v25.shareTargetReady ? "PAIR KEY!" : "STEP 3", true);

    char clrLbl[40];
    snprintf(clrLbl, sizeof(clrLbl), "Remove Shared Key From Slot #%u", static_cast<unsigned>(s_v25.targetSlot2To5));
    pushRow(outRows, n, maxRows, clrLbl, "CLEAR", true);

    for (uint8_t i = 0U; i < 4U; ++i) {
        char sl[36], sv[28];
        snprintf(sl, sizeof(sl), "Shared Multi-Car Slot #%u", static_cast<unsigned>(i + 2U));
        const bool pop = isCim5IskSlotPopulated(s_v25.staged5Isk[i]);
        const bool chg = (memcmp(&s_v25.staged5Isk[i], &s_v25.base5Isk[i], sizeof(Cim5IskSlot)) != 0);
        if (pop) {
            if (hexOn) {
                snprintf(sv, sizeof(sv), "%02X%02X%02X%02X%s",
                         s_v25.staged5Isk[i].ide[0], s_v25.staged5Isk[i].ide[1],
                         s_v25.staged5Isk[i].ide[2], s_v25.staged5Isk[i].ide[3],
                         chg ? "*" : "");
            } else {
                snprintf(sv, sizeof(sv), "%s", chg ? "PAIRED*" : "PAIRED");
            }
        } else {
            snprintf(sv, sizeof(sv), "%s", chg ? "EMPTY*" : "EMPTY");
        }
        pushRow(outRows, n, maxRows, sl, sv, false, true);
    }

    if (dirty) {
        pushRow(outRows, n, maxRows, "Save Slot Removal to Car", "SAVE*", true);
    }
    return n;
}

void gunkV245StepCim5IskRow(int, int) {}

void gunkV245ActivateCim5IskRow(int rowIdx, bool& outWantApply5IskModal, bool& outOpenVirginKeyWiz) {
    ensure5IskDefaults();
    ensureSavedDonorKeyLoaded();
    outWantApply5IskModal = false;
    outOpenVirginKeyWiz   = false;

    auto checkPreGate = [&]() -> bool {
        char gateErr[64]{};
        if (!gunkV245CheckLiveCarUiPreGate(false, gateErr, sizeof(gateErr))) {
            toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
            return false;
        }
        return true;
    };

    if (rowIdx == 0) {
        if (checkPreGate()) runAsyncJob(jobReadKeyInIgnition, 0);
        return;
    }
    if (rowIdx == 2) {
        if (checkPreGate()) runAsyncJob(jobGuidedAddBlankKeyStep1, 0);
        return;
    }
    if (rowIdx == 3) {
        if (checkPreGate()) runAsyncJob(jobGuidedAddBlankKeyStep2, 0);
        return;
    }
    if (rowIdx == 4) {
        if (checkPreGate()) runAsyncJob(jobGuidedShareKeyStep1CopyDonor, 0);
        return;
    }
    if (rowIdx == 6) {
        s_v25.targetSlot2To5 = (s_v25.targetSlot2To5 >= 5U) ? 2U : static_cast<uint8_t>(s_v25.targetSlot2To5 + 1U);
        icm2UiMarkAllDirty();
        return;
    }
    if (rowIdx == 7) {
        if (checkPreGate()) runAsyncJob(jobGuidedShareKeyStep2PrepTarget, 0);
        return;
    }
    if (rowIdx == 8) {
        if (checkPreGate()) runAsyncJob(jobGuidedShareKeyStep3PairTarget, 0);
        return;
    }
    if (rowIdx == 9) {
        if (!checkPreGate()) return;
        Cim5IskSlot& dst = s_v25.staged5Isk[s_v25.targetSlot2To5 - 2U];
        memset(dst.ide, 0xFF, 4U);
        memset(dst.isk, 0xFF, 6U);
        outWantApply5IskModal = true;
        return;
    }
    if (rowIdx == 14 && gunkV245HasUnsaved5IskChanges()) {
        if (!checkPreGate()) return;
        outWantApply5IskModal = true;
    }
}

void gunkV245Format5IskConfirm(char* outSubtitle, size_t subCap,
                               char* outQuestion, size_t qCap,
                               char* outDetail, size_t detCap) {
    ensure5IskDefaults();
    snprintf(outSubtitle, subCap, "SAVE SHARED MULTI-CAR KEYS?");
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
        snprintf(outQuestion, qCap, "%d Shared Key(s) | #%d ID %02X%02X%02X%02X",
                 activeCnt, lastSlot, s.ide[0], s.ide[1], s.ide[2], s.ide[3]);
    } else {
        snprintf(outQuestion, qCap, "Clear Shared Key Slots #2..#5?");
    }
    snprintf(outDetail, detCap, "Master Key #1 & Factory Immobilizer Stay 100%% Safe");
}

void gunkV245ExecuteConfirmed5IskApply() {
    runAsyncJob(jobApplyConfirmed5IskSlots, 0);
}

// =============================================================================
// 5. STEERING LOCK & KEYS: STEERING LOCK DELETE & OLD FAULT CLEAR
// =============================================================================
int gunkV245BuildCimSclStatusRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    pushRow(outRows, n, maxRows, "Steering Lock Delete", "AUTO ON WHEN UPGRADED", false, true, false, false, true, kColGreenSwatch);
    pushRow(outRows, n, maxRows, "6-Pin Steering Lock Plug", "SAFE TO UNPLUG", false, true);
    pushRow(outRows, n, maxRows, "Open: Module Upgrades -> Steering & Keys",
            s_v25.gunked[0] ? "UPGRADED" : "OPEN", false, false, true);
    pushRow(outRows, n, maxRows, "Clear Old Steering Lock Faults", s_v25.busy ? "WAIT" : "CLEAR", true);
    pushRow(outRows, n, maxRows, "Last Clear Result", s_v25.sclClearStatus, false, true);
    return n;
}

void gunkV245ActivateCimSclStatusRow(int rowIdx, bool& outJumpToGunkModules) {
    outJumpToGunkModules = false;
    if (rowIdx == 2) {
        s_v25.activeSub      = 0;
        outJumpToGunkModules = true;
    } else if (rowIdx == 3) {
        char gateErr[64]{};
        if (!gunkV245CheckLiveCarUiPreGate(false, gateErr, sizeof(gateErr))) {
            toastMsg(gateErr[0] ? gateErr : "CONNECT TO CAR, KEY ON & TAP READ CAR");
            return;
        }
        runAsyncJob(jobClearOldSclFaults, 0);
    }
}

// =============================================================================
// 6. AIRBAG & SEATBELT SRS (FORENSIC SQUIB OHMS, $A9 81 0x550+0x650 & GMW3110 $04 RESET)
// =============================================================================
int gunkV245BuildSdmAirbagRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    const bool hexOn = gunkV245IsTechHexView();
    static constexpr uint32_t kColRedSwatch = 0xFF3B30UL;

    if (!s_v25.sdmScanned) {
        pushRow(outRows, n, maxRows, "AIRBAG LIGHT: TAP SCAN TO CHECK", "READY",
                false, true, false, false, true, kColAmberSwatch);
    } else if (!s_v25.sdmOnline) {
        pushRow(outRows, n, maxRows, "AIRBAG MODULE NOT RESPONDING", "KEY ON?",
                false, true, false, false, true, kColAmberSwatch);
    } else if (s_v25.sdmCrashB0051) {
        pushRow(outRows, n, maxRows, "AIRBAG LIGHT: ON - CRASH LATCHED", "REPLACE",
                false, true, false, false, true, kColRedSwatch);
    } else if (s_v25.sdmDtcCount > 0U) {
        char sumLbl[44];
        snprintf(sumLbl, sizeof(sumLbl), "AIRBAG LIGHT: ON - %u FAULT%s ACTIVE",
                 static_cast<unsigned>(s_v25.sdmDtcCount),
                 (s_v25.sdmDtcCount == 1U) ? "" : "S");
        pushRow(outRows, n, maxRows, sumLbl, "FAULT",
                false, true, false, false, true, kColRedSwatch);
    } else {
        pushRow(outRows, n, maxRows, "AIRBAG LIGHT: OFF - SYSTEM HEALTHY", "HEALTHY",
                false, true, false, false, true, kColGreenSwatch);
    }

    pushRow(outRows, n, maxRows, "Scan Airbag & Seatbelt System", s_v25.busy ? "WORKING..." : "SCAN", true);
    pushRow(outRows, n, maxRows, "View Live Igniter Wiring (Ohms)", s_v25.sdmShowOhms ? "SHOWN" : "SHOW", true);
    pushRow(outRows, n, maxRows, "Reset Airbag Light", s_v25.sdmCrashB0051 ? "LOCKED" : "RESET", true);

    if (!s_v25.sdmScanned) {
        pushRow(outRows, n, maxRows, "Mechanic Tip", "Turn Key ON (Engine Off)", false, true);
        return n;
    }
    if (!s_v25.sdmOnline) {
        pushRow(outRows, n, maxRows, "Connection Check", "Verify Key ON & OBD Plug", false, true);
        return n;
    }

    if (s_v25.sdmResetNote[0]) {
        pushRow(outRows, n, maxRows, "Fix Open Plug Below, Then Tap Reset", "ACTIVE", false, true);
    }

    char idVal[28];
    if (hexOn) {
        snprintf(idVal, sizeof(idVal), "0x%03X (%s)", s_v25.sdmTxId, s_v25.sdmSwPn);
    } else {
        snprintf(idVal, sizeof(idVal), "%s", s_v25.sdmSwPn);
    }
    pushRow(outRows, n, maxRows, "Airbag Module Part No.", idVal, false, true);

    if (s_v25.sdmDtcCount == 0U) {
        pushRow(outRows, n, maxRows, "Stored Airbag & Belt Faults", "NONE [GOOD]", false, true);
    } else {
        for (uint8_t d = 0U; d < s_v25.sdmDtcCount; ++d) {
            const uint16_t raw = s_v25.sdmDtcs[d];
            const char pfx = "PCBU"[(raw >> 14U) & 3U];
            char codeVal[28];
            if (hexOn) {
                snprintf(codeVal, sizeof(codeVal), "%c%04X-%02X", pfx, raw & 0x3FFFU, s_v25.sdmDtcSym[d]);
            } else {
                snprintf(codeVal, sizeof(codeVal), "%c%04X %s",
                         pfx, raw & 0x3FFFU, (raw == 0x8051U) ? "CRASH" : "FAULT");
            }
            const char* plain = gunk_vtis::describeSaab93SdmDtcPlain(raw, s_v25.sdmDtcSym[d]);
            pushRow(outRows, n, maxRows, plain, codeVal, false, true);
        }
    }

    if (s_v25.sdmShowOhms) {
        pushRow(outRows, n, maxRows, "Seatbelt Buckle Sensors", s_v25.sdmBuckleTxt, false, true);
        size_t specCnt = 0U;
        const gunk_vtis::SdmSquibSpec* specs = gunk_vtis::getSaab93SdmSquibSpecs(specCnt);
        for (size_t s = 0U; s < 10U && s < specCnt; ++s) {
            char oVal[28];
            const float r = s_v25.sdmOhms[s];
            switch (s_v25.sdmLoopSt[s]) {
                case gunk_vtis::SdmLoopState::NOT_EQUIPPED:
                    strcpy(oVal, "Not Equipped");
                    break;
                case gunk_vtis::SdmLoopState::GOOD:
                    snprintf(oVal, sizeof(oVal), "%.1f \xCE\xA9 [GOOD]", static_cast<double>(r));
                    break;
                case gunk_vtis::SdmLoopState::MARGINAL:
                    snprintf(oVal, sizeof(oVal), "%.1f \xCE\xA9 [CHECK]", static_cast<double>(r));
                    break;
                case gunk_vtis::SdmLoopState::OPEN_CIRCUIT: {
                    const char* shortLoc = (s <= 1U) ? "Clockspring"
                                         : (s == 4U || s == 5U || s >= 8U) ? "Seat Plug"
                                         : "Check Plug";
                    snprintf(oVal, sizeof(oVal), "%.1f \xCE\xA9 [OPEN-%s]", static_cast<double>(r), shortLoc);
                    break;
                }
                case gunk_vtis::SdmLoopState::SHORTED_WIRE:
                    snprintf(oVal, sizeof(oVal), "%.1f \xCE\xA9 [SHORTED]", static_cast<double>(r));
                    break;
            }
            pushRow(outRows, n, maxRows, specs[s].mechanic_name, oVal, false, true);
        }
    }
    return n;
}

void gunkV245ActivateSdmAirbagRow(int rowIdx) {
    if (rowIdx == 1) {
        runAsyncJob(jobSdmAirbagReadOrClear, 0);
    } else if (rowIdx == 2) {
        if (!s_v25.sdmScanned) {
            s_v25.sdmShowOhms = true;
            runAsyncJob(jobSdmAirbagReadOrClear, 0);
        } else {
            s_v25.sdmShowOhms = !s_v25.sdmShowOhms;
            icm2UiMarkAllDirty();
        }
    } else if (rowIdx == 3) {
        char gateErr[64]{};
        if (!gunkV245CheckLiveCarUiPreGate(false, gateErr, sizeof(gateErr))) {
            toastMsg(gateErr[0] ? gateErr : "CONNECT TO CAR, KEY ON & TAP READ CAR");
            return;
        }
        runAsyncJob(jobSdmAirbagReadOrClear, 1);
    }
}

// =============================================================================
// 7. BACKGROUND GUNKSPS ENGINE (POWERS TECH 2 SPS & RESTORE FACTORY STOCK)
// =============================================================================
namespace {

struct HandheldOfflineSpsState {
    bool                      gathered   = false;
    bool                      shieldOk   = false;
    gunk_vtis::GunkSpsCalMode calMode    = gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED;
    gunk_vtis::LiveEcuSpsInfo cimInfo{};
    uint8_t                   onlineCnt  = 0U;
    char                      shieldNote[32] = "READY";
} s_offlineSps;

void jobOfflineSpsGather(int) {
    if (!g_dongle.isCarConnectedNow()) {
        toastMsg("NOT CONNECTED TO CAR");
        return;
    }
    setStatusMsg("Checking Key & Part Number...");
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
        if (!handheldIsotpTransceive(bus, txId, rxId, txPdu, txLen, rxBuf, sizeof(rxBuf), rxLen, timeoutMs, outNrc)) {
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
        strcpy(s_offlineSps.shieldNote, "STEERING UNIT OFFLINE");
    } else if (verd.allowed) {
        strcpy(s_offlineSps.shieldNote, "12842079AA VERIFIED");
    } else if (cimInfo.sw_pn == 12821667UL) {
        strcpy(s_offlineSps.shieldNote, "2010+ SW PROTECTED");
    } else {
        strcpy(s_offlineSps.shieldNote, "03-05 HW PROTECTED");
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
    snprintf(msg, sizeof(msg), "%u Module(s) Online | %s", static_cast<unsigned>(online), s_offlineSps.shieldNote);
    setStatusMsg(msg);
    toastMsg(msg);
}

void jobOfflineSpsProgramCim(int forceStockMode) {
    char gateErr[64]{};
    if (!gunkV245RequireLiveVehicleReadyWorker(GD_BUS_PBUS_500K, 0x245U, 0x645U, true, true, gateErr, sizeof(gateErr))) {
        toastMsg(gateErr[0] ? gateErr : gunk_vtis::kLiveCarGateBlockMsg);
        return;
    }
    if (!s_v25.tenderConfirmed) { toastMsg("CONFIRM 12V BATTERY CHARGER FIRST"); return; }

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.vbatMv < 10700U) {
        toastMsg("CONNECT 12V BATTERY CHARGER (>= 10.7V)");
        return;
    }

    char vErr[64] = {};
    if (!secVaultSelfTest0365(vErr, sizeof(vErr))) {
        toastMsg("SECURITY KEY VAULT NOT LOADED");
        return;
    }

    setStatusMsg("Checking Key & Part Number...");
    uint32_t targetCalPn = 12842079UL;
    if (!verifyLiveCimMultiYearPnGateHandheld(targetCalPn)) {
        return;
    }

    std::vector<uint8_t> loader867, stock179k;
    if (!loadCimLoaderAndStockAppFromSd(loader867, stock179k, targetCalPn)) {
        toastMsg("MISSING MATCHING STEERING PACKAGE ON MEMORY CARD");
        return;
    }

    const gunk_vtis::GunkSpsCalMode reqMode =
        (forceStockMode != 0) ? gunk_vtis::GunkSpsCalMode::FACTORY_STOCK : s_offlineSps.calMode;

    gunk_vtis::ResolvedSpsCalibration cal{};
    cal.mode           = reqMode;
    cal.target_tag     = "03_CIM";
    cal.target_app_pn  = targetCalPn;
    cal.alpha_code     = (targetCalPn == 12821667UL) ? "BA" : ((targetCalPn == 12805099UL) ? "AD" : "AA");
    cal.loader_addr    = CIM_MOD749_LOADER_LOAD_ADDR;
    cal.loader_payload = std::move(loader867);
    cal.app_base_addr  = CIM_APP_FLASH_BASE_ADDR;

    uint16_t crcs[3]{};
    uint32_t detPn = 0UL;
    uint8_t  detEra = 0U;
    std::wstring wErr;
    if (!cim_patches::buildMultiEraGunkCim179k(
            stock179k.data(), stock179k.size(),
            reqMode == gunk_vtis::GunkSpsCalMode::FACTORY_STOCK,
            nullptr, nullptr, cal.app_payload, &detPn, &detEra, crcs, wErr) ||
        detPn != targetCalPn) {
        toastMsg("STEERING SOFTWARE CHECKSUM BUILD FAILED");
        return;
    }
    cal.three_bank_ok = gunk_vtis::verifyCim12842079ThreeBankCrc(cal.app_payload.data(), cal.app_payload.size());
    cal.app_crc32     = gunk_vtis::crc32Ieee(cal.app_payload.data(), cal.app_payload.size());
    gunk_vtis::sha256Compute(cal.app_payload.data(), cal.app_payload.size(), cal.app_sha256);
    cal.ready = cal.three_bank_ok;

    char vinBuf[18]{};
    if (!ensureCim512BackupAndKeyGateHandheld(vinBuf)) {
        return;
    }

    char stgErr[64] = {};
    if (!gdBlkxEnsureStageFlashReady(stgErr, sizeof(stgErr))) {
        toastMsg(stgErr[0] ? stgErr : "UPDATE DONGLE FIRMWARE FOR STAGED FLASHING");
        return;
    }

    std::vector<uint8_t> gdj2;
    uint32_t gdjCrc = 0U;
    uint8_t  gdjSha[32]{};
    if (!gunk_vtis::buildCim12842079Gdj2Image(cal, false, 10700U, gdj2, gdjCrc, gdjSha)) {
        toastMsg("FAILED PREPARING DONGLE UPDATE IMAGE");
        return;
    }

    s_v25.flashWriteActive = true;
    flashFlightBeginJob("SPS_CIM", GD_BUS_PBUS_500K, 0x245U, "offline_gunksps_blkx");
    (void)g_dongle.setDiagLock(true, true);

    HandheldStageProgCtx pctx{"CIM", CIM_MOD749_LOADER_SIZE_BYTES + CIM_APP_FLASH_SIZE_BYTES, CIM_MOD749_LOADER_SIZE_BYTES};
    GdBlkxJobResult jres{};
    char runErr[64] = {};
    const bool ok = gdBlkxRunStageJobV2(GD_BLKX_JOB_CIM_FLASH_179K, gdj2.data(), static_cast<uint32_t>(gdj2.size()),
                                        false, 10700U, blkxSeedKeyRelayCb, nullptr, 300000UL,
                                        jres, blkxStageProgressCb, &pctx, runErr, sizeof(runErr));

    (void)g_dongle.setDiagLock(false, false);
    s_v25.flashWriteActive = false;
    flashFlightEndJob(ok, ok ? "Programming Complete" : runErr);

    if (!ok) {
        flashFlightNoteCan(GD_BUS_PBUS_500K, 0x245U, jres.failOp, jres.nrc);
        toastMsg(runErr[0] ? runErr : "STEERING SOFTWARE UPDATE FAILED");
        return;
    }
    s_v25.gunked[0] = (reqMode == gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED);
    setStatusMsg("Clearing Neighbor Fault Codes & Syncing Car Registry...");
    gunkV245SweepPostFlashTransientUCodes(1500U);
    syncPostWriteRegistryF8();
    setStatusMsg(reqMode == gunk_vtis::GunkSpsCalMode::FACTORY_STOCK
                     ? "Factory Stock Software Restored"
                     : "Custom Upgrade Complete");
    toastMsg(reqMode == gunk_vtis::GunkSpsCalMode::FACTORY_STOCK
                 ? "FACTORY STOCK SOFTWARE RESTORED"
                 : "PROGRAMMING COMPLETE");
}

} // namespace

int gunkV245BuildOfflineSpsRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    const bool usbOk      = g_dongle.isUsbConnected();
    const bool bleStageOk = !usbOk && ls.bleConnected && gdBlkxStageFlashReady();

    pushRow(outRows, n, maxRows, "Dongle Connection",
            usbOk ? "USB READY" : (bleStageOk ? "WIRELESS OK" : "CONNECT"),
            false, true, false, false, true, (usbOk || bleStageOk) ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "12V Battery Charger Connected", s_v25.tenderConfirmed ? "CONFIRMED" : "TAP CONFIRM", true);
    pushRow(outRows, n, maxRows, "Check Vehicle Part Numbers", s_v25.busy ? "WORKING..." : "SCAN CAR", true);

    const bool isEnh = (s_offlineSps.calMode == gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED);
    pushRow(outRows, n, maxRows, "Software Choice", isEnh ? "CUSTOM UPGRADE" : "FACTORY STOCK", true);

    char hwVal[28];
    if (!s_offlineSps.gathered) {
        strcpy(hwVal, "--");
    } else {
        snprintf(hwVal, sizeof(hwVal), "%lu / %lu",
                 static_cast<unsigned long>(s_offlineSps.cimInfo.hw_pn),
                 static_cast<unsigned long>(s_offlineSps.cimInfo.sw_pn));
    }
    pushRow(outRows, n, maxRows, "Steering Unit Part Numbers", hwVal, false, true);
    pushRow(outRows, n, maxRows, "Compatibility Check", s_offlineSps.shieldNote, false, true, false, false, true,
            s_offlineSps.shieldOk ? kColGreenSwatch : kColAmberSwatch);
    pushRow(outRows, n, maxRows, "Install Selected Software", isEnh ? "INSTALL" : "RESTORE", true);
    pushRow(outRows, n, maxRows, "Progress", s_v25.status, false, true);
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

void gunkV245ReloadOnboardGpack() {
    s_onboardGpack.close();
    if (s_spiffsGpackFile) s_spiffsGpackFile.close();
    s_spiffsGpackPos    = 0UL;
    s_onboardGpackTried = false;
    strcpy(s_onboardGpackSource, "NONE");
    (void)ensureOnboardGpackOpen();
}

bool gunkV245QueryOnboardGpackDiag(GunkOnboardGpackDiag& outDiag, bool verifyPoolSha256) {
    memset(&outDiag, 0, sizeof(outDiag));
    strcpy(outDiag.source, "NONE");
    if (!ensureOnboardGpackOpen()) {
        return false;
    }
    if (verifyPoolSha256 && !s_onboardGpack.verifyFullPoolIntegrity()) {
        return false;
    }
    outDiag.loaded      = true;
    outDiag.cal_count   = s_onboardGpack.header().cal_count;
    outDiag.blob_count  = s_onboardGpack.header().blob_count;
    outDiag.total_bytes = s_onboardGpack.header().total_file_bytes;
    strncpy(outDiag.source, s_onboardGpackSource, sizeof(outDiag.source) - 1U);
    return true;
}

bool gunkV245SelfTestOnboardGpackPatches(bool& outCimOk, bool& outNonCimOk) {
    if (!ensureOnboardGpackOpen()) {
        outCimOk    = true;
        outNonCimOk = true;
        return true;
    }
    outCimOk    = false;
    outNonCimOk = false;

    std::vector<uint8_t> ldr867, stock179k, patched179k;
    if (loadCimLoaderAndStockAppFromSd(ldr867, stock179k, 12842079UL) &&
        gunkdong_crc32_ieee(stock179k.data(), stock179k.size()) == 0x9EDE969FUL) {
        std::wstring wErr;
        uint16_t bankCrcs[3]{}, sChk[3]{}, cChk[3]{};
        if (cim_patches::buildDefaultGunkCim12842079(
                stock179k.data(), stock179k.size(), patched179k, bankCrcs, wErr, nullptr) &&
            ::cim_fw_verify_3bank_crc(patched179k.data(), patched179k.size(), sChk, cChk)) {
            outCimOk = true;
        }
    }

    int idxUec = s_onboardGpack.findMatchingCalForModule(GD_FMOD_UEC, 1U, 2006U, false, 12783250UL, 12783250UL, 0U);
    int idxRec = s_onboardGpack.findMatchingCalForModule(GD_FMOD_REC, 1U, 2006U, false, 12772126UL, 12772126UL, 0U);
    int idxAcc = s_onboardGpack.findMatchingCalForModule(GD_FMOD_ACC, 1U, 2006U, false, 12758248UL, 12758248UL, 0U);
    std::vector<uint8_t> l1, a1, l2, a2, l3, a3;
    if (idxUec >= 0 && idxRec >= 0 && idxAcc >= 0 &&
        s_onboardGpack.resolveModuleCalibration(idxUec, gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED, nullptr, l1, a1, nullptr) &&
        s_onboardGpack.resolveModuleCalibration(idxRec, gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED, nullptr, l2, a2, nullptr) &&
        s_onboardGpack.resolveModuleCalibration(idxAcc, gunk_vtis::GunkSpsCalMode::GUNK_ENHANCED, nullptr, l3, a3, nullptr)) {
        outNonCimOk = true;
    }
    return outCimOk && outNonCimOk;
}

namespace {

bool loadStagedDongleC6Binary(std::vector<uint8_t>& outBytes, char* outErr, size_t errCap) {
    outBytes.clear();
    if (backupStoreEnsureSpiffs() && SPIFFS.exists("/gunkdong_c6.bin")) {
        fs::File f = SPIFFS.open("/gunkdong_c6.bin", FILE_READ);
        if (f && f.size() >= 4096U && f.size() <= 1376256U) {
            outBytes.resize(f.size());
            const size_t got = f.read(outBytes.data(), outBytes.size());
            f.close();
            if (got == outBytes.size()) return true;
            outBytes.clear();
        } else if (f) {
            f.close();
        }
    }
    static constexpr const char* kSdC6Paths[4] = {
        "/FIRMWARE/GunkDong.ino.bin",
        "/FIRMWARE/gunkdong_c6.bin",
        "/GUNKYstuff/FIRMWARE/GunkDong.ino.bin",
        "/GunkDong.ino.bin"
    };
    for (const char* sp : kSdC6Paths) {
        if (readRawSdFile(sp, outBytes) && outBytes.size() >= 4096U) {
            return true;
        }
    }
    if (outErr && errCap > 0U) {
        snprintf(outErr, errCap, "PUSH DONGLE FW FROM SUITE OR PLACE ON SD");
    }
    return false;
}

void jobUpdateDongleFirmwareHandheld(int) {
    uint8_t prevSlot = 0xFFU, targetSlot = 0xFFU;
    uint32_t bytes = 0UL, elapsedMs = 0UL;
    char err[64]{};
    if (gunkV245RunDongleFwUpdateBlocking(false, false, prevSlot, targetSlot, bytes, elapsedMs, err, sizeof(err))) {
        char okMsg[64];
        snprintf(okMsg, sizeof(okMsg), "DONGLE UPDATED (SLOT %u -> %u, %lus)",
                 static_cast<unsigned>(prevSlot), static_cast<unsigned>(targetSlot),
                 static_cast<unsigned long>((elapsedMs + 500UL) / 1000UL));
        toastMsg(okMsg);
    } else {
        toastMsg(err[0] ? err : "DONGLE FIRMWARE UPDATE FAILED");
    }
}

} // namespace

bool gunkV245RunDongleFwUpdateBlocking(bool dryRunOnly, bool noReboot,
                                       uint8_t& outPrevSlot, uint8_t& outTargetSlot,
                                       uint32_t& outBytes, uint32_t& outElapsedMs,
                                       char* outErr, size_t errCap) {
    outPrevSlot   = 0xFFU;
    outTargetSlot = 0xFFU;
    outBytes      = 0UL;
    outElapsedMs  = 0UL;
    if (outErr && errCap > 0U) outErr[0] = '\0';

    if (!g_dongle.isConnected()) {
        if (outErr && errCap > 0U) snprintf(outErr, errCap, "CONNECT DONGLE VIA USB OR BLUETOOTH");
        return false;
    }
    std::vector<uint8_t> fwBytes;
    if (!loadStagedDongleC6Binary(fwBytes, outErr, errCap)) {
        return false;
    }

    const bool isBle = g_dongle.isBleLinkActive();
    const uint16_t mtu = isBle ? gunkdongBleClientGetMtu() : 0U;

    auto rpcCb = [](uint8_t cmd, const void* pay, uint16_t payLen,
                    uint8_t& outRspCmd, std::vector<uint8_t>& outRsp, uint32_t timeoutMs) -> bool {
        uint8_t rbuf[128]{};
        uint16_t got = 0U;
        if (!g_dongle.rpc(cmd, pay, payLen, GD_RSP_FW_OTA, rbuf, sizeof(rbuf), got, timeoutMs)) {
            return false;
        }
        outRspCmd = GD_RSP_FW_OTA;
        outRsp.assign(rbuf, rbuf + got);
        return true;
    };

    auto sendNoReplyCb = [](uint8_t cmd, const void* pay, uint16_t payLen) -> bool {
        return g_dongle.sendOneWay(cmd, pay, payLen);
    };

    auto progCb = [](int, const char* msg) {
        if (msg && msg[0]) {
            setStatusMsg(msg);
            icm2UiMarkAllDirty();
        }
    };

    uint8_t cFlags = 0U;
    if (noReboot)   cFlags |= GD_OTA_COMMIT_FLG_NO_REBOOT;
    if (dryRunOnly) cFlags |= GD_OTA_COMMIT_FLG_DRY_RUN;

    const uint32_t t0 = millis();
    gunk_vtis::HostFwOtaStats stats{};
    const bool ok = gunk_vtis::runHostDongleFwOtaCobs(
        rpcCb, sendNoReplyCb, isBle, mtu,
        fwBytes.data(), static_cast<uint32_t>(fwBytes.size()),
        cFlags, progCb, stats);
    outElapsedMs  = millis() - t0;
    outPrevSlot   = stats.prev_slot;
    outTargetSlot = stats.target_slot;
    outBytes      = stats.bytes_staged;
    if (!ok && outErr && errCap > 0U) {
        snprintf(outErr, errCap, "%s", stats.error.empty() ? "DONGLE OTA FAILED" : stats.error.c_str());
    }
    return ok;
}

void gunkV245TriggerDongleFwUpdate() {
    runAsyncJob(jobUpdateDongleFirmwareHandheld, 0);
}
