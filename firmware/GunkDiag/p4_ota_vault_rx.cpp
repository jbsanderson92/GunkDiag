/*
 * GunkDiag(TM) v3.0.0 - ESP32-P4 Rollback-Protected OTA & SD-Free SPIFFS .gpack Receiver
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "p4_ota_vault_rx.h"

#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <FS.h>
#include <SPIFFS.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>

#include "backup_store.h"
#include "flash_flight_recorder.h"
#include "gunk_gpack.h"
#include "gunk_v245_handheld.h"
#include "gunkdong_ble_client.h"
#include "gunkdong_cobs_proto.h"

extern void gunkV245ReloadOnboardGpack();

namespace {

constexpr const char *kSpiffsGpackPath    = "/gunk_my03_11.gpack";
constexpr const char *kSpiffsGpackTmpPath = "/gpack_stage.tmp";
constexpr const char *kSpiffsC6FwPath     = "/gunkdong_c6.bin";
constexpr const char *kSpiffsC6FwTmpPath  = "/c6fw_stage.tmp";

struct P4PushSession {
  bool                  active        = false;
  P4PushTarget          target        = P4_PUSH_FIRMWARE_OTA;
  bool                  otaHandleOpen = false;
  esp_ota_handle_t      otaHandle     = 0U;
  const esp_partition_t *otaPart      = nullptr;
  fs::File              spiffsFile;
  uint8_t               *spiffsWBuf   = nullptr;
  size_t                spiffsWCap    = 0U;
  size_t                spiffsWUsed   = 0U;
  uint32_t              totalBytes    = 0UL;
  uint32_t              stagedBytes   = 0UL;
  uint32_t              expectedCrc32 = 0UL;
  uint8_t               expectedSha[32]{};
  uint32_t              runningCrc32  = 0UL;
  char                  lastMsg[64]   = "idle";
};

P4PushSession s_p4;

bool flushSpiffsWriteBuf() {
  if (!s_p4.spiffsFile || s_p4.spiffsWUsed == 0U || !s_p4.spiffsWBuf) return true;
  const size_t want = s_p4.spiffsWUsed;
  s_p4.spiffsWUsed = 0U;
  return s_p4.spiffsFile.write(s_p4.spiffsWBuf, want) == want;
}

void freeSpiffsWriteBuf() {
  if (s_p4.spiffsWBuf) {
    heap_caps_free(s_p4.spiffsWBuf);
    s_p4.spiffsWBuf = nullptr;
  }
  s_p4.spiffsWCap  = 0U;
  s_p4.spiffsWUsed = 0U;
}

void setLastMsg(const char *msg, char *outBuf = nullptr, size_t outCap = 0U) {
  if (msg) {
    strncpy(s_p4.lastMsg, msg, sizeof(s_p4.lastMsg) - 1U);
    s_p4.lastMsg[sizeof(s_p4.lastMsg) - 1U] = '\0';
  }
  if (outBuf && outCap > 0U) {
    strncpy(outBuf, s_p4.lastMsg, outCap - 1U);
    outBuf[outCap - 1U] = '\0';
  }
}

uint8_t partSlotIdx(const esp_partition_t *p) {
  if (!p) return 0xFFU;
  if (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0U;
  if (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1U;
  return 0xFFU;
}

bool isNonZeroSha(const uint8_t sha[32]) {
  if (!sha) return false;
  for (size_t i = 0U; i < 32U; ++i) {
    if (sha[i] != 0U) return true;
  }
  return false;
}

bool validateEspHeader24(const uint8_t *hdr, size_t len, uint16_t wantChipId) {
  if (!hdr || len < 24U) return false;
  if (hdr[0] != GD_ESP_IMAGE_MAGIC) return false;
  if (hdr[1] == 0U || hdr[1] > 16U) return false;
  const uint16_t chipId = static_cast<uint16_t>(hdr[12]) |
                          (static_cast<uint16_t>(hdr[13]) << 8U);
  if (chipId != wantChipId) return false;
  if (hdr[23] > 1U) return false;
  return true;
}

bool verifyPartitionDigestsP4(const esp_partition_t *part,
                              uint32_t totalLen,
                              uint32_t &outCrc32,
                              uint8_t outSha[32]) {
  if (!part || totalLen == 0UL || totalLen > part->size) return false;
  uint8_t buf[2048];
  uint32_t crc = 0UL;
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  if (mbedtls_sha256_starts(&sha, 0) != 0) {
    mbedtls_sha256_free(&sha);
    return false;
  }
  uint32_t off = 0UL;
  uint32_t sinceYield = 0UL;
  while (off < totalLen) {
    const uint32_t take = ((totalLen - off) > sizeof(buf))
                              ? static_cast<uint32_t>(sizeof(buf))
                              : (totalLen - off);
    if (esp_partition_read(part, off, buf, take) != ESP_OK) {
      mbedtls_sha256_free(&sha);
      return false;
    }
    crc = gunkdong_crc32_ieee(buf, take, crc);
    if (mbedtls_sha256_update(&sha, buf, take) != 0) {
      mbedtls_sha256_free(&sha);
      return false;
    }
    off += take;
    sinceYield += take;
    if (sinceYield >= 0x20000UL) {
      sinceYield = 0UL;
      delay(1);
    }
  }
  const int rc = mbedtls_sha256_finish(&sha, outSha);
  mbedtls_sha256_free(&sha);
  if (rc != 0) return false;
  outCrc32 = crc;
  return true;
}

bool verifySpiffsFileDigests(const char *path,
                             uint32_t expectedSize,
                             uint32_t &outCrc32,
                             uint8_t outSha[32],
                             uint8_t *outTail32OrNull = nullptr,
                             uint8_t *outPreTailShaOrNull = nullptr) {
  fs::File f = SPIFFS.open(path, FILE_READ);
  if (!f || f.size() != expectedSize) {
    if (f) f.close();
    return false;
  }
  uint8_t buf[2048];
  uint32_t crc = 0UL;
  mbedtls_sha256_context shaAll;
  mbedtls_sha256_context shaPreTail;
  mbedtls_sha256_init(&shaAll);
  mbedtls_sha256_init(&shaPreTail);
  if (mbedtls_sha256_starts(&shaAll, 0) != 0 ||
      mbedtls_sha256_starts(&shaPreTail, 0) != 0) {
    mbedtls_sha256_free(&shaAll);
    mbedtls_sha256_free(&shaPreTail);
    f.close();
    return false;
  }

  const uint32_t preTailLen = (expectedSize > 32UL) ? (expectedSize - 32UL) : 0UL;
  uint32_t off = 0UL;
  uint32_t sinceYield = 0UL;
  while (off < expectedSize) {
    const uint32_t take = ((expectedSize - off) > sizeof(buf))
                              ? static_cast<uint32_t>(sizeof(buf))
                              : (expectedSize - off);
    if (f.read(buf, take) != take) {
      mbedtls_sha256_free(&shaAll);
      mbedtls_sha256_free(&shaPreTail);
      f.close();
      return false;
    }
    crc = gunkdong_crc32_ieee(buf, take, crc);
    (void)mbedtls_sha256_update(&shaAll, buf, take);
    if (off < preTailLen) {
      const uint32_t ptTake = ((off + take) <= preTailLen) ? take : (preTailLen - off);
      (void)mbedtls_sha256_update(&shaPreTail, buf, ptTake);
    }
    if (outTail32OrNull && (off + take) > preTailLen && expectedSize >= 32UL) {
      const uint32_t tailStart = (off >= preTailLen) ? 0UL : (preTailLen - off);
      const uint32_t dstOff    = (off >= preTailLen) ? (off - preTailLen) : 0UL;
      memcpy(outTail32OrNull + dstOff, buf + tailStart, take - tailStart);
    }
    off += take;
    sinceYield += take;
    if (sinceYield >= 0x20000UL) {
      sinceYield = 0UL;
      delay(1);
    }
  }
  f.close();

  const int rc1 = mbedtls_sha256_finish(&shaAll, outSha);
  uint8_t preSha[32]{};
  const int rc2 = mbedtls_sha256_finish(&shaPreTail, preSha);
  mbedtls_sha256_free(&shaAll);
  mbedtls_sha256_free(&shaPreTail);
  if (rc1 != 0 || rc2 != 0) return false;
  if (outPreTailShaOrNull) memcpy(outPreTailShaOrNull, preSha, 32U);
  outCrc32 = crc;
  return true;
}

void scheduleCleanP4Reboot(uint32_t delayMs) {
  if (flashFlightNoteIntentionalReboot) {
    flashFlightNoteIntentionalReboot();
  }
  xTaskCreatePinnedToCore(
      [](void *p) {
        const uint32_t waitMs = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
        vTaskDelay(pdMS_TO_TICKS(waitMs));
        gunkdongBleClientDisconnectForReboot();
        Serial.flush();
        vTaskDelay(pdMS_TO_TICKS(30));
        ESP.restart();
      },
      "Task_P4OtaRst", 4096, reinterpret_cast<void *>(static_cast<uintptr_t>(delayMs)), 5, nullptr, 0);
}

} // namespace

uint32_t p4PushGetStagedBytes() {
  return s_p4.stagedBytes;
}

void p4PushQueryStatus(P4PushStatusInfo &outInfo) {
  memset(&outInfo, 0, sizeof(outInfo));
  const esp_partition_t *runPart  = esp_ota_get_running_partition();
  const esp_partition_t *nextPart = esp_ota_get_next_update_partition(nullptr);

  outInfo.active        = s_p4.active;
  outInfo.target        = static_cast<uint8_t>(s_p4.target);
  outInfo.running_slot  = partSlotIdx(runPart);
  outInfo.next_ota_slot = partSlotIdx(nextPart);
  outInfo.next_ota_cap  = nextPart ? static_cast<uint32_t>(nextPart->size) : 0UL;
  outInfo.staged_bytes  = s_p4.stagedBytes;
  outInfo.total_bytes   = s_p4.totalBytes;
  outInfo.running_crc32 = s_p4.runningCrc32;

  // Never scan 3.31 MB SPIFFS block headers while an active streaming session is in flight!
  if (!s_p4.active && backupStoreEnsureSpiffs()) {
    outInfo.spiffs_total = static_cast<uint32_t>(SPIFFS.totalBytes());
    outInfo.spiffs_used  = static_cast<uint32_t>(SPIFFS.usedBytes());
    if (SPIFFS.exists(kSpiffsGpackPath)) {
      fs::File f = SPIFFS.open(kSpiffsGpackPath, FILE_READ);
      if (f) {
        outInfo.spiffs_gpack_ok    = (f.size() >= sizeof(gunk_gpack::GpackHeader));
        outInfo.spiffs_gpack_bytes = static_cast<uint32_t>(f.size());
        f.close();
      }
    }
    if (SPIFFS.exists(kSpiffsC6FwPath)) {
      fs::File f = SPIFFS.open(kSpiffsC6FwPath, FILE_READ);
      if (f) {
        outInfo.spiffs_c6fw_ok    = (f.size() >= 4096U);
        outInfo.spiffs_c6fw_bytes = static_cast<uint32_t>(f.size());
        f.close();
      }
    }
  }
  strncpy(outInfo.last_msg, s_p4.lastMsg, sizeof(outInfo.last_msg) - 1U);
}

void p4PushAbort() {
  if (s_p4.otaHandleOpen) {
    (void)esp_ota_abort(s_p4.otaHandle);
    s_p4.otaHandleOpen = false;
    s_p4.otaHandle     = 0U;
  }
  if (s_p4.spiffsFile) {
    s_p4.spiffsFile.close();
  }
  freeSpiffsWriteBuf();
  if (backupStoreEnsureSpiffs()) {
    if (SPIFFS.exists(kSpiffsGpackTmpPath)) (void)SPIFFS.remove(kSpiffsGpackTmpPath);
    if (SPIFFS.exists(kSpiffsC6FwTmpPath))  (void)SPIFFS.remove(kSpiffsC6FwTmpPath);
  }
  s_p4.active       = false;
  s_p4.otaPart      = nullptr;
  s_p4.totalBytes   = 0UL;
  s_p4.stagedBytes  = 0UL;
  s_p4.runningCrc32 = 0UL;
  setLastMsg("aborted");
}

bool p4PushPurgeSpiffsGpack() {
  if (s_p4.active) p4PushAbort();
  if (!backupStoreEnsureSpiffs()) return false;
  if (SPIFFS.exists(kSpiffsGpackTmpPath)) (void)SPIFFS.remove(kSpiffsGpackTmpPath);
  if (SPIFFS.exists(kSpiffsGpackPath))    (void)SPIFFS.remove(kSpiffsGpackPath);
  gunkV245ReloadOnboardGpack();
  return !SPIFFS.exists(kSpiffsGpackPath);
}

bool p4PushBegin(P4PushTarget target,
                 uint32_t totalBytes,
                 uint32_t expectedCrc32,
                 const uint8_t expectedSha256[32],
                 char *outErr,
                 size_t errCap) {
  if (gunkV245IsFlashWriteActive() || gunkV245IsWorkerBusy()) {
    setLastMsg("Vehicle diagnostic/flash job active — cannot start OTA", outErr, errCap);
    return false;
  }
  p4PushAbort();

  if (target == P4_PUSH_FIRMWARE_OTA) {
    const esp_partition_t *runPart  = esp_ota_get_running_partition();
    const esp_partition_t *nextPart = esp_ota_get_next_update_partition(nullptr);
    if (!nextPart || !runPart || nextPart == runPart) {
      setLastMsg("Inactive ESP32-P4 Dual-OTA partition unavailable", outErr, errCap);
      return false;
    }
    if (totalBytes < 65536UL || totalBytes > nextPart->size) {
      setLastMsg("P4 firmware size out of bounds for 6.25 MB OTA slot", outErr, errCap);
      return false;
    }
    esp_ota_handle_t h = 0U;
    if (esp_ota_begin(nextPart, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) {
      setLastMsg("esp_ota_begin failed on inactive P4 slot", outErr, errCap);
      return false;
    }
    s_p4.otaHandleOpen = true;
    s_p4.otaHandle     = h;
    s_p4.otaPart       = nextPart;
  } else {
    if (!backupStoreEnsureSpiffs()) {
      setLastMsg("Internal 3.31 MB SPIFFS vault mount failed", outErr, errCap);
      return false;
    }
    const char *finalPath = (target == P4_PUSH_SPIFFS_GPACK) ? kSpiffsGpackPath : kSpiffsC6FwPath;
    const char *tmpPath   = (target == P4_PUSH_SPIFFS_GPACK) ? kSpiffsGpackTmpPath : kSpiffsC6FwTmpPath;

    // Remove previous copy FIRST so 1.96 MB .gpack never double-allocates inside 3.31 MB SPIFFS!
    if (SPIFFS.exists(tmpPath))   (void)SPIFFS.remove(tmpPath);
    if (SPIFFS.exists(finalPath)) (void)SPIFFS.remove(finalPath);
    if (target == P4_PUSH_SPIFFS_GPACK) {
      gunkV245ReloadOnboardGpack();
    }

    const uint32_t freeBytes = (SPIFFS.totalBytes() > SPIFFS.usedBytes())
                                   ? static_cast<uint32_t>(SPIFFS.totalBytes() - SPIFFS.usedBytes())
                                   : 0UL;
    if (totalBytes < 64UL || (totalBytes + 32768UL) > freeBytes) {
      setLastMsg("Not enough free space in 3.31 MB SPIFFS vault", outErr, errCap);
      return false;
    }
    s_p4.spiffsFile = SPIFFS.open(tmpPath, FILE_WRITE);
    if (!s_p4.spiffsFile) {
      setLastMsg("Failed opening staging file on SPIFFS vault", outErr, errCap);
      return false;
    }
    static constexpr size_t kCoalesceCap = 32768U; // 32 KB PSRAM write buffer eliminates per-1KB SPIFFS wear-level scans!
    s_p4.spiffsWBuf = static_cast<uint8_t *>(heap_caps_malloc(kCoalesceCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_p4.spiffsWBuf) {
      s_p4.spiffsWBuf = static_cast<uint8_t *>(heap_caps_malloc(kCoalesceCap, MALLOC_CAP_8BIT));
    }
    s_p4.spiffsWCap  = s_p4.spiffsWBuf ? kCoalesceCap : 0U;
    s_p4.spiffsWUsed = 0U;
  }

  s_p4.active        = true;
  s_p4.target        = target;
  s_p4.totalBytes    = totalBytes;
  s_p4.stagedBytes   = 0UL;
  s_p4.expectedCrc32 = expectedCrc32;
  if (expectedSha256) memcpy(s_p4.expectedSha, expectedSha256, 32U);
  else                memset(s_p4.expectedSha, 0, 32U);
  s_p4.runningCrc32  = 0UL;
  setLastMsg("receiving", outErr, errCap);
  return true;
}

bool p4PushWriteChunk(uint32_t offset,
                      const uint8_t *data,
                      size_t len,
                      char *outErr,
                      size_t errCap) {
  if (!s_p4.active || !data || len == 0U) {
    setLastMsg("No active P4 push session", outErr, errCap);
    return false;
  }
  if (offset != s_p4.stagedBytes) {
    if (offset < s_p4.stagedBytes && (offset + len) <= s_p4.stagedBytes) {
      return true; // Idempotent duplicate chunk
    }
    setLastMsg("Non-contiguous chunk offset", outErr, errCap);
    return false;
  }
  if ((static_cast<uint64_t>(offset) + len) > s_p4.totalBytes) {
    p4PushAbort();
    setLastMsg("Chunk exceeds declared total byte count", outErr, errCap);
    return false;
  }

  if (offset == 0UL) {
    if (s_p4.target == P4_PUSH_FIRMWARE_OTA) {
      if (!validateEspHeader24(data, len, GD_ESP_CHIP_ID_P4)) {
        p4PushAbort();
        setLastMsg("Rejected: not a valid ESP32-P4 Handheld firmware image (chip_id 0x0012)", outErr, errCap);
        return false;
      }
    } else if (s_p4.target == P4_PUSH_SPIFFS_C6_FW) {
      if (!validateEspHeader24(data, len, GD_ESP_CHIP_ID_C6)) {
        p4PushAbort();
        setLastMsg("Rejected: not a valid ESP32-C6 Dongle firmware image (chip_id 0x000D)", outErr, errCap);
        return false;
      }
    } else if (s_p4.target == P4_PUSH_SPIFFS_GPACK) {
      if (len < 8U || memcmp(data, "GPK1", 4U) != 0) {
        p4PushAbort();
        setLastMsg("Rejected: file header is not a GPK1 .gpack calibration pack", outErr, errCap);
        return false;
      }
    }
  }

  if (s_p4.target == P4_PUSH_FIRMWARE_OTA) {
    if (!s_p4.otaHandleOpen || esp_ota_write(s_p4.otaHandle, data, len) != ESP_OK) {
      p4PushAbort();
      setLastMsg("esp_ota_write failed on ESP32-P4", outErr, errCap);
      return false;
    }
  } else {
    if (!s_p4.spiffsFile) {
      p4PushAbort();
      setLastMsg("SPIFFS file not open during staging", outErr, errCap);
      return false;
    }
    if (s_p4.spiffsWBuf && s_p4.spiffsWCap >= len) {
      if ((s_p4.spiffsWUsed + len) > s_p4.spiffsWCap && !flushSpiffsWriteBuf()) {
        p4PushAbort();
        setLastMsg("SPIFFS buffered flush failed during staging", outErr, errCap);
        return false;
      }
      memcpy(s_p4.spiffsWBuf + s_p4.spiffsWUsed, data, len);
      s_p4.spiffsWUsed += len;
    } else if (s_p4.spiffsFile.write(data, len) != len) {
      p4PushAbort();
      setLastMsg("SPIFFS write failed during staging", outErr, errCap);
      return false;
    }
  }

  s_p4.stagedBytes += static_cast<uint32_t>(len);
  s_p4.runningCrc32 = gunkdong_crc32_ieee(data, static_cast<uint32_t>(len), s_p4.runningCrc32);
  return true;
}

bool p4PushCommit(bool noReboot,
                  bool dryRunOnly,
                  char *outMsg,
                  size_t msgCap) {
  if (!s_p4.active || s_p4.stagedBytes != s_p4.totalBytes) {
    setLastMsg("Incomplete transfer — staged bytes < total bytes", outMsg, msgCap);
    return false;
  }

  if (s_p4.target == P4_PUSH_FIRMWARE_OTA) {
    uint32_t norCrc = 0UL;
    uint8_t  norSha[32]{};
    if (!verifyPartitionDigestsP4(s_p4.otaPart, s_p4.totalBytes, norCrc, norSha)) {
      p4PushAbort();
      setLastMsg("NOR flash readback failed on ESP32-P4", outMsg, msgCap);
      return false;
    }
    if (s_p4.expectedCrc32 != 0UL && norCrc != s_p4.expectedCrc32) {
      p4PushAbort();
      setLastMsg("NOR readback CRC-32 mismatch — active firmware kept safe", outMsg, msgCap);
      return false;
    }
    if (isNonZeroSha(s_p4.expectedSha) && memcmp(norSha, s_p4.expectedSha, 32U) != 0) {
      p4PushAbort();
      setLastMsg("NOR readback SHA-256 mismatch — active firmware kept safe", outMsg, msgCap);
      return false;
    }
    const esp_err_t endErr = esp_ota_end(s_p4.otaHandle);
    s_p4.otaHandleOpen = false;
    s_p4.otaHandle     = 0U;
    if (endErr != ESP_OK) {
      p4PushAbort();
      setLastMsg("ESP-IDF image segment/SHA-256 validation failed", outMsg, msgCap);
      return false;
    }
    if (!dryRunOnly) {
      if (esp_ota_set_boot_partition(s_p4.otaPart) != ESP_OK) {
        p4PushAbort();
        setLastMsg("esp_ota_set_boot_partition failed", outMsg, msgCap);
        return false;
      }
    }
    s_p4.active = false;
    setLastMsg(dryRunOnly ? "P4 OTA verified (dry-run)"
                          : (noReboot ? "P4 OTA verified & boot slot armed" : "P4 OTA verified — rebooting"),
               outMsg, msgCap);
    if (!dryRunOnly && !noReboot) {
      scheduleCleanP4Reboot(350U);
    }
    return true;
  }

  // SPIFFS file commit (/gunk_my03_11.gpack or /gunkdong_c6.bin)
  if (!flushSpiffsWriteBuf()) {
    p4PushAbort();
    setLastMsg("SPIFFS final buffer flush failed", outMsg, msgCap);
    return false;
  }
  freeSpiffsWriteBuf();
  if (s_p4.spiffsFile) {
    s_p4.spiffsFile.flush();
    s_p4.spiffsFile.close();
  }
  const char *tmpPath   = (s_p4.target == P4_PUSH_SPIFFS_GPACK) ? kSpiffsGpackTmpPath : kSpiffsC6FwTmpPath;
  const char *finalPath = (s_p4.target == P4_PUSH_SPIFFS_GPACK) ? kSpiffsGpackPath    : kSpiffsC6FwPath;

  uint32_t fileCrc = 0UL;
  uint8_t  fileSha[32]{};
  uint8_t  tail32[32]{};
  uint8_t  preTailSha[32]{};
  if (!verifySpiffsFileDigests(tmpPath, s_p4.totalBytes, fileCrc, fileSha, tail32, preTailSha)) {
    p4PushAbort();
    setLastMsg("SPIFFS readback digest check failed", outMsg, msgCap);
    return false;
  }
  if (s_p4.expectedCrc32 != 0UL && fileCrc != s_p4.expectedCrc32) {
    p4PushAbort();
    setLastMsg("SPIFFS CRC-32 mismatch", outMsg, msgCap);
    return false;
  }
  if (isNonZeroSha(s_p4.expectedSha) && memcmp(fileSha, s_p4.expectedSha, 32U) != 0) {
    p4PushAbort();
    setLastMsg("SPIFFS SHA-256 mismatch", outMsg, msgCap);
    return false;
  }

  if (s_p4.target == P4_PUSH_SPIFFS_GPACK) {
    // Full GPK1 manifest CRC-32 + pool SHA-256 verification on a single open File handle (<1.2s)!
    fs::File rf = SPIFFS.open(tmpPath, FILE_READ);
    if (!rf) {
      p4PushAbort();
      setLastMsg("Failed reopening staged .gpack on SPIFFS", outMsg, msgCap);
      return false;
    }
    uint32_t curPos = 0UL;
    gunk_gpack::GpackReader vr;
    std::string gErr;
    auto readAt = [&](uint32_t off, uint8_t *dst, size_t n) -> bool {
      if (off != curPos) {
        if (!rf.seek(off)) return false;
        curPos = off;
      }
      const size_t got = rf.read(dst, n);
      curPos += static_cast<uint32_t>(got);
      return got == n;
    };
    const bool gpackValid = vr.openCustom(s_p4.totalBytes, readAt, "SPIFFS_STAGE", /*verifyPoolSha256=*/true, &gErr);
    rf.close();
    if (!gpackValid) {
      p4PushAbort();
      setLastMsg(gErr.empty() ? "Invalid GPK1 manifest/pool SHA-256" : gErr.c_str(), outMsg, msgCap);
      return false;
    }
  } else if (s_p4.target == P4_PUSH_SPIFFS_C6_FW) {
    uint8_t hdr24[24]{};
    fs::File rf = SPIFFS.open(tmpPath, FILE_READ);
    const size_t got = rf ? rf.read(hdr24, sizeof(hdr24)) : 0U;
    if (rf) rf.close();
    if (got != sizeof(hdr24) || !validateEspHeader24(hdr24, sizeof(hdr24), GD_ESP_CHIP_ID_C6)) {
      p4PushAbort();
      setLastMsg("Staged C6 file failed ESP32-C6 header verification", outMsg, msgCap);
      return false;
    }
    if (hdr24[23] == 1U && memcmp(preTailSha, tail32, 32U) != 0) {
      p4PushAbort();
      setLastMsg("Staged C6 file failed ESP-IDF trailing SHA-256 check", outMsg, msgCap);
      return false;
    }
  }

  if (dryRunOnly) {
    (void)SPIFFS.remove(tmpPath);
    s_p4.active = false;
    setLastMsg("SPIFFS image verified (dry-run)", outMsg, msgCap);
    return true;
  }

  if (SPIFFS.exists(finalPath)) (void)SPIFFS.remove(finalPath);
  if (!SPIFFS.rename(tmpPath, finalPath)) {
    p4PushAbort();
    setLastMsg("SPIFFS atomic rename failed", outMsg, msgCap);
    return false;
  }

  const P4PushTarget committedTarget = s_p4.target;
  s_p4.active = false;
  if (committedTarget == P4_PUSH_SPIFFS_GPACK) {
    gunkV245ReloadOnboardGpack();
    setLastMsg("Onboard .gpack verified & installed on SPIFFS", outMsg, msgCap);
  } else {
    setLastMsg("Dongle C6 firmware verified & staged on SPIFFS", outMsg, msgCap);
  }
  return true;
}

