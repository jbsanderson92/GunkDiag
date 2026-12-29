// =============================================================================
// saab_diag_engine.h - Native Saab Tech 2 Engine (SaabDiagVM + /saab_diag/ Shards)
// -----------------------------------------------------------------------------
// Bridges SaabDiag::SaabDiagVM (GMLAN ISO-TP + KWP2000 stub) over the 1 Mbps
// COBS UART link to c6_pbus_hpd (500 kbps P-Bus) and c6_ibus_rtc (33.333 kbps
// SW-CAN I-Bus + Melexis TH8056 12V HVWU), loads /saab_diag/manifest.json and
// on-demand /saab_diag/modules/<id>.json shards in PSRAM, and runs all blocking
// diagnostic transactions on a background worker task so the 60 FPS StripCanvas
// UI never stalls.
// =============================================================================
#ifndef S3_MASTER_SAAB_DIAG_ENGINE_H
#define S3_MASTER_SAAB_DIAG_ENGINE_H

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#include "../psram_ring.h"     // CanLogRecord + shared_protocol.h
#include "../shared_state.h"
#include "../cim_12842079_cal_patch.h"
#include "../cim_nvm_93lc66.h"
#include "SaabDiagVM.h"
#include "cim_reman_config.h"

class IcmRouter;

static constexpr size_t SAAB_DIAG_MAX_MODULES  = 56U;
static constexpr size_t SAAB_DIAG_MAX_DTCS     = 48U;
static constexpr size_t SAAB_DIAG_MAX_PIDS     = 36U;
static constexpr size_t SAAB_DIAG_MAX_ACTS     = 24U;
static constexpr size_t SAAB_DIAG_MAX_CFGS     = 72U;
static constexpr size_t SAAB_DIAG_MAX_CFG_OPTS = 60U;
static constexpr size_t SAAB_DIAG_MAX_EEP_FILES = 24U;
static constexpr size_t SAAB_DIAG_MAX_VIN_SYNC  = 24U;

enum SaabDiagKeyWizStage : uint8_t {
    SD_KWIZ_IDLE = 0,
    SD_KWIZ_WAIT_KEY_ON,
    SD_KWIZ_WAIT_REMOTE,
    SD_KWIZ_DONE,
    SD_KWIZ_ERROR
};

enum SaabDiagAddCimChainStage : uint8_t {
    SD_CIM_CHAIN_NONE = 0,
    SD_CIM_CHAIN_PROMPT_SAS,
    SD_CIM_CHAIN_PROMPT_SCL,
    SD_CIM_CHAIN_DONE
};

enum SaabDiagCimFwWizStage : uint8_t {
    SD_CIM_FW_STEP1_CONNECT  = 1,
    SD_CIM_FW_STEP2_DOWNLOAD = 2,
    SD_CIM_FW_STEP3_PATCH    = 3,
    SD_CIM_FW_STEP4_FLASH    = 4,
    SD_CIM_FW_DONE           = 5,
    SD_CIM_FW_ERROR          = 6
};

struct SaabDiagCimFwWizardView {
    SaabDiagCimFwWizStage stage;
    bool                  running;
    bool                  usbWiredOk;
    bool                  compatOk;
    bool                  psramAllocated;
    bool                  bankCrcsOk;
    bool                  targetApplyMod;
    uint8_t               detectedState;   // cim_fw_patch_state_t
    uint8_t               percent;         // 0..100
    uint16_t              winDone;
    uint16_t              winTotal;
    uint16_t              winRetries;
    uint32_t              bytesDone;
    uint32_t              bytesTotal;
    uint16_t              storedBankCrcs[3];
    uint16_t              calcBankCrcs[3];
    uint32_t              appCrc32;
    uint16_t              vbatMv;
    char                  endModelPn[20];
    char                  swCalPn[20];
    char                  vin[18];
    char                  headline[64];
    char                  detail[72];
};

enum SaabDiagCimSvcWizKind : uint8_t {
    SD_CIM_SVC_SAS_CAL       = 1,
    SD_CIM_SVC_PAIR_ECM      = 2,
    SD_CIM_SVC_MARRY_CIM     = 3,
    SD_CIM_SVC_DIVORCE_CIM   = 4,
    SD_CIM_SVC_PAIR_SCL      = 5,
    SD_CIM_SVC_WRITE_MASKS   = 6,
    SD_CIM_SVC_SYNC_VINS     = 7,
    SD_CIM_SVC_SYNC_KEYS_T8  = 8,
    SD_CIM_SVC_ERASE_KEYS    = 9,
    SD_CIM_SVC_VERIFY_PIN    = 10,
    SD_CIM_SVC_WRITE_PIN_EEP = 11
};

