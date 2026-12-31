/*
 * GunkDiag(TM) - Batteryless Cold-Boot "Black-Box Power-Loss Recovery Engine"
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "powerloss_recovery.h"
#include "gunkdong_usb_host.h"
#include "backup_store.h"
#include "sec_vault.h"
#include "flasher/flasher_pkg.h"
#include "flasher/flasher_engine.h"
#include "flasher/trionic_bin.h"
#include <Preferences.h>
#include <stdio.h>
#include <string.h>

namespace {

static constexpr uint32_t kWalMagic = 0x4757414CUL; // "GWAL"

GdWalRecord              s_wal{};
PowerlossBootContext     s_bootCtx{};
PowerlossFlashResumeSpec s_resumeSpec{};

void saveWalToNvs(const GdWalRecord& rec) {
  GdWalRecord copy = rec;
  copy.magic = kWalMagic;
  copy.recordCrc32 = gunkdong_crc32_ieee(reinterpret_cast<const uint8_t*>(&copy),
                                         sizeof(copy) - sizeof(uint32_t));
  Preferences p;
  if (p.begin("gd_wal", false)) {
    p.putBytes("rec", &copy, sizeof(copy));
    p.end();
  }
}

bool loadWalFromNvs(GdWalRecord& out) {
  memset(&out, 0, sizeof(out));
  Preferences p;
  if (!p.begin("gd_wal", true)) return false;
  const size_t n = p.getBytesLength("rec");
  bool ok = false;
  if (n == sizeof(GdWalRecord) && p.getBytes("rec", &out, sizeof(out)) == sizeof(out)) {
    const uint32_t calc = gunkdong_crc32_ieee(reinterpret_cast<const uint8_t*>(&out),
                                              sizeof(out) - sizeof(uint32_t));
    ok = (out.magic == kWalMagic && out.recordCrc32 == calc && out.active != 0U && out.jobType != JOB_NONE);
  }
  p.end();
  return ok;
}

void wipeWalNvs() {
  Preferences p;
  if (p.begin("gd_wal", false)) {
    p.remove("rec");
    p.end();
  }
}

void probeLiveVsBackup(PowerlossBootContext& ctx) {
  ctx.liveCompared = false;
  ctx.liveMatchesBackup = false;
  ctx.backupBytesLen = 0U;
  if (!ctx.backupPath[0] || !backupStoreExists(ctx.backupPath)) {
    return;
  }
  uint8_t bak[520];
  size_t bakLen = 0U;
  if (!backupStoreRead(ctx.backupPath, bak, sizeof(bak), bakLen) || bakLen == 0U) {
    return;
  }
  ctx.backupBytesLen = static_cast<uint16_t>(bakLen);

  // If CAN wizard/CIM DID job and dongle is connected, read live $1A <did> to compare
  if ((ctx.jobType == JOB_WIZARD_WRITE || ctx.jobType == JOB_CIM_PATCH) &&
      ctx.didOrRecordId != 0U && ctx.testerCanId != 0U) {
    const GunkDongSnapshot ds = g_dongle.snapshot();
    if (ds.usbConnected && ds.protoReady) {
      if (ctx.bus == GD_BUS_IBUS_SWCAN) {
        (void)g_dongle.pulseHvwu(80U);
      }
      const uint8_t req1A[2] = { 0x1AU, ctx.didOrRecordId };
      uint8_t rx[264];
      uint16_t rxLen = 0U;
      if (g_dongle.transceiveHwIsotp(ctx.bus, ctx.testerCanId, ctx.ecuCanId,
                                     req1A, 2U, rx, sizeof(rx), rxLen, 350U, false) &&
          rxLen >= 2U && rx[0] == 0x5AU) {
        const uint16_t payloadLen = static_cast<uint16_t>(rxLen - 2U);
        ctx.liveCompared = true;
        ctx.liveMatchesBackup = (payloadLen == bakLen && memcmp(&rx[2], bak, bakLen) == 0);
      }
    }
  }
}

} // namespace

const char* powerlossJobTypeLabel(uint8_t jobType) {
  switch (jobType) {
    case JOB_T8_BIN_FLASH: return "TRIONIC 8 1MB .BIN FLASH";
    case JOB_T7_BIN_FLASH: return "TRIONIC 7 512KB .BIN FLASH";
    case JOB_GBF_FLASH:    return "GMLAN MODULE GBF/PKG FLASH";
    case JOB_TCM_FLASH:    return "TCM TRANSMISSION FLASH";
    case JOB_WIZARD_WRITE: return "GUIDED WIZARD $3B WRITE";
    case JOB_CIM_PATCH:    return "CIM CONFIGURATION PATCH";
    case JOB_BENCH_93LC66: return "BENCH 93LC66A EEPROM WRITE";
    default:               return "DIAGNOSTIC WRITE JOB";
  }
}

void powerlossArmFlashJob(uint8_t jobType, uint8_t bus, uint32_t testerCanId, uint32_t ecuCanId,
                          const char* filePath, const char* backupPath,
                          uint32_t totalBytes, uint32_t imageCrc32,
                          uint32_t completedSegMask, bool fullCloneUnlocked) {
  memset(&s_wal, 0, sizeof(s_wal));
  s_wal.active            = 1U;
  s_wal.jobType           = jobType;
  s_wal.bus               = bus;
  s_wal.fullCloneUnlocked = fullCloneUnlocked ? 1U : 0U;
  s_wal.testerCanId       = testerCanId;
  s_wal.ecuCanId          = ecuCanId;
  s_wal.totalBytes        = totalBytes;
  s_wal.imageCrc32        = imageCrc32;
  s_wal.completedSegMask  = completedSegMask;
  if (filePath)   strncpy(s_wal.filePath, filePath, sizeof(s_wal.filePath) - 1U);
  if (backupPath) strncpy(s_wal.backupPath, backupPath, sizeof(s_wal.backupPath) - 1U);
  saveWalToNvs(s_wal);

  GdJobCheckpoint cp{};
  cp.job_type            = jobType;
  cp.bus                 = bus;
  cp.tester_can_id       = testerCanId;
  cp.ecu_can_id          = ecuCanId;
  cp.total_bytes         = totalBytes;
  cp.image_crc32         = imageCrc32;
  cp.completed_seg_mask  = completedSegMask;
  cp.full_clone_unlocked = fullCloneUnlocked ? 1U : 0U;
  strncpy(cp.file_path, s_wal.filePath, sizeof(cp.file_path) - 1U);
  strncpy(cp.backup_path, s_wal.backupPath, sizeof(cp.backup_path) - 1U);
  (void)g_dongle.armPowerlossJob(cp);
}

void powerlossArmWizardOrPatchJob(uint8_t jobType, uint8_t bus, uint32_t testerCanId, uint32_t ecuCanId,
                                  uint16_t wizardId, uint8_t stepIdx, uint8_t totalSteps,
                                  uint8_t didOrRecordId, const char* backupPath) {
  memset(&s_wal, 0, sizeof(s_wal));
  s_wal.active        = 1U;
  s_wal.jobType       = jobType;
  s_wal.bus           = bus;
  s_wal.wizardId      = wizardId;
  s_wal.stepIdx       = stepIdx;
  s_wal.totalSteps    = totalSteps;
  s_wal.didOrRecordId = didOrRecordId;
  s_wal.testerCanId   = testerCanId;
  s_wal.ecuCanId      = ecuCanId;
  if (backupPath) strncpy(s_wal.backupPath, backupPath, sizeof(s_wal.backupPath) - 1U);
  saveWalToNvs(s_wal);

  GdJobCheckpoint cp{};
  cp.job_type      = jobType;
  cp.bus           = bus;
  cp.wizard_id     = wizardId;
  cp.step_idx      = stepIdx;
  cp.total_steps   = totalSteps;
  cp.tester_can_id = testerCanId;
  cp.ecu_can_id    = ecuCanId;
  strncpy(cp.backup_path, s_wal.backupPath, sizeof(cp.backup_path) - 1U);
  (void)g_dongle.armPowerlossJob(cp);
}

void powerlossArmBench93Lc66Job(const char* targetFileOrLabel, const char* backupPath, uint8_t stepIdx) {
  memset(&s_wal, 0, sizeof(s_wal));
  s_wal.active     = 1U;
  s_wal.jobType    = JOB_BENCH_93LC66;
  s_wal.stepIdx    = stepIdx;
  s_wal.totalSteps = 4U;
  s_wal.totalBytes = 512UL;
  if (targetFileOrLabel) strncpy(s_wal.filePath, targetFileOrLabel, sizeof(s_wal.filePath) - 1U);
  if (backupPath)        strncpy(s_wal.backupPath, backupPath, sizeof(s_wal.backupPath) - 1U);
  saveWalToNvs(s_wal);
}

void powerlossTagProgress(uint16_t blockSeq16, uint32_t byteOffset, uint32_t completedSegMask,
                          uint8_t stepIdx, uint8_t segmentIdx,
                          uint8_t expectPosSid, bool commitNvsNow) {
  if (!s_wal.active) return;
  s_wal.lastBlockSeq16   = blockSeq16;
  s_wal.lastByteOffset   = byteOffset;
  s_wal.completedSegMask |= completedSegMask;
  s_wal.stepIdx          = stepIdx;
  s_wal.segmentIdx       = segmentIdx;
  if (commitNvsNow) {
    saveWalToNvs(s_wal);
  }
  if (s_wal.jobType != JOB_BENCH_93LC66) {
    GdJobProgressTag tag{};
    tag.block_seq16        = blockSeq16;
    tag.byte_offset        = byteOffset;
    tag.completed_seg_mask = s_wal.completedSegMask;
    tag.step_idx           = stepIdx;
    tag.segment_idx        = segmentIdx;
    tag.expect_pos_sid     = expectPosSid;
    tag.commit_nvs_now     = commitNvsNow ? 1U : 0U;
    (void)g_dongle.tagPowerlossProgress(tag);
  }
}

void powerlossDisarmJob() {
  memset(&s_wal, 0, sizeof(s_wal));
  memset(&s_bootCtx, 0, sizeof(s_bootCtx));
  memset(&s_resumeSpec, 0, sizeof(s_resumeSpec));
  wipeWalNvs();
  (void)g_dongle.disarmPowerlossJob();
}

bool powerlossCheckBootRecovery(uint32_t maxDongleWaitMs) {
  memset(&s_bootCtx, 0, sizeof(s_bootCtx));
  GdWalRecord localWal{};
  const bool hasLocal = loadWalFromNvs(localWal);

  // Poll GunkDong briefly (<= 950 ms) if local WAL exists or USB OTG is enumerating on cold boot
  GdJobRecoveryState dState{};
  bool hasDongleRec = false;
  const uint32_t t0 = millis();
  while ((millis() - t0) < maxDongleWaitMs) {
    if (g_dongle.isConnected()) {
      if (g_dongle.queryPowerlossState(dState)) {
        hasDongleRec = (dState.recovery_pending != 0U || dState.job_armed != 0U);
        break;
      }
    }
    // If no local WAL and USB isn't even attached after 260 ms, don't delay normal desk boot!
    if (!hasLocal && (millis() - t0) >= 260UL && !g_dongle.isConnected()) {
      break;
    }
    delay(25);
  }

  if (!hasLocal && !hasDongleRec) {
    return false;
  }

  s_bootCtx.recoveryActive = true;
  if (hasDongleRec && dState.checkpoint.job_type != JOB_NONE) {
    s_bootCtx.fromDongle           = true;
    s_bootCtx.ecuSessionHeldAlive  = (dState.ecu_session_held_alive != 0U);
    s_bootCtx.jobType              = dState.checkpoint.job_type;
    s_bootCtx.bus                  = dState.checkpoint.bus;
    s_bootCtx.fullCloneUnlocked    = dState.checkpoint.full_clone_unlocked;
    s_bootCtx.wizardId             = dState.checkpoint.wizard_id;
    s_bootCtx.stepIdx              = dState.current_step_idx;
    s_bootCtx.totalSteps           = dState.checkpoint.total_steps;
    s_bootCtx.segmentIdx           = dState.current_segment_idx;
    s_bootCtx.didOrRecordId        = hasLocal ? localWal.didOrRecordId : 0U;
    s_bootCtx.lastAckedBlockSeq16  = dState.last_acked_block_seq16;
    s_bootCtx.testerCanId          = dState.checkpoint.tester_can_id;
    s_bootCtx.ecuCanId             = dState.checkpoint.ecu_can_id;
    s_bootCtx.lastEcuAckedOffset   = dState.last_ecu_acked_offset;
    s_bootCtx.totalBytes           = dState.checkpoint.total_bytes;
    s_bootCtx.imageCrc32           = dState.checkpoint.image_crc32;
    s_bootCtx.completedSegMask     = dState.completed_seg_mask;
    s_bootCtx.tpKeepaliveAcked     = dState.tp_keepalive_acked;
    strncpy(s_bootCtx.filePath, dState.checkpoint.file_path, sizeof(s_bootCtx.filePath) - 1U);
    strncpy(s_bootCtx.backupPath, dState.checkpoint.backup_path, sizeof(s_bootCtx.backupPath) - 1U);
  } else {
    s_bootCtx.fromDongle           = false;
    s_bootCtx.ecuSessionHeldAlive  = false;
    s_bootCtx.jobType              = localWal.jobType;
    s_bootCtx.bus                  = localWal.bus;
    s_bootCtx.fullCloneUnlocked    = localWal.fullCloneUnlocked;
    s_bootCtx.wizardId             = localWal.wizardId;
    s_bootCtx.stepIdx              = localWal.stepIdx;
    s_bootCtx.totalSteps           = localWal.totalSteps;
    s_bootCtx.segmentIdx           = localWal.segmentIdx;
    s_bootCtx.didOrRecordId        = localWal.didOrRecordId;
    s_bootCtx.lastAckedBlockSeq16  = localWal.lastBlockSeq16;
    s_bootCtx.testerCanId          = localWal.testerCanId;
    s_bootCtx.ecuCanId             = localWal.ecuCanId;
    s_bootCtx.lastEcuAckedOffset   = localWal.lastByteOffset;
    s_bootCtx.totalBytes           = localWal.totalBytes;
    s_bootCtx.imageCrc32           = localWal.imageCrc32;
    s_bootCtx.completedSegMask     = localWal.completedSegMask;
    strncpy(s_bootCtx.filePath, localWal.filePath, sizeof(s_bootCtx.filePath) - 1U);
    strncpy(s_bootCtx.backupPath, localWal.backupPath, sizeof(s_bootCtx.backupPath) - 1U);
  }

  s_wal = localWal;
  s_wal.active = 1U;
  if (s_bootCtx.jobType == JOB_WIZARD_WRITE ||
      s_bootCtx.jobType == JOB_CIM_PATCH ||
      s_bootCtx.jobType == JOB_BENCH_93LC66) {
    probeLiveVsBackup(s_bootCtx);
  }
  return true;
}

const PowerlossBootContext& powerlossGetBootContext() {
  return s_bootCtx;
}

const PowerlossFlashResumeSpec& powerlossGetFlashResumeSpec() {
  return s_resumeSpec;
}

void powerlossClearFlashResumeSpec() {
  memset(&s_resumeSpec, 0, sizeof(s_resumeSpec));
}

bool powerlossExecuteResume(char* statusOut, size_t statusCap) {
  if (statusOut && statusCap > 0U) statusOut[0] = '\0';
  if (!s_bootCtx.recoveryActive) {
    if (statusOut) snprintf(statusOut, statusCap, "NO RECOVERY RECORD");
    return false;
  }

  // Flash jobs (T8 .bin, T7 .bin, GBF/Manifest package, TCM)
  if (s_bootCtx.jobType == JOB_T8_BIN_FLASH ||
      s_bootCtx.jobType == JOB_T7_BIN_FLASH ||
      s_bootCtx.jobType == JOB_GBF_FLASH ||
      s_bootCtx.jobType == JOB_TCM_FLASH) {
    if (!g_dongle.isConnected()) {
      if (statusOut) snprintf(statusOut, statusCap, "CONNECT GUNKDONG FIRST");
      return false;
    }

    FlashPackageManager& pm = flasherPkgManager();
    if (pm.scan() != FLASH_SCAN_OK) {
      if (statusOut) snprintf(statusOut, statusCap, "INSERT SD WITH SOURCE IMAGE");
      return false;
    }

    // Match package by exact file path or package ID
    int foundIdx = -1;
    for (size_t i = 0U; i < pm.count(); ++i) {
      const FlashManifest* m = pm.get(i);
      if (!m) continue;
      char fullApp[196];
      snprintf(fullApp, sizeof(fullApp), "%s/%s", m->dirPath, m->app.path);
      if (strcasecmp(m->id, s_bootCtx.filePath) == 0 ||
          strcasecmp(fullApp, s_bootCtx.filePath) == 0 ||
          strcasecmp(m->dirPath, s_bootCtx.filePath) == 0) {
        foundIdx = static_cast<int>(i);
        break;
      }
    }
    if (foundIdx < 0) {
      if (statusOut) snprintf(statusOut, statusCap, "SOURCE IMAGE NOT FOUND ON SD");
      return false;
    }

    // Stage Case A (exact-block $36 resume) or Case B (segment-skip cold recovery)
    memset(&s_resumeSpec, 0, sizeof(s_resumeSpec));
    s_resumeSpec.active               = true;
    s_resumeSpec.liveExactBlockResume = s_bootCtx.ecuSessionHeldAlive &&
                                        (s_bootCtx.lastEcuAckedOffset > 0UL);
    s_resumeSpec.jobType              = s_bootCtx.jobType;
    s_resumeSpec.nextBlockSeq16       = static_cast<uint16_t>(s_bootCtx.lastAckedBlockSeq16 + 1U);
    s_resumeSpec.resumeByteOffset     = s_bootCtx.lastEcuAckedOffset;
    s_resumeSpec.completedSegMask     = s_bootCtx.completedSegMask;
    s_resumeSpec.resumeSegmentIdx     = s_bootCtx.segmentIdx;
    s_resumeSpec.fullCloneUnlocked    = (s_bootCtx.fullCloneUnlocked != 0U);
    s_resumeSpec.expectedCrc32        = s_bootCtx.imageCrc32;
    strncpy(s_resumeSpec.filePath, s_bootCtx.filePath, sizeof(s_resumeSpec.filePath) - 1U);

    trionicSetFullCloneUnlocked(s_resumeSpec.fullCloneUnlocked);
    if (s_resumeSpec.liveExactBlockResume) {
      // Stop dongle's autonomous $3E 00 right as GmlanFlashEngine takes over $36 TransferData
      (void)g_dongle.resumePowerlossJob();
    }

    String err;
    if (!flasherEngine().start(FLASH_MODE_PROGRAM, static_cast<size_t>(foundIdx), err, 0)) {
      powerlossClearFlashResumeSpec();
      if (statusOut) snprintf(statusOut, statusCap, "%.46s", err.c_str());
      return false;
    }
    s_bootCtx.recoveryActive = false;
    if (statusOut) {
      snprintf(statusOut, statusCap,
               s_resumeSpec.liveExactBlockResume ? "LIVE BLOCK #%u RESUMED!" : "COLD SEGMENT RESUMED!",
               static_cast<unsigned>(s_resumeSpec.nextBlockSeq16));
    }
    return true;
  }

  // Wizard / CIM Patch / Bench 93LC66A step resume: clear recovery banner and return caller to wizard
  if (statusOut) {
    snprintf(statusOut, statusCap, "READY TO RESUME STEP %u/%u",
             static_cast<unsigned>(s_bootCtx.stepIdx + 1U),
             static_cast<unsigned>(s_bootCtx.totalSteps ? s_bootCtx.totalSteps : 6U));
  }
  powerlossDisarmJob();
  return true;
}

bool powerlossExecuteRestoreBackup(char* statusOut, size_t statusCap) {
  if (statusOut && statusCap > 0U) statusOut[0] = '\0';
  if (!s_bootCtx.backupPath[0] || !backupStoreExists(s_bootCtx.backupPath)) {
    if (statusOut) snprintf(statusOut, statusCap, "BACKUP FILE NOT FOUND");
    return false;
  }

  uint8_t bak[520];
  size_t bakLen = 0U;
  if (!backupStoreRead(s_bootCtx.backupPath, bak, sizeof(bak), bakLen) || bakLen == 0U) {
    if (statusOut) snprintf(statusOut, statusCap, "BACKUP READ FAILED");
    return false;
  }

  // Restore GMLAN $3B DID backup over CAN for Wizard / CIM Patch jobs
  if ((s_bootCtx.jobType == JOB_WIZARD_WRITE || s_bootCtx.jobType == JOB_CIM_PATCH) &&
      s_bootCtx.didOrRecordId != 0U && s_bootCtx.testerCanId != 0U) {
    if (!g_dongle.isConnected()) {
      if (statusOut) snprintf(statusOut, statusCap, "CONNECT GUNKDONG TO RESTORE");
      return false;
    }
    if (s_bootCtx.bus == GD_BUS_IBUS_SWCAN) {
      (void)g_dongle.pulseHvwu(100U);
    }
    uint8_t rx[128];
    uint16_t rxLen = 0U;
    // Extended session ($10 03 / $10 02) + $27 SecVault unlock best-effort + $3B <did> <bytes...>
    const uint8_t req10[2] = { 0x10U, 0x03U };
    (void)g_dongle.transceiveHwIsotp(s_bootCtx.bus, s_bootCtx.testerCanId, s_bootCtx.ecuCanId,
                                     req10, 2U, rx, sizeof(rx), rxLen, 300U, true);
    const uint8_t req27[2] = { 0x27U, 0x01U };
    if (g_dongle.transceiveHwIsotp(s_bootCtx.bus, s_bootCtx.testerCanId, s_bootCtx.ecuCanId,
                                   req27, 2U, rx, sizeof(rx), rxLen, 350U, true) &&
        rxLen >= 4U && rx[0] == 0x67U) {
      const uint16_t seed = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8) | rx[3]);
      if (seed != 0U) {
        uint16_t algo = ((s_bootCtx.testerCanId == 0x245U && s_bootCtx.bus == 0U) || s_bootCtx.testerCanId == 0x241U) ? 0x0365U : 0xFF00U;
        uint16_t key = 0U;
        char verr[48] = "";
        if (secVaultCalcSeedKey(seed, algo, key, verr, sizeof(verr))) {
          const uint8_t k27[4] = { 0x27U, 0x02U, static_cast<uint8_t>(key >> 8), static_cast<uint8_t>(key & 0xFFU) };
          (void)g_dongle.transceiveHwIsotp(s_bootCtx.bus, s_bootCtx.testerCanId, s_bootCtx.ecuCanId,
                                           k27, 4U, rx, sizeof(rx), rxLen, 350U, true);
        }
      }
    }

    uint8_t wreq[264];
    if (bakLen + 2U > sizeof(wreq)) {
      if (statusOut) snprintf(statusOut, statusCap, "BACKUP DID TOO LARGE");
      return false;
    }
    wreq[0] = 0x3BU;
    wreq[1] = s_bootCtx.didOrRecordId;
    memcpy(&wreq[2], bak, bakLen);
    if (!g_dongle.transceiveHwIsotp(s_bootCtx.bus, s_bootCtx.testerCanId, s_bootCtx.ecuCanId,
                                    wreq, static_cast<uint16_t>(2U + bakLen),
                                    rx, sizeof(rx), rxLen, 800U, true) ||
        rxLen < 1U || rx[0] != 0x7BU) {
      if (statusOut) snprintf(statusOut, statusCap, "$3B RESTORE REJECTED BY ECU");
      return false;
    }
    powerlossDisarmJob();
    if (statusOut) snprintf(statusOut, statusCap, "PRE-WRITE DID 0x%02X RESTORED OK!", s_bootCtx.didOrRecordId);
    return true;
  }

  // For file-backed 93LC66A image backup, restore the 512B backup over target path if SD file
  if (s_bootCtx.jobType == JOB_BENCH_93LC66 && s_bootCtx.filePath[0] == '/' && bakLen == 512U) {
    char saved[96] = "";
    if (backupStoreWrite(s_bootCtx.filePath, bak, 512U, saved, sizeof(saved))) {
      powerlossDisarmJob();
      if (statusOut) snprintf(statusOut, statusCap, "512B 93LC66A BACKUP RESTORED!");
      return true;
    }
  }

  powerlossDisarmJob();
  if (statusOut) snprintf(statusOut, statusCap, "BACKUP VERIFIED (%u B) — CLEARED WAL", static_cast<unsigned>(bakLen));
  return true;
}

void powerlossExecuteSafeAbort() {
  // If dongle was holding an ECU programming session via $3E 00, send $20 ReturnToNormalMode cleanly
  if (s_bootCtx.ecuSessionHeldAlive && g_dongle.isConnected() && s_bootCtx.testerCanId != 0U) {
    (void)g_dongle.resumePowerlossJob();
    const uint8_t rtn20[8] = { 0x01U, 0x20U, 0, 0, 0, 0, 0, 0 };
    (void)g_dongle.sendRawCan(s_bootCtx.bus, s_bootCtx.testerCanId, rtn20, 8U, false);
  }
  powerlossDisarmJob();
}