bool p4PushParseHexBytes(const char *hex, uint8_t *out, size_t wantBytes) {
  if (!hex || !out) return false;
  while (*hex == ' ') ++hex;
  for (size_t i = 0U; i < wantBytes; ++i) {
    auto nib = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
      if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
      return -1;
    };
    const int hi = nib(hex[i * 2U]);
    const int lo = nib(hex[i * 2U + 1U]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

size_t p4PushDecodeBase64(const char *b64, size_t b64Len, uint8_t *outBuf, size_t outCap) {
  if (!b64 || !outBuf) return 0U;
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  uint32_t acc = 0U;
  int bits = 0;
  size_t outLen = 0U;
  for (size_t i = 0U; i < b64Len; ++i) {
    const char c = b64[i];
    if (c == '=' || c == '\r' || c == '\n') break;
    if (c == ' ' || c == '\t') continue;
    const int v = val(c);
    if (v < 0) return 0U;
    acc = (acc << 6U) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (outLen >= outCap) return 0U;
      outBuf[outLen++] = static_cast<uint8_t>((acc >> bits) & 0xFFU);
    }
  }
  return outLen;
}

// =============================================================================
// Chunked BLE 5.0 OTA GATT Receiver (`6E400010-...` COBS Dual-OTA Service)
// =============================================================================
namespace {

BLEServer         *s_bleOtaSrv    = nullptr;
BLECharacteristic *s_bleOtaTxChr  = nullptr;
bool               s_bleOtaActive = false;
bool               s_bleOtaConn   = false;
uint8_t            s_bleSessId    = 0U;
uint8_t            s_bleCobsRx[1400];
size_t             s_bleCobsRxLen = 0U;

size_t cobsEncodeLocal(const uint8_t *in, size_t len, uint8_t *out) {
  size_t r = 0U, w = 1U, codeIdx = 0U;
  uint8_t code = 1U;
  while (r < len) {
    const uint8_t b = in[r++];
    if (b == 0U) {
      out[codeIdx] = code;
      code = 1U;
      codeIdx = w++;
    } else {
      out[w++] = b;
      if (++code == 0xFFU) {
        out[codeIdx] = code;
        code = 1U;
        codeIdx = w++;
      }
    }
  }
  out[codeIdx] = code;
  return w;
}

size_t cobsDecodeLocal(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
  size_t r = 0U, w = 0U;
  while (r < len) {
    const uint8_t code = in[r++];
    if (code == 0U || (r + code - 1U) > len) return 0U;
    for (uint8_t i = 1U; i < code; ++i) {
      if (w >= cap) return 0U;
      out[w++] = in[r++];
    }
    if (code < 0xFFU && r < len) {
      if (w >= cap) return 0U;
      out[w++] = 0U;
    }
  }
  return w;
}

void bleOtaSendCobsRsp(uint8_t cmd, uint8_t seq, const void *pay, uint16_t payLen) {
  if (!s_bleOtaTxChr || !s_bleOtaConn) return;
  uint8_t raw[128];
  if (sizeof(GunkCobsHdr) + payLen + 2U > sizeof(raw)) return;
  GunkCobsHdr hdr{GD_COBS_MAGIC0, GD_COBS_MAGIC1, GD_COBS_MAGIC2, GD_COBS_VERSION, cmd, seq, payLen};
  memcpy(raw, &hdr, sizeof(hdr));
  if (pay && payLen > 0U) memcpy(raw + sizeof(hdr), pay, payLen);
  const uint16_t crc = gunkdong_crc16_ccitt(raw, static_cast<uint32_t>(sizeof(hdr) + payLen));
  raw[sizeof(hdr) + payLen]     = static_cast<uint8_t>(crc & 0xFFU);
  raw[sizeof(hdr) + payLen + 1] = static_cast<uint8_t>((crc >> 8U) & 0xFFU);

  uint8_t enc[140];
  const size_t encLen = cobsEncodeLocal(raw, sizeof(hdr) + payLen + 2U, enc);
  enc[encLen] = 0x00U;
  s_bleOtaTxChr->setValue(enc, encLen + 1U);
  s_bleOtaTxChr->notify();
}

void handleBleOtaCobsFrame(const uint8_t *enc, size_t encLen) {
  uint8_t dec[1200];
  const size_t decLen = cobsDecodeLocal(enc, encLen, dec, sizeof(dec));
  if (decLen < sizeof(GunkCobsHdr) + 2U) return;
  GunkCobsHdr hdr{};
  memcpy(&hdr, dec, sizeof(hdr));
  if (hdr.magic0 != GD_COBS_MAGIC0 || hdr.magic1 != GD_COBS_MAGIC1 ||
      hdr.magic2 != GD_COBS_MAGIC2 || hdr.version != GD_COBS_VERSION) {
    return;
  }
  if (decLen != sizeof(GunkCobsHdr) + hdr.payload_len + 2U) return;
  const uint16_t rxCrc = static_cast<uint16_t>(dec[decLen - 2U]) |
                         (static_cast<uint16_t>(dec[decLen - 1U]) << 8U);
  if (rxCrc != gunkdong_crc16_ccitt(dec, static_cast<uint32_t>(decLen - 2U))) return;

  const uint8_t *pay = dec + sizeof(GunkCobsHdr);
  P4PushStatusInfo st{};
  p4PushQueryStatus(st);

  auto sendRsp = [&](GdFwOtaStatus status, GdFwOtaState state, const char *m) {
    p4PushQueryStatus(st);
    GdFwOtaRsp r{};
    r.status         = static_cast<uint8_t>(status);
    r.state          = static_cast<uint8_t>(state);
    r.session_id     = s_bleSessId;
    r.running_slot   = st.running_slot;
    r.target_slot    = st.next_ota_slot;
    r.rollback_armed = 1U;
    r.target_chip_id = GD_ESP_CHIP_ID_P4;
    r.slot_capacity  = st.next_ota_cap;
    r.staged_bytes   = st.staged_bytes;
    r.total_bytes    = st.total_bytes;
    r.running_crc32  = st.running_crc32;
    strncpy(r.msg, m ? m : st.last_msg, sizeof(r.msg) - 1U);
    bleOtaSendCobsRsp(GD_RSP_FW_OTA, hdr.seq, &r, sizeof(r));
  };

  if (hdr.cmd == GD_CMD_FW_OTA_QUERY) {
    sendRsp(GD_OTA_OK, st.active ? GD_OTA_STATE_RECEIVING : GD_OTA_STATE_IDLE, st.last_msg);
  } else if (hdr.cmd == GD_CMD_FW_OTA_ABORT) {
    p4PushAbort();
    sendRsp(GD_OTA_OK, GD_OTA_STATE_IDLE, "aborted");
  } else if (hdr.cmd == GD_CMD_FW_OTA_BEGIN && hdr.payload_len >= sizeof(GdFwOtaBeginReq)) {
    GdFwOtaBeginReq req{};
    memcpy(&req, pay, sizeof(req));
    const bool isGpack = (req.flags & 0x80U) != 0U;
    if (!isGpack && req.target_chip_id != GD_ESP_CHIP_ID_P4) {
      sendRsp(GD_OTA_ERR_BAD_HDR, GD_OTA_STATE_FAILED, "expect_esp32p4_0012");
      return;
    }
    s_bleSessId = req.session_id ? req.session_id : 1U;
    char err[64]{};
    const bool ok = p4PushBegin(isGpack ? P4_PUSH_SPIFFS_GPACK : P4_PUSH_FIRMWARE_OTA,
                                req.total_bytes, req.image_crc32, req.image_sha256, err, sizeof(err));
    sendRsp(ok ? GD_OTA_OK : GD_OTA_ERR_NO_PART,
            ok ? GD_OTA_STATE_RECEIVING : GD_OTA_STATE_FAILED,
            ok ? "p4_ble_receiving" : err);
  } else if (hdr.cmd == GD_CMD_FW_OTA_DATA && hdr.payload_len >= sizeof(GdFwOtaDataHdr)) {
    GdFwOtaDataHdr dh{};
    memcpy(&dh, pay, sizeof(dh));
    const bool ackNow = (dh.flags & GD_OTA_DATA_FLG_ACK_NOW) != 0U;
    if (dh.chunk_len == 0U || hdr.payload_len < sizeof(dh) + dh.chunk_len) {
      sendRsp(GD_OTA_ERR_BAD_ARG, GD_OTA_STATE_FAILED, "bad_chunk");
      return;
    }
    const uint8_t *chunk = pay + sizeof(dh);
    if (gunkdong_crc16_ccitt(chunk, dh.chunk_len) != dh.crc16) {
      sendRsp(GD_OTA_ERR_CRC, GD_OTA_STATE_RECEIVING, "crc16_err");
      return;
    }
    if (dh.offset != st.staged_bytes && !(dh.offset < st.staged_bytes && dh.offset + dh.chunk_len <= st.staged_bytes)) {
      sendRsp(GD_OTA_ERR_SEQ_OFFSET, GD_OTA_STATE_RECEIVING, "rewind");
      return;
    }
    char err[64]{};
    if (!p4PushWriteChunk(dh.offset, chunk, dh.chunk_len, err, sizeof(err))) {
      sendRsp(GD_OTA_ERR_BAD_HDR, GD_OTA_STATE_FAILED, err);
      return;
    }
    p4PushQueryStatus(st);
    if (ackNow || st.staged_bytes == st.total_bytes) {
      sendRsp(GD_OTA_OK, GD_OTA_STATE_RECEIVING, "ok");
    }
  } else if (hdr.cmd == GD_CMD_FW_OTA_COMMIT && hdr.payload_len >= sizeof(GdFwOtaCommitReq)) {
    GdFwOtaCommitReq cr{};
    memcpy(&cr, pay, sizeof(cr));
    const bool noReboot = (cr.flags & GD_OTA_COMMIT_FLG_NO_REBOOT) != 0U;
    const bool dryRun   = (cr.flags & GD_OTA_COMMIT_FLG_DRY_RUN) != 0U;
    char msg[64]{};
    const bool ok = p4PushCommit(noReboot, dryRun, msg, sizeof(msg));
    sendRsp(ok ? GD_OTA_OK : GD_OTA_ERR_SHA256,
            ok ? (noReboot || dryRun ? GD_OTA_STATE_VERIFIED : GD_OTA_STATE_REBOOTING) : GD_OTA_STATE_FAILED,
            msg);
  }
}

class P4BleOtaServerCb : public BLEServerCallbacks {
  void onConnect(BLEServer *) override { s_bleOtaConn = true; }
  void onDisconnect(BLEServer *srv) override {
    s_bleOtaConn = false;
    if (s_bleOtaActive && srv) srv->startAdvertising();
  }
};

class P4BleOtaRxCb : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *chr) override {
    if (!chr) return;
    const uint8_t *d = chr->getData();
    const size_t n   = chr->getLength();
    for (size_t i = 0U; i < n; ++i) {
      const uint8_t b = d[i];
      if (b == 0x00U) {
        if (s_bleCobsRxLen > 0U) {
          handleBleOtaCobsFrame(s_bleCobsRx, s_bleCobsRxLen);
          s_bleCobsRxLen = 0U;
        }
      } else if (s_bleCobsRxLen < sizeof(s_bleCobsRx)) {
        s_bleCobsRx[s_bleCobsRxLen++] = b;
      } else {
        s_bleCobsRxLen = 0U;
      }
    }
  }
};

} // namespace