enum SaabDiagCimNvmFieldId : uint8_t {
    SD_CIM_NVM_PIN_B0       = 0,
    SD_CIM_NVM_PIN_B1       = 1,
    SD_CIM_NVM_PIN_B2       = 2,
    SD_CIM_NVM_PIN_B3       = 3,
    SD_CIM_NVM_SCL_ENABLE   = 4,
    SD_CIM_NVM_HEAL_MIRRORS = 5,
    SD_CIM_NVM_VIRGIN_RESET = 6,
    SD_CIM_NVM_KEEP_VIN     = 7,
    SD_CIM_NVM_KEEP_SCL     = 8,
    SD_CIM_NVM_MASK_BIT_BASE= 16 // 16..39 -> 24 bus module bits across 4A/4B/4C
};

struct SaabDiagCimPageWizView {
    // Shared Page 1 Pre-Flight Gate
    bool     pfRunning;
    bool     pfDone;
    bool     pfAllPass;
    bool     pfWithAutoEep;
    uint8_t  pfStepState[4];   // 0=IDLE, 1=RUNNING, 2=PASS, 3=FAIL
    char     pfStepLabel[4][34];
    char     pfStepDetail[4][64];
    char     pfVin[18];
    char     pfPartNum[20];
    uint16_t pfVbatMv;
    bool     pfIsBle;

    // Shared Console & Progress State
    bool     opRunning;
    bool     opWriteActive;    // true ONLY while CAN flash or EEPROM write is actively transmitting
    bool     opDone;
    bool     opSuccess;
    bool     fastPathMatched;
    uint8_t  opPercent;
    bool     opIndeterminate;
    uint8_t  logCount;
    char     logLines[8][72];
    char     lastBackupPath[96];
    bool     lastBackupWasDup;

    // Live EEPROM Staged Adjustment Fields (Row 2 Page 3)
    bool     nvmEditReady;
    bool     nvmEditDirty;
    uint8_t  nvmEditPin4[4];
    uint8_t  nvmEdit4A;
    uint8_t  nvmEdit4B;
    uint8_t  nvmEdit4C;
    bool     nvmEditSclEn;
    bool     nvmEditHealCrc;
    bool     nvmEditVirginReset;
    bool     nvmEditKeepVin;
    bool     nvmEditKeepScl;
};

struct SaabDiagVinSyncTargetInfo {
    char              code[8];
    char              name[28];
    char              moduleId[28];
    SaabDiag::BusType bus;
    uint16_t          reqId;
    uint16_t          respId;
};

struct SaabDiag93Lc66BlockView {
    uint8_t  blockId;
    uint8_t  len;
    uint16_t ramAddr;
    uint16_t ee1;
    uint16_t ee2;
    bool     dualCopy;
    bool     crc1Ok;
    bool     crc2Ok;
    bool     clearedOnVirgin;
    uint16_t storedCrc1;
    uint16_t calcCrc1;
    uint16_t storedCrc2;
    uint16_t calcCrc2;
    char     label[24];
};

struct SaabDiagSecurityView {
    // Live interlock snapshot
    bool     interlockOk;
    bool     keyOn;
    uint16_t rpm;
    uint16_t speedKph10;
    uint16_t batteryMv;
    char     interlockMsg[48];

    // Workflow 1: Body / Audio / Cluster Marriage & VIN Sync ($1A/$3B 4A..4C, $3B 90)
    bool     masksValid;
    uint8_t  mask4A;
    uint8_t  mask4B;
    uint8_t  mask4C;
    uint8_t  edit4A;
    uint8_t  edit4B;
    uint8_t  edit4C;
    uint8_t  liveTargetOnline[SAAB_DIAG_MAX_VIN_SYNC];
    uint8_t  liveTargetVinState[SAAB_DIAG_MAX_VIN_SYNC]; // 0=unknown, 1=match, 2=mismatch, 3=err
    bool     miuOdoValid;
    uint32_t miuOdoKm;
    char     chassisVin[18];
    char     lastVinSyncSummary[64];

    // Workflow 2: Immobilizer Marriage (Add ECM / Virgin CIM + T8 Key Rescue)
    bool                     immoProbed;
    char                     cimVin[18];
    char                     ecmVin[18];
    uint8_t                  cimKeyCount;
    bool                     cimIsVirgin;
    bool                     addEcmOilReminder;
    SaabDiagAddCimChainStage addCimChainStage;
    char                     immoStepLog[4][56];

