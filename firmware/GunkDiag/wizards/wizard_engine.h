/*
 * GunkDiag(TM) - Screen-by-Screen Guided Service Wizard Execution Engine
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_WIZARDS_WIZARD_ENGINE_H_
#define GUNKDIAG_WIZARDS_WIZARD_ENGINE_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "../build_profile.h"
#include "../shared_state.h"

enum WizardPlatform : uint8_t {
    WIZ_PLAT_UNKNOWN = 0,
    WIZ_PLAT_9440    = (1U << 0), // 2003-2014 9-3 (500k GMLAN P-Bus + 33.3k SW-CAN I-Bus)
    WIZ_PLAT_9600    = (1U << 1), // 1998-2010 9-5 (K1 Pin 7 + K2 Pin 8 + 2006-2010 500k P-Bus)
    WIZ_PLAT_9400    = (1U << 2), // 1998-2003 9-3 / 900NG (K1 Pin 7 + K2 Pin 8)
    WIZ_PLAT_9000    = (1U << 3), // 1985-1998 9000 (ISO 9141-2 / KWP K-Line)
    WIZ_PLAT_KLINE_ALL = (WIZ_PLAT_9600 | WIZ_PLAT_9400 | WIZ_PLAT_9000),
    WIZ_PLAT_ALL       = (WIZ_PLAT_9440 | WIZ_PLAT_9600 | WIZ_PLAT_9400 | WIZ_PLAT_9000)
};

enum WizardHubId : uint8_t {
    WIZ_HUB_SCAN_TRIAGE = 0,
    WIZ_HUB_ADD_REMOVE  = 1,
    WIZ_HUB_KEYS_START  = 2,
    WIZ_HUB_CALIBRATE   = 3,
    WIZ_HUB_CODING_CIM  = 4,
    WIZ_HUB_ACTUATORS   = 5,
    WIZ_HUB_COUNT       = 6
};

enum WizardGateBits : uint16_t {
    WIZ_REQ_NONE      = 0U,
    WIZ_REQ_IGN_ON    = (1U << 0),
    WIZ_REQ_ENG_OFF   = (1U << 1),
    WIZ_REQ_PARK      = (1U << 2),
    WIZ_REQ_VBAT      = (1U << 3),
    WIZ_REQ_ATF_65_95 = (1U << 4),
    WIZ_REQ_SEC_VAULT = (1U << 5),
    WIZ_REQ_SD_BACKUP = (1U << 6),
    WIZ_REQ_KEY_CYCLE = (1U << 7)
};

enum WizardStepIndex : uint8_t {
    WIZ_STEP_1_PREFLIGHT = 0, // Screen 1: Auto-VIN, MY Filtering & Live Pre-Flight Gate
    WIZ_STEP_2_READ_BAK  = 1, // Screen 2: Live ECU Read-Out & Automatic Rollback Backup
    WIZ_STEP_3_PROMPT    = 2, // Screen 3: Interactive Physical Technician Prompts / Live Deck
    WIZ_STEP_4_TRANSACT  = 3, // Screen 4: Protocol Transaction ($10->$27->$28->$3B/$AE/$31->$29)
    WIZ_STEP_5_KEY_CYCLE = 4, // Screen 5: Live 0x060 Key-Cycle / NVRAM Latch Countdown (15s..0s)
    WIZ_STEP_6_VERIFY    = 5, // Screen 6: Read-Back Verify, Transient U21xx Clear & BEFORE->AFTER
    WIZ_STEP_TOTAL       = 6
};

enum WizardRecipeId : uint8_t {
    // Hub 0: Full-Vehicle Scan & Guided Fault Triage
    WIZ_RCP_SCAN_9440 = 0,
    WIZ_RCP_SCAN_KLINE,

    // Hub 1: Add / Remove (Module Commissioning & Unpairing)
    WIZ_RCP_9440_CIM,
    WIZ_RCP_9440_ISM_SCL,
    WIZ_RCP_9440_T8_ECM,
    WIZ_RCP_9440_TCM,
    WIZ_RCP_9440_ICM_EHU_MOST,
    WIZ_RCP_9440_AUDIO_07_14,
    WIZ_RCP_9440_MIU,
    WIZ_RCP_9440_BODY_UEC_REC_BCM,
    WIZ_RCP_9440_CABIN_ACC_DDM_PDM,
    WIZ_RCP_9440_CHASSIS_AHL_SPA,

    WIZ_RCP_KL_TWICE,
    WIZ_RCP_KL_DICE,
    WIZ_RCP_KL_MIU,
    WIZ_RCP_KL_T7_ECM,
    WIZ_RCP_KL_AUDIO_CDC,

    // Hub 2: Keys, Transponders & Live 6-Link Start-Chain
    WIZ_RCP_9440_START_KEYS,
    WIZ_RCP_KL_START_KEYS,

    // Hub 3: Calibrations & Service Resets
    WIZ_RCP_CAL_SAS_ZERO_9440,
    WIZ_RCP_CAL_AW55_9440,
    WIZ_RCP_CAL_AF40_9440,
    WIZ_RCP_CAL_ACC_9440,
    WIZ_RCP_CAL_AHL_9440,
    WIZ_RCP_CAL_THROTTLE_9440,
    WIZ_RCP_CAL_SID_SRV_9440,

    WIZ_RCP_CAL_SAS_ZERO_KL,
    WIZ_RCP_CAL_AW55_KL,
    WIZ_RCP_CAL_ACC_KL,
    WIZ_RCP_CAL_AHL_KL,
    WIZ_RCP_CAL_THROTTLE_KL,
    WIZ_RCP_CAL_SID_SRV_KL,

    // Hub 4: Variant Coding ($3B) & 9440 CIM Backup / Non-SCL Suite
    WIZ_RCP_CFG_LED_EXT_9440,
    WIZ_RCP_CFG_DRL_9440,
    WIZ_RCP_CFG_COMFORT_LOCK_9440,
    WIZ_RCP_CFG_RAIN_SENS_9440,
    WIZ_RCP_CFG_EHU_AUX_9440,
    WIZ_RCP_CFG_TIRE_CIRC_9440,
    WIZ_RCP_CFG_UNITS_REG_9440,
    WIZ_RCP_CFG_ANTIPINCH_9440,
    WIZ_RCP_CFG_EXTRA_FACTORY_9440,
    WIZ_RCP_CIM_KEY_BACKUP_9440,
    WIZ_RCP_CIM_FULL_SNAP_9440,
    WIZ_RCP_CIM_NON_SCL_9440,

    WIZ_RCP_CFG_DRL_KL,
    WIZ_RCP_CFG_COMFORT_LOCK_KL,
    WIZ_RCP_CFG_RAIN_SENS_KL,
    WIZ_RCP_CFG_TIRE_CIRC_KL,
    WIZ_RCP_CFG_UNITS_REG_KL,
    WIZ_RCP_CFG_FOLLOW_HOME_KL,

    // Hub 5: Bidirectional Actuator Tests ($AE / $30)
    WIZ_RCP_ACT_FANS_9440,
    WIZ_RCP_ACT_FUEL_9440,
    WIZ_RCP_ACT_COILS_INJ_9440,
    WIZ_RCP_ACT_SOLENOIDS_9440,
    WIZ_RCP_ACT_EXT_LAMPS_9440,
    WIZ_RCP_ACT_LOCKS_WIN_9440,
    WIZ_RCP_ACT_HORN_CHIME_9440,

    WIZ_RCP_ACT_FANS_KL,
    WIZ_RCP_ACT_FUEL_KL,
    WIZ_RCP_ACT_COILS_INJ_KL,
    WIZ_RCP_ACT_SOLENOIDS_KL,
    WIZ_RCP_ACT_EXT_LAMPS_KL,
    WIZ_RCP_ACT_LOCKS_WIN_KL,
    WIZ_RCP_ACT_HORN_CHIME_KL,


    WIZ_RCP_COUNT
};

enum WizardSpecialUiMode : uint8_t {
    WIZ_UI_STANDARD      = 0,
    WIZ_UI_SCAN_TRIAGE   = 1, // Active vs Stored DTC list + WIS jump + Clear/Re-sweep
    WIZ_UI_START_CHAIN6  = 2, // Live 6-link start-chain matrix + key learn loop
    WIZ_UI_LED_LAMP_TEST = 3, // Exterior LED coding + 3s $AE lamp test & 0x380 watch
    WIZ_UI_ACTUATOR_DECK = 4  // Split-screen [PULSE / LOW / HIGH / OFF] + live feedback PIDs
};

struct WizardHubDef {
    WizardHubId id;
    const char* title;
    const char* badge;
    const char* headerTitle;
};

struct WizardRecipeDef {
    WizardRecipeId      id;
    WizardHubId         hub;
    uint8_t             platMask;
    uint16_t            minYear;
    uint16_t            maxYear;
    uint16_t            gateMask;
    uint16_t            minMv;
    WizardSpecialUiMode uiMode;
    const char*         ecuTag;
    const char*         title;
    const char*         badge;
    const char*         physPrompt1;
    const char*         physPrompt2;
    uint8_t             optionCount;
    const char*         options[5];
};

struct WizardDtcCard {
    char     ecuTag[10];
    char     code[8];
    uint16_t rawCode;
    uint8_t  ftByte;
    uint8_t  statusByte;
    bool     isActive;
    char     desc[60];
    char     wisDocId[24];
};

struct WizardStartLink {
    char label[24];
    char value[22];
    bool ok;
    bool fault;
};

enum WizardActMode : uint8_t {
    WIZ_ACT_OFF   = 0,
    WIZ_ACT_PULSE = 1,
    WIZ_ACT_LOW   = 2,
    WIZ_ACT_HIGH  = 3
};

static constexpr size_t WIZ_MAX_SCAN_DTCS = 40U;

struct WizardSessionView {
    bool                open;
    bool                workerBusy;
    bool                busDetected;
    bool                benchSimOverride;
    WizardPlatform      platform;
    uint16_t            modelYear;
    char                vin[18];

    WizardRecipeId      recipeId;
    WizardStepIndex     step;
    uint8_t             totalSteps;
    uint8_t             selectedOption;

    // Step 1 live interlock states
    bool                gateIgnOk;
    bool                gateRpmOk;
    bool                gateVbatOk;
    bool                gateParkOk;
    bool                gateAtfOk;
    bool                gateSecOk;
    bool                allGatesPass;

    // Step 2 live ECU readout & rollback backup
    bool                readDone;
    bool                readOk;
    bool                backupSaved;
    char                ecuPartNum[20];
    char                ecuSwVer[20];
    char                ecuVin[20];
    char                pairingState[36];
    char                beforeSummary[64];
    char                backupPath[84];
    uint8_t             targetDid;
    uint8_t             beforeLen;
    uint8_t             beforeBytes[32];

    // Step 3 interactive monitor / special modes
    char                liveMonitorLine1[64];
    char                liveMonitorLine2[64];
    bool                physReady;
    uint8_t             keySlotIndex;      // 1..5 in key commissioning loop
    uint8_t             keysLearnedCount;

    // Hub 0 Scan & Triage
    uint8_t             ecusHeard;
    uint8_t             dtcTotal;
    uint8_t             dtcActiveCnt;
    uint8_t             dtcStoredCnt;
    uint8_t             selectedDtcIdx;
    WizardDtcCard       dtcs[WIZ_MAX_SCAN_DTCS];

    // Hub 2 6-Link Start Chain
    WizardStartLink     links[6];

    // Hub 4 LED 3s lamp test & 0x380 watch
    bool                towbarPresent;
    bool                lampTestRunning;
    uint32_t            bulb380FaultMask;

    // Hub 5 Actuator deck
    WizardActMode       actMode;
    char                actFeedbackLabel1[28];
    char                actFeedbackVal1[24];
    char                actFeedbackLabel2[28];
    char                actFeedbackVal2[24];

    // Step 4 protocol transaction progress
    bool                txDone;
    bool                txOk;
    uint8_t             txPct;
    uint8_t             txSubStep; // 0..5
    uint8_t             lastSid;
    uint8_t             lastNrc;
    char                nrcDecoded[64];
    char                txSubLines[5][56];

    // Step 5 0x060 key-cycle latch countdown
    bool                sawKeyOff;
    bool                sawKeyBackOn;
    uint8_t             latchCountdownSec; // 15..0

    // Step 6 read-back verification & BEFORE -> AFTER summary
    bool                verifyDone;
    bool                verifyOk;
    uint8_t             u21ClearedCount;
    char                afterSummary[64];
    char                statusBanner[72];
};

// ---- Hub & Recipe Catalog Queries (MY & Platform Filtered) ------------------
int                     wizardHubCount();
const WizardHubDef&     wizardGetHub(int hubIdx);
const WizardRecipeDef&  wizardGetRecipe(WizardRecipeId id);

// Auto-detect or manually set vehicle context on bench
void                    wizardEnsureContext(const VehicleStateSnapshot& st);
void                    wizardTriggerAutoVinProbe();
bool                    wizardHasLiveVehicle(const VehicleStateSnapshot& st);
WizardPlatform          wizardActivePlatform();
uint16_t                wizardActiveModelYear();
const char*             wizardActiveVin();
const char*             wizardPlatformLabel(WizardPlatform p);
void                    wizardCycleBenchPlatform(int dir);
void                    wizardStepBenchModelYear(int delta);

// Filter recipes for hubIdx matching active vehicle Platform + Model Year
int                     wizardFilterRecipesForHub(WizardHubId hub,
                                                  const VehicleStateSnapshot& st,
                                                  WizardRecipeId* outIds,
                                                  int maxOut);

// ---- PSRAM Session Lifecycle & Stepper Control ------------------------------
bool                    wizardSessionOpen(WizardRecipeId id, const VehicleStateSnapshot& st);
void                    wizardSessionClose();
bool                    wizardSessionIsOpen();
bool                    wizardSessionIsBusBusy();
void                    wizardNoteMuted28Bus(uint8_t gdBus);
void                    wizardClearMuted28Bus(uint8_t gdBus);
void                    wizardRestoreAllMuted28Buses();
void                    wizardCopyView(WizardSessionView& out);
uint32_t                wizardComputeUiHash(const VehicleStateSnapshot& st, uint32_t nowMs);

void                    wizardSessionTick(const VehicleStateSnapshot& st, uint32_t nowMs);
void                    wizardStepNext(const VehicleStateSnapshot& st);
void                    wizardStepBack();
void                    wizardCycleOption(int dir);
void                    wizardToggleBenchOverride();
void                    wizardActionRetry();
void                    wizardActionRestoreBackup();

// Special interactive deck commands (Scan Triage, Key Loop, Lamp Test, Actuators)
void                    wizardScanSelectDtc(int delta);
bool                    wizardScanGetSelectedWisTarget(char* modelOut, size_t mCap,
                                                       char* yearOut, size_t yCap,
                                                       char* docOut, size_t dCap);
void                    wizardScanClearAndResweep();
void                    wizardKeyLoopLearnCurrent();
void                    wizardLedRun3sLampTest();
void                    wizardActuatorCommand(WizardActMode mode);

// Shared plain-English NRC decoder & SD rollback backup helpers (used by 9440 & K-Line recipes)
const char*             wizardDecodeNrc(uint8_t nrc);
bool                    wizardSaveRollbackBackup(const char* dirPath,
                                                 const char* vin,
                                                 const char* ecuTag,
                                                 uint8_t did,
                                                 const uint8_t* data,
                                                 size_t len,
                                                 char* outPath,
                                                 size_t outCap);
bool                    wizardLoadRollbackBackup(const char* path,
                                                 uint8_t* outBuf,
                                                 size_t maxCap,
                                                 size_t& outLen);

// ---- Platform Recipe Executors (implemented in wizard_recipes_9440.cpp & wizard_recipes_kline.cpp) ----
struct WizardWorkerOps {
    void (*setSubStep)(uint8_t idx, const char* text, uint8_t pct);
    void (*setBanner)(const char* text);
    void (*recordNrc)(uint8_t sid, uint8_t nrc);
    bool (*isAborted)();
};

bool wizardExec9440ReadAndBackup(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExec9440LiveMonitor(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView);
bool wizardExec9440Transaction(WizardRecipeId id, uint8_t optIdx, bool isRestore, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExec9440VerifyAndClean(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExec9440SpecialAction(WizardRecipeId id, uint8_t actionCode, uint8_t arg, WizardSessionView& ioView, const WizardWorkerOps& ops);

bool wizardExecKlineReadAndBackup(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExecKlineLiveMonitor(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView);
bool wizardExecKlineTransaction(WizardRecipeId id, uint8_t optIdx, bool isRestore, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExecKlineVerifyAndClean(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView, const WizardWorkerOps& ops);
bool wizardExecKlineSpecialAction(WizardRecipeId id, uint8_t actionCode, uint8_t arg, WizardSessionView& ioView, const WizardWorkerOps& ops);

#endif // GUNKDIAG_WIZARDS_WIZARD_ENGINE_H_