bool p4OtaBleServerIsActive() {
  return s_bleOtaActive;
}

const char *p4OtaBleServerStatusBadge() {
  if (!s_bleOtaActive) return "TAP TO ENABLE";
  if (s_p4.active)     return "RECEIVING...";
  return s_bleOtaConn ? "BLE LINKED" : "LISTENING";
}

void p4OtaBleServerStop() {
  if (!s_bleOtaActive) return;
  s_bleOtaActive = false;
  s_bleOtaConn   = false;
  if (s_bleOtaSrv && s_bleOtaSrv->getAdvertising()) {
    s_bleOtaSrv->getAdvertising()->stop();
  }
  gunkdongBleClientSetHandheldPaused(false);
}

bool p4OtaBleServerToggle(char *outMsg, size_t msgCap) {
  if (s_bleOtaActive) {
    p4OtaBleServerStop();
    if (outMsg && msgCap) snprintf(outMsg, msgCap, "WIRELESS UPDATE STANDBY OFF");
    return false;
  }
  // Pause dongle BLE client while P4 advertises as BLE 5.0 OTA receiver
  gunkdongBleClientSetHandheldPaused(true);
  delay(80);
  if (!BLEDevice::getInitialized()) {
    BLEDevice::init("GunkDiag-P4-OTA");
    BLEDevice::setMTU(517);
  }
  if (!s_bleOtaSrv) {
    s_bleOtaSrv = BLEDevice::createServer();
    s_bleOtaSrv->setCallbacks(new P4BleOtaServerCb());
    BLEService *svc = s_bleOtaSrv->createService(GD_P4_BLE_OTA_SVC_UUID);
    BLECharacteristic *rxChr = svc->createCharacteristic(
        GD_P4_BLE_OTA_RX_UUID,
        BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
    rxChr->setCallbacks(new P4BleOtaRxCb());
    s_bleOtaTxChr = svc->createCharacteristic(
        GD_P4_BLE_OTA_TX_UUID,
        BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_READ);
    s_bleOtaTxChr->addDescriptor(new BLE2902());
    svc->start();
  }
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  if (adv) {
    adv->addServiceUUID(GD_P4_BLE_OTA_SVC_UUID);
    adv->setScanResponse(true);
    adv->start();
  }
  s_bleOtaActive = true;
  if (outMsg && msgCap) snprintf(outMsg, msgCap, "BLE UPDATE READY (GunkDiag-P4-OTA)");
  return true;
}