    // Workflow 3: Guided Hitag2 (PCF7946) Key & Remote Wizard ($1A 44/45, $3B 60/42/67/61, $AE 03)
    bool                 keysValid;
    uint8_t              keyCount;
    uint8_t              keyIds[5][4];
    uint8_t              remoteSlots[5][4];
    uint8_t              pinBytes[4];
    bool                 pinFromSas;
    bool                 pinAuthed;
    SaabDiagKeyWizStage  keyStage;
    uint8_t              currentKeySlot;
    uint8_t              lastNrc;
    char                 keyPrompt[72];

    // Workflow 4: Offline 93LC66 (512-byte) CIM EEPROM Inspector & Provisioner
    uint8_t                  eepFileCount;
    char                     eepFiles[SAAB_DIAG_MAX_EEP_FILES][40];
    bool                     eepLoaded;
    bool                     eepWordSwapped;
    bool                     eepXorMasked;
    uint8_t                  eepValidCrcs24;
    uint8_t                  eepPin4[4];
    char                     loadedEepName[40];
    char                     eepVin[18];
    uint8_t                  eepKeyCount;
    uint8_t                  eepKeyIds[5][4];
    uint8_t                  eepCrcOkCount;
    SaabDiag93Lc66BlockView  blocks[16];
    char                     lastVirginSavedPath[56];

    // Public Mode: In-Vehicle Live 93LC66A PSRAM Session & Internal-NVS Rollback
    bool                     inCarKeyAuthed04E5;
    bool                     inCarBackupVerified;
    bool                     nvsSnapshotValid;
    uint16_t                 nvmLastChangedBytes;
    char                     inCarBackupPath[56];
    char                     inCarReleaseStatus[64];

    // Option 3: 4-Step In-PSRAM Guided Firmware Wizard (Zero SD Card Files)
    SaabDiagCimFwWizardView  fwWiz;

    // Unified Page-by-Page Tech 2 CIM Adjustments Wizard View
    SaabDiagCimPageWizView   pageWiz;

};

// Era filter values: 0..5 match SaabDiag::VehicleEra; 6 = ALL ERAS
static constexpr uint8_t SAAB_DIAG_ERA_ALL     = 6U;
static constexpr uint8_t SAAB_DIAG_ERA_COUNT   = 7U;

struct SaabDiagModuleSummary {
    char                   moduleId[36];
    char                   code[12];
    char                   name[44];
    char                   shardFile[56];
    SaabDiag::BusType      bus;
    SaabDiag::ProtocolType proto;
    uint8_t                eraMask;    // bit (1 << uint8_t(VehicleEra))
    uint16_t               reqId;
    uint16_t               respId;
    uint16_t               uudtId;
    uint16_t               wakeupId;
    bool                   presentOnCar;
    uint8_t                cntPids;
    uint8_t                cntActs;
    uint8_t                cntCfg3B;
    uint8_t                cntProcs;
};

struct SaabDiagDtcView {
    char     code[8];
    uint16_t rawCode;
    uint8_t  symptomByte;
    uint8_t  statusByte;
    char     stateStr[16];
    char     symptomStr[48];
    char     desc[64];
};

struct SaabDiagPidView {
    char    name[44];
    uint8_t service;
    uint16_t didOrPid;
    char    unit[16];
    bool    hasValue;
    bool    ok;
    char    formatted[64];
};

struct SaabDiagActuatorView {
    char     name[48];
    uint8_t  service;
    uint8_t  cpid;
    char     activateHex[16];
    char     releaseHex[16];
    uint16_t keepAliveMs;
};

struct SaabDiagCfgItemView {
    char    name[48];
    uint8_t did;
    uint8_t didLen;
    uint8_t byteIdx;
    uint8_t bitmask;
    bool    verified;
    bool    readOnlyPreview;
    bool    requiresSec27;
    uint8_t optionCount;
};

struct SaabDiagCfgOptionView {
    char    key[36];
    char    hexStr[8];
    uint8_t maskedVal;
};

struct SaabDiagCfgEditView {
    int                       cfgIdx;
    bool                      readValid;
    bool                      readOk;
    uint8_t                   did;
    uint8_t                   byteIdx;
    uint8_t                   bitmask;
    bool                      verified;
    bool                      readOnlyPreview;
    uint8_t                   rawLen;
    uint8_t                   rawBytes[32];
    uint8_t                   currentMasked;
    char                      currentLabel[64];
    uint8_t                   optionCount;
    int                       matchedOptIdx;
    SaabDiagCfgOptionView     options[SAAB_DIAG_MAX_CFG_OPTS];
    bool                      hasWriteResult;
    SaabDiag::ConfigWriteResult writeResult;
};

