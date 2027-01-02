/*
 * GunkDiag(TM) - Screen-by-Screen Guided Service Wizard Execution Engine
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "wizard_engine.h"

#include "../board_hal.h"
#include "../dtc_decoder.h"
#include "../garage_auto_cache.h"
#include "../gunkdong_usb_host.h"
#include "../sd_compat.h"
#include "../sd_logger.h"
#include "../sec_vault.h"
#include "../backup_store.h"
#include "../gunk_v245_handheld.h"
#include "../powerloss_recovery.h"
#include "../usb_slcan_cli.h"
#include "../wis/wis_mode.h"

#include <ctype.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {

enum WizJobType : uint8_t {
    WJOB_NONE = 0,
    WJOB_AUTOVIN,
    WJOB_STEP2_READ_BACKUP,
    WJOB_STEP4_TRANSACTION,
    WJOB_STEP4_RESTORE_BACKUP,
    WJOB_STEP6_VERIFY_CLEAN,
    WJOB_SPECIAL_SCAN_CLEAR_RESWEEP,
    WJOB_SPECIAL_KEY_LEARN,
    WJOB_SPECIAL_LED_3S_TEST,
    WJOB_SPECIAL_ACTUATOR
};

static const WizardHubDef kHubs[WIZ_HUB_COUNT] = {
    { WIZ_HUB_SCAN_TRIAGE, "Full Scan & Fault Triage",   "ALL BUS",  "SCAN & FAULT TRIAGE"  },
    { WIZ_HUB_ADD_REMOVE,  "Add / Remove Modules",       "MARRY",    "ADD / REMOVE MODULES" },
    { WIZ_HUB_KEYS_START,  "Keys & 6-Link Start Chain",  "6-LINK",   "KEYS & START CHAIN"   },
    { WIZ_HUB_CALIBRATE,   "Calibrations & Resets",      "CAL/RST",  "CALIBRATIONS & RESET" },
    { WIZ_HUB_CODING_CIM,  "Variant Coding & CIM Suite", "$3B/CIM",  "CODING & CIM SUITE"   },
    { WIZ_HUB_ACTUATORS,   "Bidirectional Actuators",    "$AE/$30",  "ACTUATOR TEST DECK"   },
};

static constexpr uint16_t kGateWriteSec =
    WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_VBAT | WIZ_REQ_SEC_VAULT | WIZ_REQ_SD_BACKUP | WIZ_REQ_KEY_CYCLE;
static constexpr uint16_t kGateWriteNoSec =
    WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_VBAT | WIZ_REQ_SD_BACKUP | WIZ_REQ_KEY_CYCLE;
static constexpr uint16_t kGateCal =
    WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_VBAT;
static constexpr uint16_t kGateAtf =
    WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_VBAT | WIZ_REQ_ATF_65_95;

static const WizardRecipeDef kRecipes[WIZ_RCP_COUNT] = {
    // ---- Hub 0: Full-Vehicle Scan & Guided Fault Triage ----
    { WIZ_RCP_SCAN_9440, WIZ_HUB_SCAN_TRIAGE, WIZ_PLAT_9440, 2003, 2014,
      WIZ_REQ_IGN_ON | WIZ_REQ_PARK, 10700, WIZ_UI_SCAN_TRIAGE,
      "ALL", "Full P+I Bus Sweep & Fault Triage", "P+I BUS",
      "Review Active vs Stored DTCs; tap WIS for procedure", "Tap Clear All + Re-Sweep to verify repair",
      2, { "Clear & Re-Sweep All ECUs", "Export Triage Report Only", nullptr, nullptr, nullptr } },

    { WIZ_RCP_SCAN_KLINE, WIZ_HUB_SCAN_TRIAGE, WIZ_PLAT_KLINE_ALL, 1985, 2010,
      WIZ_REQ_IGN_ON | WIZ_REQ_PARK, 10700, WIZ_UI_SCAN_TRIAGE,
      "ALL", "Dual K-Line (K1+K2) & P-Bus Triage", "K1/K2",
      "Review Active vs Stored DTCs; tap WIS for procedure", "Tap Clear All + Re-Sweep to verify repair",
      2, { "Clear & Re-Sweep All ECUs", "Export Triage Report Only", nullptr, nullptr, nullptr } },

    // ---- Hub 1: Add / Remove Modules (9440) ----
    { WIZ_RCP_9440_CIM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "CIM", "CIM Column Integration Module", "0x245",
      "Turn Ignition OFF, install target CIM, turn Ignition ON", "Keep working transponder key in ISM & wheels centered",
      1, { "Add / Marry Replacement CIM", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_ISM_SCL, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "SCL", "ISM & Steering Column Lock (SCL)", "0x245",
      "Install ISM / SCL on column harness and turn Key ON", "Ensure steering column is unlocked and free of bind",
      2, { "Pair & Latch Factory SCL ($AE EC/EE)", "Pair ISM / Column Sync Only ($AE EC)", nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_T8_ECM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "ECM", "Trionic 8 Engine Control (ECM)", "0x7E0",
      "Turn Ignition OFF, plug in replacement T8 ECM, turn Key ON", "Maintain >= 12.0V battery during immobilizer handshake",
      2, { "Add / Marry ECM to Vehicle CIM", "Sync Chassis VIN ($3B 90) Only", nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_TCM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "TCM", "Transmission Control (TCM)", "0x7E1",
      "Place selector in PARK, Ignition ON, Engine OFF", "Confirm replacement TCM harness latch is locked",
      2, { "Add TCM (VIN + CIM Presence)", "Remove TCM From CIM Mask", nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_ICM_EHU_MOST, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2006,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "ICM", "ICM1/2/3 & MOST Audio (EHU)", "0x247",
      "Ensure MOST fiber ring is closed and I-Bus is awake", "Turn Ignition ON (Engine OFF) with radio powered",
      3, { "Add / Marry ICM + EHU", "Unpair / Divorce ICM + EHU", "Sync EHU Audio VIN Only", nullptr, nullptr } },

    { WIZ_RCP_9440_AUDIO_07_14, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2007, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "EHU", "Facelift Head Unit / Nav (EHU)", "0x258",
      "Install replacement Head Unit and turn Ignition ON", "Ensure I-Bus wake signal reaches radio connector",
      2, { "Add / Marry Head Unit ($3B 90)", "Divorce Head Unit For Donor Sale", nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_MIU, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "MIU", "MIU Instrument Cluster", "0x246",
      "Install MIU cluster, turn Ignition ON, Engine OFF", "Note: MIU odometer sync is upward-only per safety rule",
      2, { "Add MIU (VIN + CIM Mask)", "Remove MIU From CIM Mask", nullptr, nullptr, nullptr } },

    { WIZ_RCP_9440_BODY_UEC_REC_BCM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "BODY", "Body Modules (UEC / REC / BCM)", "I-BUS",
      "Install target Body Module, fuse box latched, Key ON", "Keep doors closed and exterior lamps switched OFF",
      4, { "Add UEC Front Elec (0x24F)", "Add REC Rear Elec (0x249)", "Add BCM Body Ctrl (0x242)", "Unpair Selected Body ECU", nullptr } },

    { WIZ_RCP_9440_CABIN_ACC_DDM_PDM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "CABIN", "Cabin & Doors (ACC / DDM / PDM)", "I-BUS",
      "Connect cabin/door harness plug firmly and turn Key ON", "Keep door glass stationary during pairing",
      4, { "Add ACC Climate (0x245)", "Add DDM Driver Door (0x243)", "Add PDM Pass Door (0x248)", "Unpair Cabin/Door Module", nullptr } },

    { WIZ_RCP_9440_CHASSIS_AHL_SPA, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "AHL", "Xenon AHL & Park Assist (SPA)", "P/I-BUS",
      "Park on level ground, Ignition ON, Engine OFF", "Verify bumper/headlamp harness connectors are dry",
      4, { "Add Xenon AHL (0x249 P-Bus)", "Add Park Assist SPA (0x25B)", "Remove AHL Presence", "Remove SPA Presence", nullptr } },

    // ---- Hub 1: Add / Remove Modules (9600 / 9400 K-Line) ----
    { WIZ_RCP_KL_TWICE, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "TWICE", "TWICE Immobilizer & Central Lock", "K2 0x43",
      "Install TWICE under seat, connect K-Line Pin 8, Key ON", "Keep all working transponder keys inside cabin",
      2, { "Add / Marry TWICE + Sync T7", "Unpair / Divorce TWICE", nullptr, nullptr, nullptr } },

    { WIZ_RCP_KL_DICE, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2005,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "DICE", "DICE Dashboard Central Elec", "K2 0x41",
      "Connect DICE above driver footwell, turn Ignition ON", "Switch headlamps and wipers OFF during coding",
      2, { "Add / Commission DICE ($3B)", "Unpair DICE Bus Presence", nullptr, nullptr, nullptr } },

    { WIZ_RCP_KL_MIU, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "MIU", "MIU Instrument Cluster (K-Line)", "K2 0x40",
      "Seat cluster connectors fully and turn Ignition ON", "Confirm I-Bus wake between MIU, SID, and TWICE",
      2, { "Add / Marry MIU Cluster", "Remove MIU Presence", nullptr, nullptr, nullptr } },

    { WIZ_RCP_KL_T7_ECM, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "T7", "Trionic 7 ECM Immobilizer Sync", "K1 0x11",
      "Connect replacement T7 ECM, turn Ignition ON (0 RPM)", "Ensure battery >= 12.0V and TWICE key is recognized",
      2, { "Marry T7 ECM to TWICE Immo", "Write Chassis VIN ($3B 90) Only", nullptr, nullptr, nullptr } },

    { WIZ_RCP_KL_AUDIO_CDC, WIZ_HUB_ADD_REMOVE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2009,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "AUDIO", "Audio Head Unit & CD Changer", "K2 0x50",
      "Power Audio Head Unit ON with Ignition in ON position", "Clears RADIO CODE / CDC LOCKED theft state via VIN marry",
      4, { "Marry Audio Head Unit", "Divorce Audio Head Unit", "Marry CD Changer (CDC)", "Divorce CD Changer (CDC)", nullptr } },

    // ---- Hub 2: Keys, Transponders & Live 6-Link Start Chain ----
    { WIZ_RCP_9440_START_KEYS, WIZ_HUB_KEYS_START, WIZ_PLAT_9440, 2003, 2014,
      WIZ_REQ_PARK | WIZ_REQ_VBAT | WIZ_REQ_SEC_VAULT | WIZ_REQ_SD_BACKUP, 10700, WIZ_UI_START_CHAIN6,
      "CIM", "6-Link Start Chain & Hitag2 Keys", "0x245",
      "Monitor all 6 start-chain links live as you turn key", "Have ALL keys ready in cabin before tapping Learn Key",
      3, { "Add / Re-Learn All Cabin Keys", "Sync Existing CIM Keys to T8 ECM", "Diagnose 6-Link Chain Only", nullptr, nullptr } },

    { WIZ_RCP_KL_START_KEYS, WIZ_HUB_KEYS_START, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      WIZ_REQ_PARK | WIZ_REQ_VBAT | WIZ_REQ_SEC_VAULT | WIZ_REQ_SD_BACKUP, 10700, WIZ_UI_START_CHAIN6,
      "TWICE", "TWICE 6-Link Start & Transponders", "K2 0x43",
      "Watch TWICE transponder + T7 immobilizer release live", "Keep all keys & fobs ready before starting key loop",
      2, { "Learn Transponder Keys & Remotes", "Diagnose Start Chain Only", nullptr, nullptr, nullptr } },

    // ---- Hub 3: Calibrations & Service Resets ----
    { WIZ_RCP_CAL_SAS_ZERO_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2014,
      kGateCal | WIZ_REQ_SEC_VAULT, 10700, WIZ_UI_STANDARD,
      "SAS", "Steering Angle 0.0 deg Zeroing", "0x245",
      "Align front wheels dead straight on level ground", "Hold steering wheel centered at 0.0 deg without torque",
      1, { "Calibrate SAS Center 0.0 deg ($AE 04/05)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_AW55_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2011,
      kGateAtf, 10700, WIZ_UI_STANDARD,
      "TCM", "AW55-50SN 5-Spd Adaptation Reset", "$AE0833",
      "Warm ATF to 65-95 C, place gear in PARK, stop engine", "Turn Ignition ON (0 RPM) to unlock $AE 08 33 reset",
      1, { "Reset AW55 Shift Adaptations ($AE 08 33)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_AF40_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2006, 2014,
      kGateAtf, 10700, WIZ_UI_STANDARD,
      "TCM", "AF40-6 (TF-80SC) Adaptation Reset", "0x7E1",
      "Warm ATF to 65-95 C, selector in PARK, Engine OFF", "Turn Ignition ON (0 RPM) before resetting clutch learns",
      2, { "Reset Shift & Slip Adaptations", "Reset ATF Wear Counter", nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_ACC_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "ACC", "ACC HVAC Stepper Flap Calibration", "0x245",
      "Close cabin vents/doors normally, Key ON, Engine OFF", "Do not touch HVAC buttons during 20s flap travel sweep",
      1, { "Run ACC Stepper End-Stop Sweep", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_AHL_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "AHL", "Xenon AHL Headlamp Level Zeroing", "0x249",
      "Unloaded vehicle on flat level floor, tires at spec PSI", "Switch low-beam headlamps ON with Engine OFF",
      1, { "Calibrate AHL Axle Datum Zero", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_THROTTLE_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "ECM", "Throttle Body Adaptation Reset", "0x7E0",
      "Keep foot completely OFF accelerator pedal!", "Ignition ON, Engine OFF during spring return sweep",
      1, { "Reset Throttle Closed/WOT Learns", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_SID_SRV_9440, WIZ_HUB_CALIBRATE, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "MIU", "Service Interval / Oil Quality Reset", "0x246",
      "Confirm fresh engine oil & filter installed, Key ON", "Resets Time-For-Service counter to 100%",
      1, { "Reset Oil Service Quality to 100%", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_SAS_ZERO_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_9600, 2000, 2010,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "ESP", "ESP Steering Angle 0.0 deg Zero", "K1 0x28",
      "Center front wheels dead straight on level ground", "Release steering wheel at 0.0 deg with Key ON",
      1, { "Zero ESP Steering Sensor ($30)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_AW55_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_9600, 2002, 2010,
      kGateAtf, 10700, WIZ_UI_STANDARD,
      "TCM", "AW55-50SN K-Line Adaptation Reset", "K1 0x18",
      "Warm ATF to 65-95 C, place lever in PARK, Engine OFF", "Turn Key ON (0 RPM) for KWP2000 adaptation clear",
      1, { "Reset AW55 Tap-Up/Down Learns", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_ACC_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_KLINE_ALL, 1994, 2010,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "ACC", "ACC Blend Door Stepper Calibration", "K2 0x29",
      "Turn Ignition ON, Engine OFF, blower on low", "Wait while ACC sweeps all blend/defrost steppers",
      1, { "Run ACC Self-Test & Flap Cal ($30)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_AHL_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_9600, 2002, 2010,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "AHL", "Xenon Headlamp Datum Calibration", "K2 0x2C",
      "Vehicle level and unloaded, headlamps ON, Engine OFF", "Stores front/rear axle sensor reference zero",
      1, { "Zero Xenon Level Datum ($30)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_THROTTLE_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "T7", "Trionic 7 Throttle & Fuel Trim Reset", "K1 0x11",
      "Do NOT touch throttle pedal; verify limp-home latch OFF", "Ignition ON, Engine OFF",
      1, { "Reset T7 Throttle & Fuel Adaptations", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CAL_SID_SRV_KL, WIZ_HUB_CALIBRATE, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "SID", "SID Time-For-Service Interval Reset", "K2 0x42",
      "Ignition ON, Engine OFF after completing scheduled service", "Clears TIME FOR SERVICE reminder on SID",
      1, { "Reset SID Service Counter", nullptr, nullptr, nullptr, nullptr } },

    // ---- Hub 4: Variant Coding ($3B) & 9440 CIM Backup / Non-SCL Suite ----
    { WIZ_RCP_CFG_LED_EXT_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_LED_LAMP_TEST,
      "UEC/REC", "Exterior LED Cold-Check & 3s Test", "0x24F/9",
      "Tap [ 3s LIVE LAMP TEST ] to verify bulbs & 0x380 watch", "Checks AHM 0x25E trailer module automatically",
      3, { "Enable Front + Rear LED Cold-Check Off", "Front UEC LED Only (Keep Rear Stock)", "Restore Stock Halogen Cold-Check", nullptr, nullptr } },

    { WIZ_RCP_CFG_DRL_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "UEC", "Daytime Running Lights (DRL) Mode", "0x24F",
      "Place headlamp switch in OFF/AUTO, Key ON, Engine OFF", "Writes UEC DID $40/$42 DRL market behavior",
      3, { "DRL Disabled (Switch Control Only)", "Nordic Always-On Low Beam DRL", "Switch Position 0 Off / Auto On", nullptr, nullptr } },

    { WIZ_RCP_CFG_COMFORT_LOCK_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "BCM", "Comfort Locking & Alarm Chirp", "0x242",
      "Close all doors & trunk, Ignition ON, Engine OFF", "Configures BCM speed auto-lock & alarm arming confirmation",
      4, { "Auto-Lock ON + Horn/Siren Chirp ON", "Auto-Lock ON + Silent Flash Only", "Auto-Lock OFF + Chirp ON", "Auto-Lock OFF + Silent Flash", nullptr } },

    { WIZ_RCP_CFG_RAIN_SENS_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "UEC", "Rain Sensor & Wiper Mode ($3B)", "0x24F",
      "Place wiper stalk in OFF, windshield dry, Key ON", "Configures optical rain sensor vs timed intermittent",
      3, { "Rain Sensor Enabled (Standard)", "Rain Sensor High Sensitivity", "Timed Intermittent (No Rain Sensor)", nullptr, nullptr } },

    { WIZ_RCP_CFG_EHU_AUX_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2007,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "EHU", "EHU Audio 3.5mm AUX Input Enable", "0x258",
      "Power radio ON with Ignition ON, Engine OFF", "Unlocks AUX source on ICM/SID media button",
      2, { "Enable 3.5mm AUX Audio Input", "Disable AUX Audio Input", nullptr, nullptr, nullptr } },

    { WIZ_RCP_CFG_TIRE_CIRC_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "BCM", "Tire Circumference Speedo Coding", "0x242",
      "Vehicle stationary in PARK, Ignition ON, Engine OFF", "Updates rolling circumference in BCM / ABS speedo",
      4, { "215/55 R16 (1965 mm)", "225/45 R17 (1930 mm)", "225/45 R18 (2010 mm)", "235/45 R17 (1960 mm)", nullptr } },

    { WIZ_RCP_CFG_UNITS_REG_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "ICM", "Units (°C/°F, km/mi) & Market", "0x247",
      "Ignition ON, Engine OFF, display awake", "Programs cluster & display default regional units",
      3, { "US Imperial (MPH / °F / MPG)", "EU Metric (km/h / °C / L/100)", "UK Mixed (MPH / °C / MPG-UK)", nullptr, nullptr } },

    { WIZ_RCP_CFG_ANTIPINCH_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteSec, 10700, WIZ_UI_STANDARD,
      "DOORS", "Per-Door Window Anti-Pinch Toggle", "I-BUS",
      "Keep all door window openings clear, Ignition ON (0 RPM)", "Toggles pinch protection via $27+$3B without door reflashing",
      4, { "Driver DDM Anti-Pinch OFF", "Passenger PDM Anti-Pinch OFF", "Rear RLDM/RRDM Anti-Pinch OFF", "Restore All Doors Anti-Pinch ON", nullptr } },

    { WIZ_RCP_CFG_EXTRA_FACTORY_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "BCM/UEC", "EU Fob Windows & Follow-Home ($3B)", "I-BUS",
      "Doors closed, Ignition ON (0 RPM), 12V HVWU active", "Saves rollback .bak & enables EU Fob Windows / Follow-Home",
      4, { "EU Key-Fob Remote Windows + Sunroof ON", "Key-Out Auto-Unlock All Doors ON", "Follow-Me-Home 60s + Tear-Wipe ON", "Euro Fog-as-DRL Mode ON", nullptr } },

    { WIZ_RCP_CIM_KEY_BACKUP_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_SEC_VAULT | WIZ_REQ_SD_BACKUP, 10700, WIZ_UI_STANDARD,
      "CIM", "CIM Key Profile Backup (/CIM/KEYS)", "9440",
      "Keep working key in ISM at ON (Engine OFF)", "Exports Hitag2 key IDs, remotes & slot counts to SD",
      1, { "Export Verified Key Profiles to /CIM/KEYS/", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CIM_FULL_SNAP_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      WIZ_REQ_IGN_ON | WIZ_REQ_ENG_OFF | WIZ_REQ_PARK | WIZ_REQ_SEC_VAULT | WIZ_REQ_SD_BACKUP, 10700, WIZ_UI_STANDARD,
      "CIM", "CIM Full Backup & Pairing Snapshot", "9440",
      "Ignition ON (0 RPM) so both P-Bus & I-Bus ECUs answer", "Saves 512B CIM NVM + all reachable ECU pairing states",
      1, { "Capture Full Snapshot to /CIM/<VIN>_<TS>/", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_CIM_NON_SCL_9440, WIZ_HUB_CODING_CIM, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_STANDARD,
      "CIM", "Unplugged-SCL Status & Clear SCL Faults", "AUTO ON",
      "Unplugged-SCL is enabled automatically in Gunk Modules -> Gunk CIM",
      "Clears old stored SCL fault codes ($14/$A4) on 03_CIM",
      1, { "Clear Old Stored SCL Fault Codes", nullptr, nullptr, nullptr, nullptr } },

    // ---- Hub 4: Variant Coding ($3B) K-Line (9600 / 9400) ----
    { WIZ_RCP_CFG_DRL_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2009,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "DICE", "Daytime Running Lights (DICE $3B)", "K2 0x41",
      "Headlamp switch OFF, Ignition ON, Engine OFF", "Writes DICE variant coding for fuse/DRL mode",
      3, { "DRL Disabled (Manual Switch)", "Nordic Always-On Low Beam", " Fog / Reduced DRL Mode", nullptr, nullptr } },

    { WIZ_RCP_CFG_COMFORT_LOCK_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "TWICE", "Speed Auto-Lock & Siren Chirp", "K2 0x43",
      "All doors closed, Ignition ON, Engine OFF", "Configures TWICE central locking & alarm chirp",
      3, { "Speed Lock ON + Lock Chirp ON", "Speed Lock ON + Silent Flash", "Speed Lock OFF + Silent Flash", nullptr, nullptr } },

    { WIZ_RCP_CFG_RAIN_SENS_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600, 2002, 2009,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "DICE", "Rain Sensor Wiper Configuration", "K2 0x41",
      "Wiper stalk in OFF position, Ignition ON", "Enables or disables optical rain sensor on DICE",
      2, { "Optical Rain Sensor Enabled", "Standard Intermittent Wiper", nullptr, nullptr, nullptr } },

    { WIZ_RCP_CFG_TIRE_CIRC_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "MIU", "Tire Size Speedometer Calibration", "K2 0x40",
      "Vehicle stationary, Ignition ON, Engine OFF", "Programs rolling tire circumference index",
      3, { "205/55 R16 (1925 mm)", "225/45 R17 (1930 mm)", "215/55 R16 (1965 mm)", nullptr, nullptr } },

    { WIZ_RCP_CFG_UNITS_REG_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "SID", "SID Display Units & Language", "K2 0x42",
      "Ignition ON, SID display awake", "Writes SID regional units (°F/°C, MPG/L100)",
      3, { "US Imperial (MPH / °F)", "EU Metric (km/h / °C)", "UK Mixed (MPH / °C)", nullptr, nullptr } },

    { WIZ_RCP_CFG_FOLLOW_HOME_KL, WIZ_HUB_CODING_CIM, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateWriteNoSec, 10700, WIZ_UI_STANDARD,
      "DICE/ACC", "OG 9-5 Follow-Me-Home & Seat Defaults", "K2 Pin8",
      "Ignition ON (0 RPM), Pin-8 K-Line (KW82 / KWP2000)", "Configures DICE Follow-Me-Home & ACC heated-seat startup",
      4, { "Follow-Me-Home 30s (DICE)", "Follow-Me-Home 60s (DICE)", "Auto Heated-Seat Startup ON (ACC)", "Auto Heated-Seat Startup OFF (ACC)", nullptr } },

    // ---- Hub 5: Bidirectional Actuator Tests ($AE / $30) ----
    { WIZ_RCP_ACT_FANS_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "ECM", "Cooling Fans + Live Coolant °C", "0x7E0",
      "Keep hands clear of radiator fan blades!", "Use [PULSE / LOW / HIGH / OFF] while watching Coolant °C",
      1, { "Radiator Cooling Fan Stage Control", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_FUEL_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "ECM", "Fuel Pump Relay ($AE)", "0x7E0",
      "Engine OFF (0 RPM), fuel lines sealed & safe", "Pulses tank fuel pump relay with live VBAT feedback",
      1, { "Fuel Pump Relay Drive", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_COILS_INJ_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "ECM", "Coils & Fuel Injectors (0 RPM)", "0x7E0",
      "Engine MUST be 0 RPM; avoid flooding cylinders", "Select Cyl 1-4 option on Step 2, then pulse on Step 3",
      4, { "Cylinder 1 Coil/Inj", "Cylinder 2 Coil/Inj", "Cylinder 3 Coil/Inj", "Cylinder 4 Coil/Inj", nullptr } },

    { WIZ_RCP_ACT_SOLENOIDS_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "ECM", "Boost BCV & EVAP Purge Solenoids", "0x7E0",
      "Ignition ON, Engine OFF (listen under hood)", "Cycles turbo wastegate BCV or EVAP purge valve",
      2, { "Turbo Boost Control Valve (BCV)", "EVAP Canister Purge Valve", nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_EXT_LAMPS_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "UEC/REC", "Exterior Lamps + Live 0x380 Status", "0x24F/9",
      "Headlamp switch OFF, Key ON, watch live 0x380 faults", "Drives Low/High beams, Fogs, Brake & Turn lamps",
      4, { "Front Low/High Beams (UEC)", "Front Fog & Turn Lamps (UEC)", "Rear Tail & Brake Lamps (REC)", "Reverse & Rear Fog (REC)", nullptr } },

    { WIZ_RCP_ACT_LOCKS_WIN_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "BCM/DDM", "Central Locks & Power Windows", "0x242/3",
      "Keep window openings clear of hands/objects!", "Actuates door latches and short window jogs",
      3, { "Central Door Lock / Unlock", "Driver Window Jog (DDM)", "Passenger Window Jog (PDM)", nullptr, nullptr } },

    { WIZ_RCP_ACT_HORN_CHIME_9440, WIZ_HUB_ACTUATORS, WIZ_PLAT_9440, 2003, 2014,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "UEC/MIU", "Horn Relay & Cluster Chimes", "0x24F/6",
      "Warn nearby shop personnel before pulsing horn!", "Tests UEC dual-tone horn relay or MIU/ICM chime",
      2, { "Cluster Warning Chime (MIU)", "Dual-Tone Horn chirp (UEC)", nullptr, nullptr, nullptr } },

    // ---- Hub 5: Bidirectional Actuator Tests K-Line ($30) ----
    { WIZ_RCP_ACT_FANS_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_KLINE_ALL, 1994, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "DICE/T7", "Cooling Fans + Live Coolant °C", "K1/K2",
      "Keep hands clear of radiator fan blades!", "Drives Low/High fan relays over KWP2000 $30",
      1, { "Radiator Fan Relay ($30)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_FUEL_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "T7", "Fuel Pump Relay ($30)", "K1 0x11",
      "Engine OFF (0 RPM), Key ON", "Activates Trionic 7 fuel pump output test",
      1, { "Fuel Pump Relay ($30)", nullptr, nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_COILS_INJ_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "T7", "DIC Ignition & Injectors (0 RPM)", "K1 0x11",
      "Engine OFF (0 RPM); listen at Direct Ignition Cassette", "Pulses selected cylinder injector / spark test",
      4, { "Cylinder 1", "Cylinder 2", "Cylinder 3", "Cylinder 4", nullptr } },

    { WIZ_RCP_ACT_SOLENOIDS_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "T7", "APC Boost & EVAP Purge Valves", "K1 0x11",
      "Ignition ON, Engine OFF", "Pulses APC wastegate valve or EVAP purge solenoid",
      2, { "APC Boost Control Valve", "EVAP Purge Solenoid", nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_EXT_LAMPS_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2009,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "DICE", "Exterior Lamps & Turn Signals ($30)", "K2 0x41",
      "Headlamp switch OFF, Key ON", "Drives DICE headlamp, fog, and turn outputs",
      3, { "Headlamps & High Beam", "Front / Rear Fog Lamps", "Turn Signal Flashers", nullptr, nullptr } },

    { WIZ_RCP_ACT_LOCKS_WIN_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "TWICE", "Central Locking & Trunk Release", "K2 0x43",
      "Doors closed, Key ON", "Cycles TWICE lock/deadlock/trunk actuators",
      2, { "Central Lock / Unlock", "Trunk Lid Release Pulse", nullptr, nullptr, nullptr } },

    { WIZ_RCP_ACT_HORN_CHIME_KL, WIZ_HUB_ACTUATORS, WIZ_PLAT_9600 | WIZ_PLAT_9400, 1998, 2010,
      kGateCal, 10700, WIZ_UI_ACTUATOR_DECK,
      "SID/DICE", "SID Speaker Chime & Horn Relay", "K2 0x42",
      "Ignition ON, Engine OFF", "Tests SID acoustic chime or DICE horn output",
      2, { "SID Acoustic Chime ($30)", "Horn Relay Chirp ($30)", nullptr, nullptr, nullptr } },

};

// Persistent vehicle context (shared between Hub/Sub and active PSRAM session)
WizardPlatform    s_ctxPlat      = WIZ_PLAT_9440;
uint16_t          s_ctxYear      = 2006U;
char              s_ctxVin[18]   = "";
bool              s_ctxFromBus   = false;
uint32_t          s_lastProbeMs  = 0U;

struct WizardPsramWorkspace {
    WizardSessionView view;
    volatile bool     abortReq;
    volatile uint8_t  pendingJob;
    volatile uint8_t  pendingArg;
    uint32_t          keyOffStartMs;
    uint32_t          lastLivePollMs;
};

SemaphoreHandle_t     s_wizMux = nullptr;
WizardPsramWorkspace* s_ws     = nullptr;
TaskHandle_t          s_worker = nullptr;
volatile uint8_t      s_muted28BusMask = 0U;

void forceWizardBusTeardown() {
    g_dongle.setLiveDiagRawMode(false);
    (void)g_dongle.configureHwIsotp(0U, 0U, 0U, false, true, 0x00U, false, 2000U);
    (void)g_dongle.configureHwIsotp(1U, 0U, 0U, false, true, 0x00U, false, 2000U);
    wizardRestoreAllMuted28Buses();
    (void)g_dongle.closeKline();
    setFlashSafeOverride(false);
    (void)g_dongle.setDiagLock(false, false);
}

void ensureMux() {
    if (!s_wizMux) s_wizMux = xSemaphoreCreateMutex();
}

bool validVin17(const char* v) {
    if (!v || strlen(v) < 17U) return false;
    if (strcmp(v, "NONE") == 0 || v[0] == '-' || v[0] == '<') return false;
    for (int i = 0; i < 17; ++i) {
        const unsigned char c = static_cast<unsigned char>(v[i]);
        if (!isalnum(c)) return false;
    }
    return true;
}

bool decodePlatformAndYearFromVin(const char* vin, WizardPlatform& outPlat, uint16_t& outYear) {
    if (!validVin17(vin)) return false;
    const uint16_t yr = secDecodeSaabVinYear(vin[9]);
    if (yr < 1985U || yr > 2015U) return false;
    outYear = yr;

    const char line = static_cast<char>(toupper(static_cast<unsigned char>(vin[3])));
    if (line == 'F') {
        outPlat = WIZ_PLAT_9440;
        return true;
    }
    if (line == 'E') {
        outPlat = WIZ_PLAT_9600;
        return true;
    }
    if (line == 'D') {
        outPlat = (yr >= 2004U) ? WIZ_PLAT_9440 : WIZ_PLAT_9400;
        return true;
    }
    if (line == 'C') {
        outPlat = WIZ_PLAT_9000;
        return true;
    }
    outPlat = (yr >= 2003U) ? WIZ_PLAT_9440 : WIZ_PLAT_9600;
    return true;
}

void cbSetSubStep(uint8_t idx, const char* text, uint8_t pct) {
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws) {
            if (idx < 5U && text) {
                strncpy(s_ws->view.txSubLines[idx], text, sizeof(s_ws->view.txSubLines[idx]) - 1U);
                s_ws->view.txSubLines[idx][sizeof(s_ws->view.txSubLines[idx]) - 1U] = '\0';
            }
            s_ws->view.txSubStep = idx;
            s_ws->view.txPct     = (pct > 100U) ? 100U : pct;
        }
        xSemaphoreGive(s_wizMux);
    }
}

void cbSetBanner(const char* text) {
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws && text) {
            strncpy(s_ws->view.statusBanner, text, sizeof(s_ws->view.statusBanner) - 1U);
            s_ws->view.statusBanner[sizeof(s_ws->view.statusBanner) - 1U] = '\0';
        }
        xSemaphoreGive(s_wizMux);
    }
}

void cbRecordNrc(uint8_t sid, uint8_t nrc) {
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws) {
            s_ws->view.lastSid = sid;
            s_ws->view.lastNrc = nrc;
            if (nrc != 0U) {
                snprintf(s_ws->view.nrcDecoded, sizeof(s_ws->view.nrcDecoded),
                         "$7F %02X %02X: %s", sid, nrc, wizardDecodeNrc(nrc));
            } else {
                s_ws->view.nrcDecoded[0] = '\0';
            }
        }
        xSemaphoreGive(s_wizMux);
    }
}

bool cbIsAborted() {
    return (!s_ws) || s_ws->abortReq;
}

const WizardWorkerOps kWorkerOps = {
    cbSetSubStep,
    cbSetBanner,
    cbRecordNrc,
    cbIsAborted
};

bool is9440Recipe(WizardRecipeId id) {
    const WizardRecipeDef& r = wizardGetRecipe(id);
    return (r.platMask == WIZ_PLAT_9440);
}

void taskWizardWorker(void* param) {
    (void)param;
    ensureMux();

    WizJobType job = WJOB_NONE;
    uint8_t    arg = 0U;
    WizardSessionView localView{};

    if (xSemaphoreTake(s_wizMux, portMAX_DELAY) == pdTRUE) {
        if (s_ws) {
            job = static_cast<WizJobType>(s_ws->pendingJob);
            arg = s_ws->pendingArg;
            s_ws->pendingJob      = WJOB_NONE;
            s_ws->view.workerBusy = true;
            localView             = s_ws->view;
        }
        xSemaphoreGive(s_wizMux);
    }

    if (job == WJOB_AUTOVIN) {
        GunkDongLiveState ls{};
        g_dongle.getLiveState(ls);
        if (ls.protoReady) {
            SaabDiag::SaabDiagVM vm(g_dongle);
            const SaabDiag::VehicleEra era = vm.autoDetectVehicle();
            if (era != SaabDiag::VehicleEra::UNKNOWN && validVin17(vm.detectedVin())) {
                WizardPlatform dp = WIZ_PLAT_9440;
                uint16_t       dy = 2006U;
                if (decodePlatformAndYearFromVin(vm.detectedVin(), dp, dy)) {
                    s_ctxPlat    = dp;
                    s_ctxYear    = dy;
                    s_ctxFromBus = true;
                    memcpy(s_ctxVin, vm.detectedVin(), 17U);
                    s_ctxVin[17] = '\0';
                    (void)handheldGarageRecordDetectedVin(s_ctxVin, dp, dy);
                    localView.platform    = dp;
                    localView.modelYear   = dy;
                    localView.busDetected = true;
                    memcpy(localView.vin, s_ctxVin, 18U);
                    snprintf(localView.statusBanner, sizeof(localView.statusBanner),
                             "Auto-Detected %s MY%u (%s)", wizardPlatformLabel(dp), static_cast<unsigned>(dy), s_ctxVin);
                }
            }
        }
    } else if (job == WJOB_STEP2_READ_BACKUP) {
        (void)g_dongle.setDiagLock(true, true);
        const bool ok = is9440Recipe(localView.recipeId)
                            ? wizardExec9440ReadAndBackup(localView.recipeId, localView.selectedOption, localView, kWorkerOps)
                            : wizardExecKlineReadAndBackup(localView.recipeId, localView.selectedOption, localView, kWorkerOps);
        (void)g_dongle.setDiagLock(false, false);
        localView.readDone = true;
        localView.readOk   = ok;
    } else if (job == WJOB_STEP4_TRANSACTION || job == WJOB_STEP4_RESTORE_BACKUP) {
        const bool isRest = (job == WJOB_STEP4_RESTORE_BACKUP);
        const bool isCimPatch = (localView.recipeId == WIZ_RCP_CIM_NON_SCL_9440 ||
                                 localView.recipeId == WIZ_RCP_9440_CIM);
        if (!isRest) {
            powerlossArmWizardOrPatchJob(
                isCimPatch ? JOB_CIM_PATCH : JOB_WIZARD_WRITE,
                GD_BUS_IBUS_SWCAN, 0x245UL, 0x645UL,
                static_cast<uint16_t>(localView.recipeId),
                static_cast<uint8_t>(localView.step),
                localView.totalSteps ? localView.totalSteps : 6U,
                0U, localView.backupPath);
        }
        (void)g_dongle.setDiagLock(true, true);
        setFlashSafeOverride(true);
        vTaskDelay(pdMS_TO_TICKS(30));
        const bool ok = is9440Recipe(localView.recipeId)
                            ? wizardExec9440Transaction(localView.recipeId, localView.selectedOption, isRest, localView, kWorkerOps)
                            : wizardExecKlineTransaction(localView.recipeId, localView.selectedOption, isRest, localView, kWorkerOps);
        forceWizardBusTeardown();
        powerlossDisarmJob();
        localView.txDone = true;
        localView.txOk   = ok;
    } else if (job == WJOB_STEP6_VERIFY_CLEAN) {
        const bool ok = is9440Recipe(localView.recipeId)
                            ? wizardExec9440VerifyAndClean(localView.recipeId, localView.selectedOption, localView, kWorkerOps)
                            : wizardExecKlineVerifyAndClean(localView.recipeId, localView.selectedOption, localView, kWorkerOps);
        forceWizardBusTeardown();
        localView.verifyDone = true;
        localView.verifyOk   = ok;
    } else if (job == WJOB_SPECIAL_SCAN_CLEAR_RESWEEP ||
               job == WJOB_SPECIAL_KEY_LEARN ||
               job == WJOB_SPECIAL_LED_3S_TEST ||
               job == WJOB_SPECIAL_ACTUATOR) {
        const uint8_t code = (job == WJOB_SPECIAL_SCAN_CLEAR_RESWEEP) ? 1U
                           : (job == WJOB_SPECIAL_KEY_LEARN)          ? 2U
                           : (job == WJOB_SPECIAL_LED_3S_TEST)        ? 3U : 4U;
        if (is9440Recipe(localView.recipeId)) {
            (void)wizardExec9440SpecialAction(localView.recipeId, code, arg, localView, kWorkerOps);
        } else {
            (void)wizardExecKlineSpecialAction(localView.recipeId, code, arg, localView, kWorkerOps);
        }
        if (job != WJOB_SPECIAL_ACTUATOR || static_cast<WizardActMode>(arg) == WIZ_ACT_OFF || static_cast<WizardActMode>(arg) == WIZ_ACT_PULSE) {
            forceWizardBusTeardown();
        }
    }
    if (job == WJOB_STEP2_READ_BACKUP || job == WJOB_AUTOVIN) {
        forceWizardBusTeardown();
    }

    if (xSemaphoreTake(s_wizMux, portMAX_DELAY) == pdTRUE) {
        if (s_ws) {
            // Preserve live step & gate fields updated by UI while copying back worker results
            const WizardStepIndex curStep = s_ws->view.step;
            const uint8_t curOpt          = s_ws->view.selectedOption;
            const uint8_t selDtc          = s_ws->view.selectedDtcIdx;
            localView.step                = curStep;
            localView.selectedOption      = curOpt;
            if (selDtc < localView.dtcTotal) localView.selectedDtcIdx = selDtc;
            localView.workerBusy          = false;
            s_ws->view                    = localView;
        }
        s_worker = nullptr;
        xSemaphoreGive(s_wizMux);
    }
    vTaskDelete(nullptr);
}

bool spawnWorkerJob(WizJobType job, uint8_t arg = 0U) {
    ensureMux();
    bool canSpawn = false;
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws && !s_ws->view.workerBusy && s_worker == nullptr) {
            s_ws->pendingJob      = static_cast<uint8_t>(job);
            s_ws->pendingArg      = arg;
            s_ws->abortReq        = false;
            s_ws->view.workerBusy = true;
            canSpawn              = true;
        }
        xSemaphoreGive(s_wizMux);
    }
    if (!canSpawn) return false;

    if (xTaskCreatePinnedToCore(taskWizardWorker, "Task_GunkWizard", 16384, nullptr, 10, &s_worker, 0) != pdPASS) {
        if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_ws) s_ws->view.workerBusy = false;
            s_worker = nullptr;
            xSemaphoreGive(s_wizMux);
        }
        return false;
    }
    return true;
}

void updateLiveGatesLocked(const VehicleStateSnapshot& st) {
    if (!s_ws) return;
    WizardSessionView& v = s_ws->view;
    const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);

    const bool liveBus = st.pbusOk || st.ibusOk || ls.pbusActive || ls.ibusActive || ls.klineActive;
    v.busDetected      = liveBus || s_ctxFromBus;

    const uint16_t effRpm  = (st.rpm > 0U) ? st.rpm : ls.liveRpm;
    const uint16_t effMv   = (st.batteryMv > 0U) ? st.batteryMv : ls.vbatMv;
    const uint16_t effSpd  = (st.speedKph10 > 0U) ? st.speedKph10 : ls.liveSpeedKph10;
    const bool     linkOk  = (ls.usbAttached || ls.bleConnected) && ls.protoReady;
    const bool     carProf = gunkV245HasLoadedCarProfile() || s_ctxFromBus;
    const bool     effIgn  = linkOk && (effMv >= 10500U) &&
                             ((st.ign060Word != 0U) || ls.ignKeyOn || st.pbusOk || ls.pbusActive);

    // Desk / unplugged override permanently disabled so wizards NEVER advance without a live car!
    v.benchSimOverride = false;

    const uint16_t reqMv = (r.minMv >= 10500U) ? r.minMv : 10500U;
    v.gateIgnOk  = linkOk && liveBus && carProf && (!(r.gateMask & WIZ_REQ_IGN_ON) || effIgn);
    v.gateRpmOk  = !(r.gateMask & WIZ_REQ_ENG_OFF)   || (effRpm == 0U);
    v.gateParkOk = !(r.gateMask & WIZ_REQ_PARK)      || (effSpd == 0U);
    v.gateVbatOk = linkOk && (effMv >= reqMv);
    v.gateAtfOk  = !(r.gateMask & WIZ_REQ_ATF_65_95) || (st.atfC >= 65 && st.atfC <= 95);
    v.gateSecOk  = !(r.gateMask & WIZ_REQ_SEC_VAULT) || secVaultEnsureLoaded(nullptr, 0U);

    v.allGatesPass = v.gateIgnOk && v.gateRpmOk && v.gateParkOk && v.gateVbatOk && v.gateAtfOk && v.gateSecOk;
}

} // namespace

int wizardHubCount() {
    return static_cast<int>(WIZ_HUB_COUNT);
}

const WizardHubDef& wizardGetHub(int hubIdx) {
    if (hubIdx < 0 || hubIdx >= static_cast<int>(WIZ_HUB_COUNT)) return kHubs[0];
    return kHubs[hubIdx];
}

const WizardRecipeDef& wizardGetRecipe(WizardRecipeId id) {
    const size_t idx = static_cast<size_t>(id);
    if (idx >= static_cast<size_t>(WIZ_RCP_COUNT)) return kRecipes[0];
    return kRecipes[idx];
}

const char* wizardPlatformLabel(WizardPlatform p) {
    switch (p) {
        case WIZ_PLAT_9440: return "9440 (03-14)";
        case WIZ_PLAT_9600: return "9600 (98-10)";
        case WIZ_PLAT_9400: return "9400 (98-03)";
        case WIZ_PLAT_9000: return "9000 (85-98)";
        default:            return "AUTO / BENCH";
    }
}

void wizardEnsureContext(const VehicleStateSnapshot& st) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);

    const char* candVin = nullptr;
    if ((st.pbusOk || st.ibusOk) && validVin17(st.vin)) {
        candVin = st.vin;
    } else if (validVin17(ls.snoopedVin)) {
        candVin = ls.snoopedVin;
    }

    if (candVin) {
        WizardPlatform dp = WIZ_PLAT_9440;
        uint16_t       dy = 2006U;
        if (decodePlatformAndYearFromVin(candVin, dp, dy)) {
            s_ctxPlat    = dp;
            s_ctxYear    = dy;
            s_ctxFromBus = true;
            memcpy(s_ctxVin, candVin, 17U);
            s_ctxVin[17] = '\0';
            (void)handheldGarageRecordDetectedVin(s_ctxVin, dp, dy);
            return;
        }
    }

    if (!st.pbusOk && !st.ibusOk && !ls.pbusActive && !ls.ibusActive && !ls.klineActive) {
        if (!s_ctxFromBus && s_ctxVin[0] == '\0') {
            HandheldGarageEntry ge{};
            if (handheldGarageLoadLastVehicle(ge)) {
                s_ctxPlat = ge.platform;
                s_ctxYear = ge.modelYear;
                memcpy(s_ctxVin, ge.vin, 17U);
                s_ctxVin[17] = '\0';
                return;
            }
            SecVaultStatus vs{};
            if (secVaultGetCachedStatus(vs) && validVin17(vs.activeVin)) {
                WizardPlatform vp = WIZ_PLAT_9440;
                uint16_t       vy = 2006U;
                if (decodePlatformAndYearFromVin(vs.activeVin, vp, vy)) {
                    s_ctxPlat = vp;
                    s_ctxYear = vy;
                    memcpy(s_ctxVin, vs.activeVin, 17U);
                    s_ctxVin[17] = '\0';
                }
            }
        }
    }
}

bool wizardHasLiveVehicle(const VehicleStateSnapshot& st) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    return st.pbusOk || st.ibusOk || ls.pbusActive || ls.ibusActive || ls.klineActive || s_ctxFromBus;
}

WizardPlatform wizardActivePlatform() { return s_ctxPlat; }
uint16_t       wizardActiveModelYear() { return s_ctxYear; }
const char*    wizardActiveVin() { return s_ctxVin[0] ? s_ctxVin : "BENCH-NO-VIN"; }

void wizardCycleBenchPlatform(int dir) {
    static const WizardPlatform kOrder[4] = { WIZ_PLAT_9440, WIZ_PLAT_9600, WIZ_PLAT_9400, WIZ_PLAT_9000 };
    int cur = 0;
    for (int i = 0; i < 4; ++i) {
        if (kOrder[i] == s_ctxPlat) { cur = i; break; }
    }
    cur = (cur + ((dir >= 0) ? 1 : 3)) % 4;
    s_ctxPlat    = kOrder[cur];
    s_ctxFromBus = false;
    if (s_ctxPlat == WIZ_PLAT_9440 && (s_ctxYear < 2003U || s_ctxYear > 2014U)) s_ctxYear = 2007U;
    if (s_ctxPlat == WIZ_PLAT_9600 && (s_ctxYear < 1998U || s_ctxYear > 2010U)) s_ctxYear = 2006U;
    if (s_ctxPlat == WIZ_PLAT_9400 && (s_ctxYear < 1998U || s_ctxYear > 2003U)) s_ctxYear = 2001U;
    if (s_ctxPlat == WIZ_PLAT_9000 && (s_ctxYear < 1985U || s_ctxYear > 1998U)) s_ctxYear = 1997U;

    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws) {
            s_ws->view.platform  = s_ctxPlat;
            s_ws->view.modelYear = s_ctxYear;
        }
        xSemaphoreGive(s_wizMux);
    }
}

void wizardStepBenchModelYear(int delta) {
    uint16_t minY = 2003U, maxY = 2014U;
    if (s_ctxPlat == WIZ_PLAT_9600)      { minY = 1998U; maxY = 2010U; }
    else if (s_ctxPlat == WIZ_PLAT_9400) { minY = 1998U; maxY = 2003U; }
    else if (s_ctxPlat == WIZ_PLAT_9000) { minY = 1985U; maxY = 1998U; }

    int ny = static_cast<int>(s_ctxYear) + delta;
    if (ny < static_cast<int>(minY)) ny = static_cast<int>(maxY);
    if (ny > static_cast<int>(maxY)) ny = static_cast<int>(minY);
    s_ctxYear    = static_cast<uint16_t>(ny);
    s_ctxFromBus = false;

    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws) s_ws->view.modelYear = s_ctxYear;
        xSemaphoreGive(s_wizMux);
    }
}

int wizardFilterRecipesForHub(WizardHubId hub,
                              const VehicleStateSnapshot& st,
                              WizardRecipeId* outIds,
                              int maxOut) {
    wizardEnsureContext(st);
    int n = 0;
    for (size_t i = 0U; i < static_cast<size_t>(WIZ_RCP_COUNT); ++i) {
        const WizardRecipeDef& r = kRecipes[i];
        if (r.hub != hub) continue;
        if ((r.platMask & static_cast<uint8_t>(s_ctxPlat)) == 0U) continue;
        if (s_ctxYear < r.minYear || s_ctxYear > r.maxYear) continue;
        if (n < maxOut) {
            if (outIds) outIds[n] = r.id;
            n++;
        }
    }
    return n;
}

void wizardTriggerAutoVinProbe() {
    const uint32_t now = millis();
    if ((now - s_lastProbeMs) < 1200UL) return;
    s_lastProbeMs = now;
    (void)spawnWorkerJob(WJOB_AUTOVIN);
}

bool wizardSessionOpen(WizardRecipeId id, const VehicleStateSnapshot& st) {
    wizardSessionClose();
    ensureMux();
    wizardEnsureContext(st);


    WizardPsramWorkspace* mem = static_cast<WizardPsramWorkspace*>(
        heap_caps_calloc(1U, sizeof(WizardPsramWorkspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!mem) {
        mem = static_cast<WizardPsramWorkspace*>(heap_caps_calloc(1U, sizeof(WizardPsramWorkspace), MALLOC_CAP_8BIT));
    }
    if (!mem) return false;

    const WizardRecipeDef& r = wizardGetRecipe(id);
    mem->view.open              = true;
    mem->view.recipeId          = id;
    mem->view.step              = WIZ_STEP_1_PREFLIGHT;
    mem->view.totalSteps        = WIZ_STEP_TOTAL;
    mem->view.platform          = s_ctxPlat;
    mem->view.modelYear         = s_ctxYear;
    mem->view.latchCountdownSec = 15U;
    mem->view.keySlotIndex      = 1U;
    strncpy(mem->view.vin, wizardActiveVin(), sizeof(mem->view.vin) - 1U);
    snprintf(mem->view.statusBanner, sizeof(mem->view.statusBanner),
             "Verify pre-flight gates for %s, then tap NEXT.", r.ecuTag);

    xSemaphoreTake(s_wizMux, portMAX_DELAY);
    s_ws = mem;
    updateLiveGatesLocked(st);
    xSemaphoreGive(s_wizMux);

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.protoReady && !s_ctxFromBus) {
        wizardTriggerAutoVinProbe();
    }
    return true;
}

void wizardNoteMuted28Bus(uint8_t gdBus) {
    if (gdBus < 2U) {
        __atomic_fetch_or(&s_muted28BusMask, static_cast<uint8_t>(1U << gdBus), __ATOMIC_RELAXED);
    }
}

void wizardClearMuted28Bus(uint8_t gdBus) {
    if (gdBus < 2U) {
        __atomic_fetch_and(&s_muted28BusMask, static_cast<uint8_t>(~(1U << gdBus)), __ATOMIC_RELAXED);
    }
}

void wizardRestoreAllMuted28Buses() {
    const uint8_t mask = __atomic_exchange_n(&s_muted28BusMask, 0U, __ATOMIC_ACQ_REL);
    if (mask == 0U || !g_dongle.isConnected()) return;
    const uint8_t tp20[8] = { 0xFEU, 0x01U, 0x20U, 0U, 0U, 0U, 0U, 0U };
    for (uint8_t b = 0U; b < 2U; ++b) {
        if ((mask & (1U << b)) != 0U) {
            (void)g_dongle.sendRawCan(b, 0x101U, tp20, 8U, false);
            vTaskDelay(pdMS_TO_TICKS(12));
            (void)g_dongle.sendRawCan(b, 0x101U, tp20, 8U, false);
        }
    }
}

bool wizardSessionIsBusBusy() {
    return s_worker != nullptr;
}

void wizardSessionClose() {
    ensureMux();
    if (s_ws) {
        s_ws->abortReq = true;
    }
    // Wait up to 3.5s so any active transaction finishes cleanly and releases s_worker
    for (uint16_t w = 0U; w < 235U && s_worker != nullptr; ++w) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }

    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(400)) == pdTRUE) {
        if (s_ws && s_worker == nullptr) {
            // Release any active actuator cleanly before freeing PSRAM
            if (s_ws->view.actMode != WIZ_ACT_OFF) {
                if (is9440Recipe(s_ws->view.recipeId)) {
                    (void)wizardExec9440SpecialAction(s_ws->view.recipeId, 4U, WIZ_ACT_OFF, s_ws->view, kWorkerOps);
                } else {
                    (void)wizardExecKlineSpecialAction(s_ws->view.recipeId, 4U, WIZ_ACT_OFF, s_ws->view, kWorkerOps);
                }
            }
            heap_caps_free(s_ws);
            s_ws = nullptr;
        }
        xSemaphoreGive(s_wizMux);
    }
    forceWizardBusTeardown();
    powerlossDisarmJob();
}

bool wizardSessionIsOpen() {
    return s_ws != nullptr;
}

void wizardCopyView(WizardSessionView& out) {
    memset(&out, 0, sizeof(out));
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws) out = s_ws->view;
        xSemaphoreGive(s_wizMux);
    }
}

void wizardSessionTick(const VehicleStateSnapshot& st, uint32_t nowMs) {
    if (!s_ws) return;
    ensureMux();

    bool doLiveMonitor = false;
    WizardRecipeId rid = WIZ_RCP_SCAN_9440;
    uint8_t opt        = 0U;

    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(25)) == pdTRUE) {
        if (s_ws) {
            updateLiveGatesLocked(st);

            // Step 5: Live 0x060 Key-Cycle / NVRAM Latch Countdown
            if (s_ws->view.step == WIZ_STEP_5_KEY_CYCLE) {
                GunkDongLiveState ls{};
                g_dongle.getLiveState(ls);
                const bool ignOn = (st.ign060Word != 0U) || ls.ignKeyOn || (st.rpm > 0U);
                if (!s_ws->view.sawKeyOff) {
                    if (!ignOn || s_ws->view.benchSimOverride) {
                        s_ws->view.sawKeyOff   = true;
                        s_ws->keyOffStartMs    = nowMs;
                        s_ws->view.latchCountdownSec = 15U;
                        snprintf(s_ws->view.statusBanner, sizeof(s_ws->view.statusBanner),
                                 "Key OFF detected - hold OFF 15s for NVRAM latch...");
                    }
                } else {
                    const uint32_t elSec = (nowMs - s_ws->keyOffStartMs) / 1000UL;
                    s_ws->view.latchCountdownSec = (elSec >= 15UL) ? 0U : static_cast<uint8_t>(15UL - elSec);
                    if (s_ws->view.latchCountdownSec == 0U) {
                        if (ignOn || s_ws->view.benchSimOverride) {
                            s_ws->view.sawKeyBackOn = true;
                            snprintf(s_ws->view.statusBanner, sizeof(s_ws->view.statusBanner),
                                     "NVRAM latched & Key ON reconnected! Tap VERIFY >");
                        } else {
                            snprintf(s_ws->view.statusBanner, sizeof(s_ws->view.statusBanner),
                                     "15s NVRAM latch complete! Turn Ignition Key back to ON.");
                        }
                    }
                }
            }

            if (s_ws->view.step == WIZ_STEP_3_PROMPT && !s_ws->view.workerBusy &&
                (nowMs - s_ws->lastLivePollMs) >= 350UL) {
                s_ws->lastLivePollMs = nowMs;
                doLiveMonitor = true;
                rid = s_ws->view.recipeId;
                opt = s_ws->view.selectedOption;
            }
        }
        xSemaphoreGive(s_wizMux);
    }

    if (doLiveMonitor) {
        WizardSessionView snap{};
        wizardCopyView(snap);
        const bool changed = is9440Recipe(rid)
                                 ? wizardExec9440LiveMonitor(rid, opt, snap)
                                 : wizardExecKlineLiveMonitor(rid, opt, snap);
        if (changed && xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(25)) == pdTRUE) {
            if (s_ws && !s_ws->view.workerBusy && s_ws->view.step == WIZ_STEP_3_PROMPT) {
                memcpy(s_ws->view.links, snap.links, sizeof(snap.links));
                memcpy(s_ws->view.liveMonitorLine1, snap.liveMonitorLine1, sizeof(snap.liveMonitorLine1));
                memcpy(s_ws->view.liveMonitorLine2, snap.liveMonitorLine2, sizeof(snap.liveMonitorLine2));
                memcpy(s_ws->view.actFeedbackLabel1, snap.actFeedbackLabel1, sizeof(snap.actFeedbackLabel1));
                memcpy(s_ws->view.actFeedbackVal1, snap.actFeedbackVal1, sizeof(snap.actFeedbackVal1));
                memcpy(s_ws->view.actFeedbackLabel2, snap.actFeedbackLabel2, sizeof(snap.actFeedbackLabel2));
                memcpy(s_ws->view.actFeedbackVal2, snap.actFeedbackVal2, sizeof(snap.actFeedbackVal2));
                s_ws->view.bulb380FaultMask = snap.bulb380FaultMask;
                s_ws->view.physReady        = snap.physReady;
            }
            xSemaphoreGive(s_wizMux);
        }
    }
}

uint32_t wizardComputeUiHash(const VehicleStateSnapshot& st, uint32_t nowMs) {
    uint32_t h = 2166136261UL;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619UL; };

    WizardSessionView v{};
    wizardCopyView(v);
    mix(v.open ? 1U : 0U);
    mix(v.workerBusy ? (nowMs / 120UL) : 0U);
    mix(static_cast<uint32_t>(v.step));
    mix(static_cast<uint32_t>(v.platform));
    mix(v.modelYear);
    mix(v.selectedOption);
    mix(v.allGatesPass ? 1U : 0U);
    mix(v.benchSimOverride ? 1U : 0U);
    mix(v.readDone ? 1U : 0U);
    mix(v.txPct);
    mix(v.txSubStep);
    mix(v.txDone ? 1U : 0U);
    mix(v.latchCountdownSec);
    mix(v.sawKeyBackOn ? 1U : 0U);
    mix(v.verifyDone ? 1U : 0U);
    mix(v.selectedDtcIdx);
    mix(v.dtcTotal);
    mix(static_cast<uint32_t>(v.actMode));
    mix(v.bulb380FaultMask);
    mix(st.batteryMv / 100U);
    mix(st.rpm / 20U);
    mix(st.ign060Word);
    mix(static_cast<uint32_t>(st.atfC + 100));
    if (v.step == WIZ_STEP_3_PROMPT) mix(nowMs / 350UL);
    return h;
}

void wizardStepNext(const VehicleStateSnapshot& st) {
    if (!s_ws) return;
    ensureMux();

    WizardStepIndex nextStep = WIZ_STEP_1_PREFLIGHT;
    bool triggerJob = false;
    WizJobType job  = WJOB_NONE;

    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws && !s_ws->view.workerBusy) {
            updateLiveGatesLocked(st);
            WizardSessionView& v = s_ws->view;

            switch (v.step) {
                case WIZ_STEP_1_PREFLIGHT:
                    if (v.allGatesPass) {
                        v.step     = WIZ_STEP_2_READ_BAK;
                        v.readDone = false;
                        v.readOk   = false;
                        nextStep   = v.step;
                        triggerJob = true;
                        job        = WJOB_STEP2_READ_BACKUP;
                    } else {
                        snprintf(v.statusBanner, sizeof(v.statusBanner),
                                 "CONNECT TO VEHICLE OBD PORT & TURN KEY ON");
                    }
                    break;

                case WIZ_STEP_2_READ_BAK:
                    if (v.readDone && v.readOk) {
                        v.step   = WIZ_STEP_3_PROMPT;
                        nextStep = v.step;
                        const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);
                        snprintf(v.statusBanner, sizeof(v.statusBanner), "%s", r.physPrompt1);
                    } else if (v.readDone && !v.readOk) {
                        snprintf(v.statusBanner, sizeof(v.statusBanner),
                                 "CONNECT TO VEHICLE OBD PORT & TURN KEY ON");
                    }
                    break;

                case WIZ_STEP_3_PROMPT: {
                    GunkDongLiveState lls{};
                    g_dongle.getLiveState(lls);
                    const uint16_t effRpm = (st.rpm > 0U) ? st.rpm : lls.liveRpm;
                    const uint16_t effSpd = (st.speedKph10 > 0U) ? st.speedKph10 : lls.liveSpeedKph10;
                    const bool isReadOnlyStep4 =
                        (v.recipeId == WIZ_RCP_SCAN_9440 && v.selectedOption != 0U) ||
                        (v.recipeId == WIZ_RCP_SCAN_KLINE && v.selectedOption != 0U) ||
                        (v.recipeId == WIZ_RCP_CIM_KEY_BACKUP_9440) ||
                        (v.recipeId == WIZ_RCP_CIM_FULL_SNAP_9440) ||
                        (v.recipeId == WIZ_RCP_9440_START_KEYS && v.selectedOption >= 2U) ||
                        (v.recipeId == WIZ_RCP_KL_START_KEYS && v.selectedOption >= 1U);
                    if (!isReadOnlyStep4 && (effRpm != 0U || effSpd != 0U)) {
                        snprintf(v.statusBanner, sizeof(v.statusBanner),
                                 "STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
                        break;
                    }
                    char gateReason[64]{};
                    if (!v.allGatesPass || !gunkV245CheckLiveCarUiPreGate(false, gateReason, sizeof(gateReason))) {
                        snprintf(v.statusBanner, sizeof(v.statusBanner), "%s",
                                 gateReason[0] ? gateReason : "CONNECT TO VEHICLE OBD PORT & TURN KEY ON");
                        break;
                    }
                    // Release any live actuator before advancing to transaction/summary
                    v.step    = WIZ_STEP_4_TRANSACT;
                    v.txDone  = false;
                    v.txOk    = false;
                    v.txPct   = 0U;
                    v.lastNrc = 0U;
                    v.nrcDecoded[0] = '\0';
                    memset(v.txSubLines, 0, sizeof(v.txSubLines));
                    nextStep   = v.step;
                    triggerJob = true;
                    job        = WJOB_STEP4_TRANSACTION;
                    break;
                }

                case WIZ_STEP_4_TRANSACT:
                    if (v.txDone && v.txOk) {
                        const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);
                        if ((r.gateMask & WIZ_REQ_KEY_CYCLE) != 0U) {
                            v.step              = WIZ_STEP_5_KEY_CYCLE;
                            v.sawKeyOff         = false;
                            v.sawKeyBackOn      = false;
                            v.latchCountdownSec = 15U;
                            snprintf(v.statusBanner, sizeof(v.statusBanner),
                                     "Turn Ignition Key to OFF to latch NVRAM (15s timer)...");
                        } else {
                            v.step       = WIZ_STEP_6_VERIFY;
                            v.verifyDone = false;
                            triggerJob   = true;
                            job          = WJOB_STEP6_VERIFY_CLEAN;
                        }
                        nextStep = v.step;
                    }
                    break;

                case WIZ_STEP_5_KEY_CYCLE:
                    if (v.latchCountdownSec == 0U || v.benchSimOverride) {
                        v.step       = WIZ_STEP_6_VERIFY;
                        v.verifyDone = false;
                        nextStep     = v.step;
                        triggerJob   = true;
                        job          = WJOB_STEP6_VERIFY_CLEAN;
                    } else if (!v.sawKeyOff) {
                        // Allow technician manual start of 15s timer on K-Line vehicles without 0x060 broadcast
                        v.sawKeyOff         = true;
                        s_ws->keyOffStartMs = millis();
                    }
                    break;

                case WIZ_STEP_6_VERIFY:
                default:
                    break;
            }
        }
        xSemaphoreGive(s_wizMux);
    }

    (void)nextStep;
    if (triggerJob && job != WJOB_NONE) {
        (void)spawnWorkerJob(job);
    }
}

void wizardStepBack() {
    if (!s_ws) return;
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_ws && !s_ws->view.workerBusy) {
            if (s_ws->view.step > WIZ_STEP_1_PREFLIGHT) {
                if (s_ws->view.step == WIZ_STEP_6_VERIFY) {
                    const WizardRecipeDef& r = wizardGetRecipe(s_ws->view.recipeId);
                    s_ws->view.step = ((r.gateMask & WIZ_REQ_KEY_CYCLE) != 0U)
                                          ? WIZ_STEP_5_KEY_CYCLE
                                          : WIZ_STEP_4_TRANSACT;
                } else {
                    s_ws->view.step = static_cast<WizardStepIndex>(static_cast<uint8_t>(s_ws->view.step) - 1U);
                }
            }
        }
        xSemaphoreGive(s_wizMux);
    }
}

void wizardCycleOption(int dir) {
    if (!s_ws) return;
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws && !s_ws->view.workerBusy) {
            const WizardRecipeDef& r = wizardGetRecipe(s_ws->view.recipeId);
            if (r.optionCount > 1U) {
                const int cnt = static_cast<int>(r.optionCount);
                int cur = static_cast<int>(s_ws->view.selectedOption);
                cur = (cur + ((dir >= 0) ? 1 : (cnt - 1))) % cnt;
                s_ws->view.selectedOption = static_cast<uint8_t>(cur);
            }
        }
        xSemaphoreGive(s_wizMux);
    }
}

void wizardToggleBenchOverride() {
    if (!s_ws) return;
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws) {
            s_ws->view.benchSimOverride = false;
            snprintf(s_ws->view.statusBanner, sizeof(s_ws->view.statusBanner),
                     "CONNECT TO VEHICLE OBD PORT & TURN KEY ON");
        }
        xSemaphoreGive(s_wizMux);
    }
}

void wizardActionRetry() {
    if (!s_ws) return;
    WizardSessionView v{};
    wizardCopyView(v);
    if (v.workerBusy) return;
    if (v.step == WIZ_STEP_2_READ_BAK) {
        (void)spawnWorkerJob(WJOB_STEP2_READ_BACKUP);
    } else if (v.step == WIZ_STEP_4_TRANSACT) {
        (void)spawnWorkerJob(WJOB_STEP4_TRANSACTION);
    } else if (v.step == WIZ_STEP_6_VERIFY) {
        (void)spawnWorkerJob(WJOB_STEP6_VERIFY_CLEAN);
    }
}

void wizardActionRestoreBackup() {
    if (!s_ws) return;
    ensureMux();
    bool okToRestore = false;
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws && !s_ws->view.workerBusy && s_ws->view.backupSaved) {
            s_ws->view.step   = WIZ_STEP_4_TRANSACT;
            s_ws->view.txDone = false;
            s_ws->view.txOk   = false;
            s_ws->view.txPct  = 0U;
            memset(s_ws->view.txSubLines, 0, sizeof(s_ws->view.txSubLines));
            okToRestore = true;
        }
        xSemaphoreGive(s_wizMux);
    }
    if (okToRestore) {
        (void)spawnWorkerJob(WJOB_STEP4_RESTORE_BACKUP);
    }
}

void wizardScanSelectDtc(int delta) {
    if (!s_ws) return;
    ensureMux();
    if (xSemaphoreTake(s_wizMux, pdMS_TO_TICKS(40)) == pdTRUE) {
        if (s_ws && s_ws->view.dtcTotal > 0U) {
            const int cnt = static_cast<int>(s_ws->view.dtcTotal);
            int cur = static_cast<int>(s_ws->view.selectedDtcIdx) + delta;
            while (cur < 0) cur += cnt;
            cur %= cnt;
            s_ws->view.selectedDtcIdx = static_cast<uint8_t>(cur);
        }
        xSemaphoreGive(s_wizMux);
    }
}

bool wizardScanGetSelectedWisTarget(char* modelOut, size_t mCap,
                                    char* yearOut, size_t yCap,
                                    char* docOut, size_t dCap) {
    WizardSessionView v{};
    wizardCopyView(v);
    if (!v.open) return false;

    const char* mCode = (v.platform == WIZ_PLAT_9600) ? "9600"
                      : (v.platform == WIZ_PLAT_9400) ? "9400"
                      : (v.platform == WIZ_PLAT_9000) ? "9000" : "9440";
    if (modelOut && mCap) snprintf(modelOut, mCap, "%s", mCode);
    if (yearOut && yCap)  snprintf(yearOut, yCap, "%u", static_cast<unsigned>(v.modelYear ? v.modelYear : 2006U));
    if (docOut && dCap)   docOut[0] = '\0';

    if (v.dtcTotal > 0U && v.selectedDtcIdx < v.dtcTotal) {
        const WizardDtcCard& d = v.dtcs[v.selectedDtcIdx];
        if (d.wisDocId[0] != '\0') {
            if (docOut && dCap) snprintf(docOut, dCap, "%s", d.wisDocId);
            return true;
        }
        if (sdEnsureMounted()) {
            Spi2Guard guard(true);
            if (wisLookupDtcDoc(mCode, d.code, docOut, dCap)) {
                return true;
            }
        }
        if (docOut && dCap) snprintf(docOut, dCap, "%s", d.code);
        return true;
    }
    return true;
}

void wizardScanClearAndResweep() {
    (void)spawnWorkerJob(WJOB_SPECIAL_SCAN_CLEAR_RESWEEP);
}

void wizardKeyLoopLearnCurrent() {
    (void)spawnWorkerJob(WJOB_SPECIAL_KEY_LEARN);
}

void wizardLedRun3sLampTest() {
    (void)spawnWorkerJob(WJOB_SPECIAL_LED_3S_TEST);
}

void wizardActuatorCommand(WizardActMode mode) {
    (void)spawnWorkerJob(WJOB_SPECIAL_ACTUATOR, static_cast<uint8_t>(mode));
}

const char* wizardDecodeNrc(uint8_t nrc) {
    switch (nrc) {
        case 0x00: return "Positive Response";
        case 0x10: return "General Reject";
        case 0x11: return "Service Not Supported";
        case 0x12: return "Sub-Function Not Supported / Invalid Format";
        case 0x21: return "Busy - Repeat Request";
        case 0x22: return "Conditions Not Correct (Check Key ON / 0 RPM)";
        case 0x23: return "Routine Not Complete";
        case 0x31: return "Request Out Of Range / Invalid DID";
        case 0x33: return "Security Access Denied ($27 Required)";
        case 0x35: return "Invalid Security Key";
        case 0x36: return "Exceeded Security Attempts";
        case 0x37: return "Required 10s Time Delay Not Expired";
        case 0x72: return "General Programming Failure";
        case 0x78: return "Response Pending (ECU Busy)";
        case 0x81: return "RPM Too High (Stop Engine)";
        case 0x83: return "Engine Is Running (Key ON Engine OFF Required)";
        case 0xA3: return "CIM Already Programmed / Non-Virgin Guard";
        default:   return "ECU Negative Response";
    }
}

bool wizardSaveRollbackBackup(const char* dirPath,
                              const char* vin,
                              const char* ecuTag,
                              uint8_t did,
                              const uint8_t* data,
                              size_t len,
                              char* outPath,
                              size_t outCap) {
    if (outPath && outCap) outPath[0] = '\0';
    if (!data || len == 0U) return false;

    const time_t nowT = time(nullptr);
    const unsigned long epoch = (nowT >= 1700000000)
                                    ? static_cast<unsigned long>(nowT)
                                    : static_cast<unsigned long>(millis() / 1000UL);
    const char* cleanVin = (vin && validVin17(vin)) ? vin : "BENCHVIN000000000";
    const char* cleanEcu = (ecuTag && ecuTag[0]) ? ecuTag : "ECU";
    char safeEcu[12]{};
    size_t j = 0U;
    for (size_t i = 0U; cleanEcu[i] && j < 10U; ++i) {
        const char c = cleanEcu[i];
        safeEcu[j++] = (isalnum(static_cast<unsigned char>(c))) ? c : '_';
    }
    safeEcu[j] = '\0';

    const char* baseDir = (dirPath && dirPath[0]) ? dirPath : "/SECURITY/BACKUPS";
    char prefPath[96];
    snprintf(prefPath, sizeof(prefPath), "%s/%.17s_%s_%02X_%lu.bak",
             baseDir, cleanVin, safeEcu, static_cast<unsigned>(did), epoch);

    char actualPath[96] = "";
    if (!backupStoreWrite(prefPath, data, len, actualPath, sizeof(actualPath))) {
        return false;
    }

    // Fresh-handle byte-for-byte readback verify (works across both SD_MMC & SPIFFS fallback!)
    uint8_t* verifyBuf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!verifyBuf) verifyBuf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_8BIT));
    if (!verifyBuf) return false;
    size_t gotLen = 0U;
    const bool ok = backupStoreRead(actualPath, verifyBuf, len, gotLen) &&
                    (gotLen == len) && (memcmp(verifyBuf, data, len) == 0);
    heap_caps_free(verifyBuf);
    if (!ok) return false;

    if (outPath && outCap) {
        strncpy(outPath, actualPath, outCap - 1U);
        outPath[outCap - 1U] = '\0';
    }
    return true;
}

bool wizardLoadRollbackBackup(const char* path,
                              uint8_t* outBuf,
                              size_t maxCap,
                              size_t& outLen) {
    return backupStoreRead(path, outBuf, maxCap, outLen);
}
