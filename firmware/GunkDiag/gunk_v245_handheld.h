/*
 * GunkDiag(TM) v2.4.6 - 1-Pass Zero-DTC Gunk Modules, Staged Extra Factory Gunk,
 *                       5-ISK Multi-Car Ignition Key Pairing & SDM 0x250 Airbag
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#include "gunk_mod_option_block.h"

struct GunkV245MenuRowOut {
    char     label[44];
    char     value[28];
    bool     isAction;
    bool     isInfoOnly;
    bool     hasSubmenu;
    bool     isStepper;
    bool     isSwatch;
    uint32_t swatchCol;
};

// Post-flash $20 + 1,500 ms bus settle (RPM == 0) transient U2105..U214F neighbor sweep
void gunkV245SweepPostFlashTransientUCodes(uint32_t settleMs = 1500U);

// State queries for icm2_ui.cpp & flight recorder
bool        gunkV245IsWorkerBusy();
bool        gunkV245IsFlashWriteActive();
const char* gunkV245StatusLine();
void        gunkV245SetBootResetStatus(const char* msg);

// Developer Technical Hex View toggle (Settings -> System & Dongle Info; default OFF)
bool        gunkV245IsTechHexView();
void        gunkV245SetTechHexView(bool enable);
bool        gunkV245ToggleTechHexView();

// Strict Live-Vehicle Connection Gate & Loaded READ CAR Session State
bool        gunkV245HasLoadedCarProfile();
const char* gunkV245LoadedCarVin();
void        gunkV245NotifyCarProfileLoaded(const char* vin17, uint16_t modelYear = 0U, uint8_t platformCode = 0U);
void        gunkV245PollAutoReadCarTick(uint32_t nowMs);
bool        gunkV245CheckLiveCarUiPreGate(bool isFlashOp, char* outReason, size_t reasonCap);
bool        gunkV245RequireLiveVehicleReadyWorker(uint8_t bus, uint16_t txId, uint16_t rxId,
                                                  bool requireIgnOn, bool isFlashOp,
                                                  char* outReason, size_t reasonCap);

// CIM-Native Push-to-Start ([ Start Engine ] Button when Married Key is ON & 0 RPM)
void        gunkV245TriggerStartEngineNow();

// Module Upgrades & Options (SCR_GUNK_MODULES_V25 root 7-module hub + SCR_EXTRA_FACTORY_V25 action sheet)
int         gunkV245BuildModulesRows(GunkV245MenuRowOut* outRows, int maxRows);
bool        gunkV245ActivateModulesRow(int rowIdx, bool& outOpenModuleActionMenu);
const char* gunkV245SelectedModuleHeaderTitle();

// Per-Module Action Menu (SCR_EXTRA_FACTORY_V25) & Staged Settings (SCR_EXTRA_FACTORY_MOD)
int         gunkV245GetActiveExtraSubMod();
void        gunkV245SetActiveExtraSubMod(int modIdx);
const char* gunkV245ExtraSubScreenTitle();
bool        gunkV245HasUnsavedExtraChanges(int modIdx = -1);
bool        gunkV245IsExtraModStepperRow(int rowIdx);
void        gunkV245StepExtraModRow(int rowIdx, int delta);
int         gunkV245BuildExtraHubRows(GunkV245MenuRowOut* outRows, int maxRows);
bool        gunkV245ActivateExtraHubRow(int rowIdx, bool& outOpenSettingsSubmenu);
int         gunkV245BuildExtraModRows(GunkV245MenuRowOut* outRows, int maxRows);
bool        gunkV245ActivateExtraModRow(int rowIdx, bool& outWantApplyConfirmModal);
void        gunkV245FormatExtraApplyConfirm(char* outSubtitle, size_t subCap,
                                            char* outQuestion, size_t qCap,
                                            char* outDetail, size_t detCap);
void        gunkV245ExecuteConfirmedExtraApply();

// Legacy compatibility forwarders
int  gunkV245BuildExtraOptionsRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateExtraOptionsRow(int rowIdx);

// CIM & Keys: 93LC66A Backup & Key Slot Viewer (SCR_CIM_KEY_VIEWER)
int  gunkV245BuildCimKeyViewerRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateCimKeyViewerRow(int rowIdx, bool& outOpenMasterBackupWiz);

// CIM & Keys: 5-ISK Multi-Car Key Sharing & Ignition Key Pairing (SCR_CIM_5ISK_PAIR)
bool gunkV245HasUnsaved5IskChanges();
bool gunkV245IsCim5IskStepperRow(int rowIdx);
int  gunkV245BuildCim5IskRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245StepCim5IskRow(int rowIdx, int delta);
void gunkV245ActivateCim5IskRow(int rowIdx, bool& outWantApply5IskModal, bool& outOpenVirginKeyWiz);
void gunkV245Format5IskConfirm(char* outSubtitle, size_t subCap,
                               char* outQuestion, size_t qCap,
                               char* outDetail, size_t detCap);
void gunkV245ExecuteConfirmed5IskApply();

// CIM & Keys: Unplugged-SCL Status & Clear Old Stored SCL Fault Codes (SCR_CIM_SCL_STATUS)
int  gunkV245BuildCimSclStatusRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateCimSclStatusRow(int rowIdx, bool& outJumpToGunkModules);

// SDM 0x250 Airbag
int  gunkV245BuildSdmAirbagRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateSdmAirbagRow(int rowIdx);

// Standalone Programmer (SCR_OFFLINE_GUNKSPS_V25: Live $1A Gather + Cross-Flash Shield + Stock vs Enhanced BLKX Flash)
int  gunkV245BuildOfflineSpsRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateOfflineSpsRow(int rowIdx);

// SD-Card-Free Onboard Multi-Year .gpack Vault & Dongle Wireless/USB Dual-OTA Updater
struct GunkOnboardGpackDiag {
    bool     loaded;
    uint16_t cal_count;
    uint16_t blob_count;
    uint32_t total_bytes;
    char     source[24]; // "SPIFFS", "INTERNAL_FLASH", "SD_CARD", or "NONE"
};
void gunkV245ReloadOnboardGpack();
bool gunkV245QueryOnboardGpackDiag(GunkOnboardGpackDiag& outDiag, bool verifyPoolSha256 = false);
bool gunkV245SelfTestOnboardGpackPatches(bool& outCimOk, bool& outNonCimOk);
void gunkV245TriggerDongleFwUpdate();
bool gunkV245RunDongleFwUpdateBlocking(bool dryRunOnly, bool noReboot,
                                       uint8_t& outPrevSlot, uint8_t& outTargetSlot,
                                       uint32_t& outBytes, uint32_t& outElapsedMs,
                                       char* outErr, size_t errCap);