struct SaabDiagIdentView {
    bool identRead;
    bool anyOk;
    char vin90[20];
    char systemName97[24];
    char hwPnC1[20];
    char swEndPnCB[20];
    char swPnC2[20];
    char basePnCC[20];
    char alphaCode[16];
    char progDate99[16];
    char shopSerial98[24];
    char ecuAddrB0[12];
    char diagState9A[16];
};

struct SaabDiagActiveModuleView {
    bool                   loaded;
    bool                   commOk;
    char                   moduleId[36];
    char                   code[12];
    char                   name[44];
    SaabDiag::BusType      bus;
    SaabDiag::ProtocolType proto;
    uint32_t               baudRate;
    uint16_t               reqId;
    uint16_t               respId;
    uint16_t               uudtId;
    uint16_t               wakeupId;
    uint16_t               keepAliveMs;
    uint8_t                dtcStatusMask;

    SaabDiagIdentView      ident;

    uint8_t                pidCount;
    SaabDiagPidView        pids[SAAB_DIAG_MAX_PIDS];

    uint8_t                actCount;
    int8_t                 activeActIdx;   // -1 when idle, >=0 while $AE active + $3E running
    SaabDiagActuatorView   acts[SAAB_DIAG_MAX_ACTS];

    uint8_t                cfgCount;
    SaabDiagCfgItemView    cfgs[SAAB_DIAG_MAX_CFGS];

    bool                   dtcScanned;
    uint8_t                dtcCount;
    SaabDiagDtcView        dtcs[SAAB_DIAG_MAX_DTCS];

    SaabDiagCfgEditView    cfgEdit;
};

struct SaabDiagStatusView {
    bool                   manifestLoaded;
    bool                   manifestErr;
    bool                   sdMounted;
    bool                   shardErr;
    bool                   busy;
    bool                   keepAliveActive;
    bool                   vehicleDetected;
    bool                   presenceChecked;
    int16_t                lastOpenModIdx;
    uint32_t               stateSeq;
    char                   statusText[64];
    char                   missingPath[64];
    char                   detectedVin[18];
    uint16_t               detectedYear;
    SaabDiag::VehicleEra   detectedEra;
    uint8_t                selectedEraFilter;   // Locked to detectedEra (0xFF when no vehicle detected)
    uint8_t                totalModules;
    uint8_t                presentModules;
};

// ---- Core 0 UART / CAN hooks (mirrors flasher_transport.h) ------------------
bool saabDiagBusSessionActive();
bool saabDiagBusStreamWanted(uint8_t busId);
void saabDiagOnCanRecord(const CanLogRecord& rec);
void saabDiagOnBroadcastVin(const char* vin17);
void saabDiagOnCanTxAck(const IcmCanTxAckPayload& ack);
void saabDiagOnBitrateReply(const uint8_t* payload, uint8_t len);
void saabDiagServiceUart(IcmRouter& router);

// ---- UI Session & Command API (called from Core 1 UI task) ------------------
bool saabDiagEnterSession(const char* hintVin, bool autoScanModules = true);
void saabDiagExitSession();
void saabDiagExitSessionAndFreePsram();
void saabDiagRequestLoadManifest(const char* hintVin);
void saabDiagSetEraFilter(uint8_t eraFilter);
void saabDiagRequestAutoDetectVin();
void saabDiagRequestOpenModule(int manifestModIdx);
void saabDiagRequestCloseModule();
void saabDiagRequestReadIdent();
void saabDiagRequestReadDtcs();
void saabDiagRequestClearDtcs();
void saabDiagRequestPollPids(uint8_t startIdx, uint8_t count);
void saabDiagRequestActuator(uint8_t actIdx, bool activate);
void saabDiagRequestReleaseActuator();
void saabDiagRequestReadCfg3B(uint8_t cfgIdx);
void saabDiagRequestWriteCfg3B(uint8_t cfgIdx, uint8_t optIdx, bool forcePreview);

// ---- Security / Marriage / Keys / 93LC66 Wizard API (non-blocking) --------
void   saabDiagCopySecurityView(SaabDiagSecurityView& out);
size_t saabDiagVinSyncTargetCount();
bool   saabDiagGetVinSyncTarget(size_t idx, SaabDiagVinSyncTargetInfo& out);
const char* saabDiagEcuMaskBitLabel(uint8_t didOffset, uint8_t bit);

