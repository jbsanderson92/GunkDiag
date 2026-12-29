/*
 * GunkDiag(TM) - Batteryless Cold-Boot "Black-Box Power-Loss Recovery Engine"
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Cooperative P4 Handheld ("gd_wal" NVS) + ESP32-C6 GunkDong ("gd_job" NVS +
 * autonomous 2,000 ms $3E 00 session keeper) power-loss guardian covering:
 *   - JOB_T8_BIN_FLASH / JOB_T7_BIN_FLASH / JOB_GBF_FLASH / JOB_TCM_FLASH
 *   - JOB_WIZARD_WRITE / JOB_CIM_PATCH
 *   - JOB_BENCH_93LC66 (rear-header Microwire EEPROM, works even with no dongle)
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "gunkdong_cobs_proto.h"

struct GdWalRecord {
  uint32_t magic;
  uint8_t  active;
  uint8_t  jobType;           // GdJobType
  uint8_t  bus;               // 0 = P-Bus, 1 = I-Bus
  uint8_t  fullCloneUnlocked; // 1 = T8 0x000000-0x01FFFF unlocked
  uint16_t wizardId;
  uint8_t  stepIdx;
  uint8_t  totalSteps;
  uint8_t  segmentIdx;
  uint8_t  didOrRecordId;
  uint16_t lastBlockSeq16;
  uint32_t testerCanId;
  uint32_t ecuCanId;
  uint32_t lastByteOffset;
  uint32_t totalBytes;
  uint32_t imageCrc32;
  uint32_t completedSegMask;
  char     filePath[64];
  char     backupPath[64];
  uint32_t recordCrc32;
};

struct PowerlossBootContext {
  bool     recoveryActive;
  bool     fromDongle;
  bool     ecuSessionHeldAlive;
  uint8_t  jobType;
  uint8_t  bus;
  uint8_t  fullCloneUnlocked;
  uint16_t wizardId;
  uint8_t  stepIdx;
  uint8_t  totalSteps;
  uint8_t  segmentIdx;
  uint8_t  didOrRecordId;
  uint16_t lastAckedBlockSeq16;
  uint32_t testerCanId;
  uint32_t ecuCanId;
  uint32_t lastEcuAckedOffset;
  uint32_t totalBytes;
  uint32_t imageCrc32;
  uint32_t completedSegMask;
  uint32_t tpKeepaliveAcked;
  char     filePath[64];
  char     backupPath[64];
  // Live vs backup comparison result for Case B wizard/patch/EEPROM recovery
  bool     liveCompared;
  bool     liveMatchesBackup;
  uint16_t backupBytesLen;
};

// Arm pre-write WAL + GunkDong checkpoint before any erase / flash / $3B / EEPROM write
void powerlossArmFlashJob(uint8_t jobType, uint8_t bus, uint32_t testerCanId, uint32_t ecuCanId,
                          const char* filePath, const char* backupPath,
                          uint32_t totalBytes, uint32_t imageCrc32,
                          uint32_t completedSegMask = 0U, bool fullCloneUnlocked = false);

void powerlossArmWizardOrPatchJob(uint8_t jobType, uint8_t bus, uint32_t testerCanId, uint32_t ecuCanId,
                                  uint16_t wizardId, uint8_t stepIdx, uint8_t totalSteps,
                                  uint8_t didOrRecordId, const char* backupPath);

void powerlossArmBench93Lc66Job(const char* targetFileOrLabel, const char* backupPath, uint8_t stepIdx);

// Tag block / offset / segment / step progress during active job
void powerlossTagProgress(uint16_t blockSeq16, uint32_t byteOffset, uint32_t completedSegMask,
                          uint8_t stepIdx, uint8_t segmentIdx,
                          uint8_t expectPosSid = 0x76U, bool commitNvsNow = false);

// Clear both handheld "gd_wal" and GunkDong "gd_job" upon completion / abort / restore
void powerlossDisarmJob();

// Early cold-boot check (< 1.5s before SCR_HOME): returns true if SCR_POWERLOSS_RECOVERY must open
bool powerlossCheckBootRecovery(uint32_t maxDongleWaitMs = 950UL);
const PowerlossBootContext& powerlossGetBootContext();
const char* powerlossJobTypeLabel(uint8_t jobType);

// Active resume parameters consumed by GmlanFlashEngine when resuming from SCR_POWERLOSS_RECOVERY
struct PowerlossFlashResumeSpec {
  bool     active;
  bool     liveExactBlockResume; // Case A: skip $10/$27/$A5/$34, fseek & send $36 from nextBlockSeq16
  uint8_t  jobType;
  uint16_t nextBlockSeq16;
  uint32_t resumeByteOffset;
  uint32_t completedSegMask;
  uint8_t  resumeSegmentIdx;
  bool     fullCloneUnlocked;
  uint32_t expectedCrc32;
  char     filePath[64];
};

const PowerlossFlashResumeSpec& powerlossGetFlashResumeSpec();
void powerlossClearFlashResumeSpec();

// Execute recovery actions from SCR_POWERLOSS_RECOVERY UI
bool powerlossExecuteResume(char* statusOut, size_t statusCap);
bool powerlossExecuteRestoreBackup(char* statusOut, size_t statusCap);
void powerlossExecuteSafeAbort();