// Workflow 1: Module Marriage & VIN Sync
bool saabDiagRequestReadMarriageMasks();
bool saabDiagRequestWriteMarriageMasks(uint8_t m4A, uint8_t m4B, uint8_t m4C);
bool saabDiagRequestSyncModuleVin(uint8_t targetIdx);
bool saabDiagRequestSyncSelectedVins(uint32_t targetMask);
bool saabDiagRequestSyncMiuOdometer(uint32_t newKm);

// Workflow 2: Immobilizer Marriage (ECM <-> CIM) + SCL / SAS
bool saabDiagRequestImmoProbe();
bool saabDiagRequestMarryEcmToCim();
bool saabDiagRequestMarryVirginCimFromEcm(bool writeEditedMasks, uint8_t m4A, uint8_t m4B, uint8_t m4C);
bool saabDiagRequestCimSclPair(bool enableLatch);
bool saabDiagRequestCimSasZeroCal();
void saabDiagAdvanceAddCimChain(SaabDiagAddCimChainStage nextStage);

// Workflow 3: Hitag2 (PCF7946) Key & Remote Wizard
bool saabDiagRequestReadKeysAndRemotes();
bool saabDiagRequestAuthCimPin(const uint8_t pin4[4]);
bool saabDiagRequestEraseCimKeys();
bool saabDiagRequestKeyWizStart(bool usePin, const uint8_t pin4[4]);
bool saabDiagRequestKeyWizProgramCurrent();
bool saabDiagRequestKeyWizNextKey();
bool saabDiagRequestKeyWizFinish();
bool saabDiagRequestSyncKeysToT8();

// Workflow 4: CIM Live 93LC66A PSRAM Applets & Internal-NVS 544B Rollback
bool saabDiagRequestScanCimEepromDir();
bool saabDiagRequestLoadCimEepromFile(uint8_t fileIdx);
bool saabDiagRequestDumpCimShadow23();
bool saabDiagRequestSaveVirginCimEeprom();
bool saabDiagRequestProvisionSdCimEeprom(bool keepVin, bool keepScl);
bool saabDiagRequestInCarCimBackup23();
bool saabDiagRequestInCarCimRelease(bool keepScl);
bool saabDiagRequestCimAppletReadNvm();
bool saabDiagRequestCimAppletHealNvm();
bool saabDiagRequestCimAppletRollbackNvs();
bool saabDiagRequestCimAppletWritePin(const uint8_t pin4[4]);

// Option 3: 4-Step In-PSRAM Guided CIM Firmware Wizard (Zero SD Card Files)
bool saabDiagCimFwWizardReset(bool freePsram = true);
bool saabDiagRequestCimFwWizStep1Connect();
bool saabDiagRequestCimFwWizStep2Download();
bool saabDiagRequestCimFwWizStep3Patch(bool applyMod);
bool saabDiagRequestCimFwWizStep4Flash();

// Unified Page-by-Page Tech 2 CIM Wizards API
void saabDiagCimPageWizClearOpLog();
bool saabDiagCimIsWriteTransmitting();
bool saabDiagGetLiveSteeringAngleDeg(float& outDeg);
bool saabDiagRequestCimWizPreflight(bool withAutoEepromBackup);
bool saabDiagRequestCimMasterBackup();
bool saabDiagRequestCimFwWizStep2Smart(bool forceFullRead);
bool saabDiagRequestCimLiveEepromRead();
void saabDiagStageCimNvmAdjustment(uint8_t fieldId, int deltaOrVal);
bool saabDiagRequestCimLiveEepromCommit();
bool saabDiagRequestCimServiceExec(uint8_t svcKind, uint32_t maskArg, const uint8_t bytes4[4], bool boolFlag);
bool saabDiagRequestCimRestoreVerify(const char* path, bool isFlash179k);
bool saabDiagRequestCimRestoreExecute(const char* path, bool isFlash179k);


// ---- Fast Thread-Safe View Readers (PSRAM-backed, non-blocking) -------------
uint32_t    saabDiagStateSeq();
void        saabDiagCopyStatus(SaabDiagStatusView& out);
size_t      saabDiagCopyFilteredModules(uint8_t eraFilter, SaabDiagModuleSummary* out, size_t maxOut, int* outManifestIndices);
bool        saabDiagCopyActiveModule(SaabDiagActiveModuleView& out);
const char* saabDiagEraShortLabel(uint8_t eraFilter);
const char* saabDiagBusShortLabel(SaabDiag::BusType bus);

#endif // S3_MASTER_SAAB_DIAG_ENGINE_H
