/*
 * GunkDiag(TM) - Zero-MicroSD Resilient Rollback & Master Backup Store (SD_MMC + SPIFFS)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "backup_store.h"
#include "board_hal.h"
#include "isk_vault_store.h"
#include <SD_MMC.h>
#include <SPIFFS.h>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

static constexpr const char* kSpiffsVirtPrefix  = "/spiffs";
static constexpr const char* kSpiffsBackupDir   = "/backups";
static constexpr const char* kCimMasterDirSd    = "/BACKUPS/CIM";
static constexpr const char* kCimBackupDirSd    = "/CIM_BACKUPS";
bool s_spiffsMounted = false;

bool ensureSdReadyForBackupOp() {
  return boardHalSdMounted() || boardHalReprobeSdNow();
}

void ensureSdParentDirs(const char* path) {
  if (!path || path[0] != '/') return;
  char tmp[160];
  strncpy(tmp, path, sizeof(tmp) - 1U);
  tmp[sizeof(tmp) - 1U] = '\0';
  for (char* p = tmp + 1; *p; ++p) {
    if (*p == '/') {
      *p = '\0';
      if (!SD_MMC.exists(tmp)) {
        SD_MMC.mkdir(tmp);
      }
      *p = '/';
    }
  }
}

bool writeSdChunkedExact(const char* fullPath, const uint8_t* data, size_t len) {
  if (!fullPath || (!data && len > 0U)) return false;
  ensureSdParentDirs(fullPath);
  File f = SD_MMC.open(fullPath, FILE_WRITE);
  if (!f) return false;
  const size_t wr = (len > 0U) ? boardHalSdWriteChunked(f, data, len) : 0U;
  f.flush();
  f.close();
  if (wr != len) {
    SD_MMC.remove(fullPath);
    return false;
  }
  return true;
}

void buildSpiffsInternalPath(const char* anyPath, char* outInt, size_t cap) {
  if (!outInt || cap == 0U) return;
  if (anyPath && strncmp(anyPath, "/spiffs/", 8) == 0) {
    strncpy(outInt, anyPath + 7, cap - 1U);
    outInt[cap - 1U] = '\0';
    return;
  }
  const char* leaf = anyPath ? strrchr(anyPath, '/') : nullptr;
  leaf = leaf ? (leaf + 1) : (anyPath ? anyPath : "backup.bak");
  if (!*leaf) leaf = "backup.bak";

  // Keep SPIFFS path <= 31 chars total ("/backups/" = 9 chars -> 21 chars for leaf)
  char clean[22];
  size_t len = strlen(leaf);
  if (len <= 21U) {
    memcpy(clean, leaf, len + 1U);
  } else {
    memcpy(clean, leaf, 11U);
    clean[11] = '_';
    memcpy(clean + 12U, leaf + (len - 9U), 10U);
  }
  snprintf(outInt, cap, "%s/%s", kSpiffsBackupDir, clean);
}

void reclaimSpiffsSpaceIfNeeded(size_t neededBytes, const char* protectedIntPath = nullptr) {
  if (!s_spiffsMounted) return;
  const size_t reserve = neededBytes + 16384U;
  for (int guard = 0; guard < 24; ++guard) {
    const size_t total = SPIFFS.totalBytes();
    const size_t used  = SPIFFS.usedBytes();
    if (total > used && (total - used) >= reserve) {
      return;
    }
    File dir = SPIFFS.open(kSpiffsBackupDir);
    if (!dir) return;
    char victim[48] = "";
    for (;;) {
      File f = dir.openNextFile();
      if (!f) break;
      const char* nm = f.name();
      char cand[48] = "";
      if (nm && nm[0]) {
        if (nm[0] == '/') {
          strncpy(cand, nm, sizeof(cand) - 1U);
        } else {
          snprintf(cand, sizeof(cand), "%s/%s", kSpiffsBackupDir, nm);
        }
      }
      f.close();
      if (cand[0] && (!protectedIntPath || strcmp(cand, protectedIntPath) != 0)) {
        strncpy(victim, cand, sizeof(victim) - 1U);
        break;
      }
    }
    dir.close();
    if (!victim[0] || !SPIFFS.remove(victim)) {
      return;
    }
  }
}

bool writeSpiffsExact(const char* spiffsVirtOrIntPath, const uint8_t* data, size_t len,
                      const char* protectedIntPath = nullptr) {
  if (!backupStoreEnsureSpiffs() || (!data && len > 0U)) return false;
  char intPath[40];
  buildSpiffsInternalPath(spiffsVirtOrIntPath, intPath, sizeof(intPath));
  if (SPIFFS.exists(intPath)) {
    SPIFFS.remove(intPath);
  }
  reclaimSpiffsSpaceIfNeeded(len, protectedIntPath);
  File sf = SPIFFS.open(intPath, FILE_WRITE);
  if (!sf) return false;
  const size_t wr = (len > 0U) ? sf.write(data, len) : 0U;
  sf.flush();
  sf.close();
  if (wr != len) {
    SPIFFS.remove(intPath);
    return false;
  }
  return true;
}

void normalizeCimVinToken(const char* rawVin, char outVin[18]) {
  memset(outVin, 0, 18U);
  if (rawVin) {
    size_t n = 0U;
    while (rawVin[n] != '\0' && n < 18U) {
      const unsigned char ch = static_cast<unsigned char>(rawVin[n]);
      if (!isalnum(ch)) { n = 0U; break; }
      outVin[n] = static_cast<char>(toupper(ch));
      n++;
    }
    if (n == 17U && rawVin[17] == '\0' && strcmp(outVin, "00000000000000000") != 0) {
      outVin[17] = '\0';
      return;
    }
  }
  strcpy(outVin, "BENCH");
}

bool parseMasterFolderName(const char* leaf, char outVin[18], uint16_t& outSeq) {
  memset(outVin, 0, 18U);
  outSeq = 0U;
  if (!leaf || !*leaf) return false;
  const char* us = strrchr(leaf, '_');
  if (!us || us == leaf || us[1] == '\0') return false;
  const size_t vLen = static_cast<size_t>(us - leaf);
  if (vLen != 17U && !(vLen == 5U && strncasecmp(leaf, "BENCH", 5U) == 0)) {
    return false;
  }
  for (const char* d = us + 1; *d; ++d) {
    if (!isdigit(static_cast<unsigned char>(*d))) return false;
  }
  const long seq = strtol(us + 1, nullptr, 10);
  if (seq <= 0 || seq > 65535L) return false;
  if (vLen == 17U) {
    char cand[18]{};
    memcpy(cand, leaf, 17U);
    normalizeCimVinToken(cand, outVin);
  } else {
    strcpy(outVin, "BENCH");
  }
  outSeq = static_cast<uint16_t>(seq);
  return true;
}

void extractVinFromBackupLeaf(const char* leaf, char outVin[18]) {
  memset(outVin, 0, 18U);
  if (!leaf || !*leaf) {
    strcpy(outVin, "BENCH");
    return;
  }
  const char* us = strchr(leaf, '_');
  if (us) {
    const size_t prefixLen = static_cast<size_t>(us - leaf);
    if (prefixLen == 17U) {
      char cand[18]{};
      memcpy(cand, leaf, 17U);
      normalizeCimVinToken(cand, outVin);
      return;
    }
    if (prefixLen == 5U && strncasecmp(leaf, "BENCH", 5U) == 0) {
      strcpy(outVin, "BENCH");
      return;
    }
  }
  if ((strncmp(leaf, "CE", 2) == 0 || strncmp(leaf, "CF", 2) == 0) && us && (us - leaf) > 2) {
    const size_t subLen = static_cast<size_t>((us - leaf) - 2);
    if (subLen <= 17U) {
      if (strncasecmp(leaf + 2, "BENCH", 5U) == 0) {
        strcpy(outVin, "BENCH");
      } else {
        snprintf(outVin, 18U, "VIN*%.*s", static_cast<int>(subLen), leaf + 2);
      }
      return;
    }
  }
  strcpy(outVin, "BENCH");
}

bool vinMatchesBackupLeaf(const char* normVin17OrBench, const char* leafVin) {
  if (!normVin17OrBench || !leafVin) return false;
  if (strcasecmp(normVin17OrBench, leafVin) == 0) return true;
  if (strncmp(leafVin, "VIN*", 4) == 0 && strlen(normVin17OrBench) == 17U) {
    const char* tail = leafVin + 4;
    const size_t tlen = strlen(tail);
    if (tlen > 0U && tlen <= 17U && strcasecmp(normVin17OrBench + (17U - tlen), tail) == 0) {
      return true;
    }
  }
  if (strncmp(normVin17OrBench, "VIN*", 4) == 0 && strlen(leafVin) == 17U) {
    const char* tail = normVin17OrBench + 4;
    const size_t tlen = strlen(tail);
    if (tlen > 0U && tlen <= 17U && strcasecmp(leafVin + (17U - tlen), tail) == 0) {
      return true;
    }
  }
  return false;
}

bool computeFileCrc32Streamed(fs::File& f, bool useSdDmaChunk, size_t expectedLen, uint32_t& outCrc32) {
  outCrc32 = 0U;
  if (!f || f.size() != expectedLen) return false;
  constexpr size_t kStep = 1024U;
  uint8_t* tmp = static_cast<uint8_t*>(heap_caps_malloc(kStep, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!tmp) tmp = static_cast<uint8_t*>(heap_caps_malloc(kStep, MALLOC_CAP_8BIT));
  if (!tmp) return false;

  uint32_t crc = 0U;
  size_t rem = expectedLen;
  bool ok = true;
  while (rem > 0U) {
    const size_t take = (rem > kStep) ? kStep : rem;
    const size_t got  = useSdDmaChunk ? boardHalSdReadChunked(f, tmp, take) : f.read(tmp, take);
    if (got != take) {
      ok = false;
      break;
    }
    crc = backupStoreCrc32Update(crc, tmp, got);
    rem -= got;
  }
  heap_caps_free(tmp);
  if (ok) outCrc32 = crc;
  return ok;
}

bool computeMasterEepromCrc32(const char* raw512Path, const char* xor32Path,
                              bool& outHasXor, uint32_t& outSize, uint32_t& outCrc32) {
  outHasXor = false;
  outSize   = 0U;
  outCrc32  = 0U;
  if (!raw512Path) return false;
  uint8_t buf[544]{};
  File rf = SD_MMC.open(raw512Path, FILE_READ);
  if (!rf || rf.size() != kCimEepromRawBytes) {
    if (rf) rf.close();
    return false;
  }
  const size_t rGot = boardHalSdReadChunked(rf, buf, kCimEepromRawBytes);
  rf.close();
  if (rGot != kCimEepromRawBytes) return false;

  outSize = kCimEepromRawBytes;
  if (xor32Path && SD_MMC.exists(xor32Path)) {
    File xf = SD_MMC.open(xor32Path, FILE_READ);
    if (xf && xf.size() == kCimEepromXorBytes) {
      if (boardHalSdReadChunked(xf, buf + kCimEepromRawBytes, kCimEepromXorBytes) == kCimEepromXorBytes) {
        outHasXor = true;
        outSize   = kCimEepromSnapBytes;
      }
    }
    if (xf) xf.close();
  }
  outCrc32 = backupStoreCrc32(buf, outSize);
  return true;
}

} // namespace

bool backupStoreEnsureSpiffs() {
  if (s_spiffsMounted) return true;
  static SemaphoreHandle_t s_spiffsMtx = xSemaphoreCreateMutex();
  if (s_spiffsMtx) xSemaphoreTake(s_spiffsMtx, portMAX_DELAY);
  if (!s_spiffsMounted) {
    // Pass formatOnFail = true so erased flash auto-formats cleanly instead of logging -10025
    s_spiffsMounted = SPIFFS.begin(true, kSpiffsVirtPrefix, 8, "spiffs");
  }
  const bool ok = s_spiffsMounted;
  if (s_spiffsMtx) xSemaphoreGive(s_spiffsMtx);
  return ok;
}

bool backupStoreIsSpiffsPath(const char* path) {
  return path && strncmp(path, "/spiffs/", 8) == 0;
}

bool backupStoreWrite(const char* preferredSdPath,
                      const uint8_t* data,
                      size_t len,
                      char* actualOutPath,
                      size_t outCap) {
  if (!preferredSdPath || !*preferredSdPath || (!data && len > 0U)) {
    return false;
  }

  if (!backupStoreIsSpiffsPath(preferredSdPath) && ensureSdReadyForBackupOp()) {
    if (writeSdChunkedExact(preferredSdPath, data, len)) {
      if (actualOutPath && outCap > 0U) {
        strncpy(actualOutPath, preferredSdPath, outCap - 1U);
        actualOutPath[outCap - 1U] = '\0';
      }
      return true;
    }
  }

  if (!writeSpiffsExact(preferredSdPath, data, len)) {
    return false;
  }
  if (actualOutPath && outCap > 0U) {
    char intPath[40];
    buildSpiffsInternalPath(preferredSdPath, intPath, sizeof(intPath));
    snprintf(actualOutPath, outCap, "%s%s", kSpiffsVirtPrefix, intPath);
  }
  return true;
}

bool backupStoreExists(const char* path) {
  if (!path || !*path) return false;
  if (backupStoreIsSpiffsPath(path)) {
    return backupStoreEnsureSpiffs() && SPIFFS.exists(path + 7);
  }
  if (ensureSdReadyForBackupOp() && SD_MMC.exists(path)) {
    return true;
  }
  if (backupStoreEnsureSpiffs()) {
    char intPath[40];
    buildSpiffsInternalPath(path, intPath, sizeof(intPath));
    return SPIFFS.exists(intPath);
  }
  return false;
}

size_t backupStoreFileSize(const char* path) {
  if (!path || !*path) return 0U;
  if (backupStoreIsSpiffsPath(path)) {
    if (!backupStoreEnsureSpiffs()) return 0U;
    File f = SPIFFS.open(path + 7, FILE_READ);
    if (!f) return 0U;
    const size_t sz = f.size();
    f.close();
    return sz;
  }
  if (ensureSdReadyForBackupOp() && SD_MMC.exists(path)) {
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return 0U;
    const size_t sz = f.size();
    f.close();
    return sz;
  }
  if (backupStoreEnsureSpiffs()) {
    char intPath[40];
    buildSpiffsInternalPath(path, intPath, sizeof(intPath));
    File f = SPIFFS.open(intPath, FILE_READ);
    if (f) {
      const size_t sz = f.size();
      f.close();
      return sz;
    }
  }
  return 0U;
}

bool backupStoreRead(const char* path, uint8_t* dst, size_t cap, size_t& outLen) {
  outLen = 0U;
  if (!path || !*path || !dst || cap == 0U) return false;

  if (backupStoreIsSpiffsPath(path)) {
    if (!backupStoreEnsureSpiffs()) return false;
    File f = SPIFFS.open(path + 7, FILE_READ);
    if (!f) return false;
    const size_t sz = f.size();
    if (sz > cap) { f.close(); return false; }
    outLen = f.read(dst, sz);
    f.close();
    return (outLen == sz);
  }

  if (ensureSdReadyForBackupOp() && SD_MMC.exists(path)) {
    File f = SD_MMC.open(path, FILE_READ);
    if (f) {
      const size_t sz = f.size();
      if (sz <= cap) {
        outLen = boardHalSdReadChunked(f, dst, sz);
        f.close();
        return (outLen == sz);
      }
      f.close();
      return false;
    }
  }

  if (backupStoreEnsureSpiffs()) {
    char intPath[40];
    buildSpiffsInternalPath(path, intPath, sizeof(intPath));
    File f = SPIFFS.open(intPath, FILE_READ);
    if (f) {
      const size_t sz = f.size();
      if (sz <= cap) {
        outLen = f.read(dst, sz);
        f.close();
        return (outLen == sz);
      }
      f.close();
    }
  }
  return false;
}

bool backupStoreReadCimEeprom(const char* path, uint8_t dst544[544], size_t& outLen) {
  outLen = 0U;
  if (!path || !*path || !dst544) return false;
  size_t got = 0U;
  if (!backupStoreRead(path, dst544, kCimEepromSnapBytes, got)) {
    return false;
  }
  if (got == kCimEepromSnapBytes) {
    outLen = got;
    return true;
  }
  if (got != kCimEepromRawBytes) {
    return false;
  }
  outLen = kCimEepromRawBytes;
  // If reading /BACKUPS/CIM/<VIN>_<NNNN>/eeprom_raw512.bin, also append sibling bootrom_xor32.bin
  if (!backupStoreIsSpiffsPath(path) && ensureSdReadyForBackupOp()) {
    const char* slash = strrchr(path, '/');
    if (slash && strcasecmp(slash + 1, "eeprom_raw512.bin") == 0) {
      char xorPath[160]{};
      const size_t dirLen = static_cast<size_t>(slash - path);
      if (dirLen + 20U < sizeof(xorPath)) {
        memcpy(xorPath, path, dirLen);
        snprintf(xorPath + dirLen, sizeof(xorPath) - dirLen, "/bootrom_xor32.bin");
        if (SD_MMC.exists(xorPath)) {
          File xf = SD_MMC.open(xorPath, FILE_READ);
          if (xf && xf.size() == kCimEepromXorBytes) {
            if (boardHalSdReadChunked(xf, dst544 + kCimEepromRawBytes, kCimEepromXorBytes) == kCimEepromXorBytes) {
              outLen = kCimEepromSnapBytes;
            }
          }
          if (xf) xf.close();
        }
      }
    }
  }
  return true;
}

uint32_t backupStoreCrc32Update(uint32_t crc, const uint8_t* data, size_t len) {
  uint32_t state = ~crc;
  if (data) {
    for (size_t i = 0U; i < len; ++i) {
      state ^= data[i];
      for (uint8_t b = 0U; b < 8U; ++b) {
        state = (state & 1U) ? ((state >> 1U) ^ 0xEDB88320UL) : (state >> 1U);
      }
    }
  }
  return ~state;
}

uint32_t backupStoreCrc32(const uint8_t* data, size_t len) {
  return backupStoreCrc32Update(0U, data, len);
}

bool backupStoreSaveCimMasterBackup(const char* vin,
                                    const uint8_t raw512[512],
                                    const uint8_t unmasked512[512],
                                    const uint8_t xor32[32],
                                    const uint8_t* app179712,
                                    const char* manifestText,
                                    char* outPrimaryPath,
                                    size_t outCap,
                                    bool* outSavedSd,
                                    bool* outSavedInternal) {
  if (outSavedSd) *outSavedSd = false;
  if (outSavedInternal) *outSavedInternal = false;
  if (outPrimaryPath && outCap > 0U) outPrimaryPath[0] = '\0';
  if (!raw512 || !unmasked512 || !xor32 || !app179712) return false;

  char normVin[18]{};
  normalizeCimVinToken(vin, normVin);
  const char* v6 = (strlen(normVin) == 17U) ? (normVin + 11U) : normVin;

  uint8_t snap544[kCimEepromSnapBytes]{};
  memcpy(snap544, raw512, kCimEepromRawBytes);
  memcpy(snap544 + kCimEepromRawBytes, xor32, kCimEepromXorBytes);

  // 1. MANDATORY INTERNAL SPIFFS ROLLBACK SNAPSHOT EVERY RUN (never skip on duplicate CRC32!)
  char intEepVirt[40]{};
  char intEepReal[40]{};
  char intFlsVirt[40]{};
  snprintf(intEepVirt, sizeof(intEepVirt), "/spiffs/backups/CE%s_LAST.eep", v6);
  buildSpiffsInternalPath(intEepVirt, intEepReal, sizeof(intEepReal));
  snprintf(intFlsVirt, sizeof(intFlsVirt), "/spiffs/backups/CF%s_LAST.bin", v6);

  const bool intEepOk = writeSpiffsExact(intEepVirt, snap544, kCimEepromSnapBytes);
  const bool intFlsOk = writeSpiffsExact(intFlsVirt, app179712, kCimFlashAppBytes, intEepReal);
  const bool intOk    = intEepOk;
  if (outSavedInternal) *outSavedInternal = intOk;
  (void)intFlsOk;

  // 2. MANDATORY NEW NUMBERED MICROSD FOLDER /BACKUPS/CIM/<VIN>_<NNNN>/ WHENEVER SD IS INSERTED
  bool sdOk = false;
  char sdFolder[96]{};
  if (ensureSdReadyForBackupOp()) {
    if (!SD_MMC.exists("/BACKUPS"))     SD_MMC.mkdir("/BACKUPS");
    if (!SD_MMC.exists(kCimMasterDirSd)) SD_MMC.mkdir(kCimMasterDirSd);

    uint16_t maxSeq = 0U;
    File root = SD_MMC.open(kCimMasterDirSd);
    if (root && root.isDirectory()) {
      for (;;) {
        File ent = root.openNextFile();
        if (!ent) break;
        if (ent.isDirectory()) {
          const char* rawNm = ent.name();
          const char* leaf  = rawNm ? strrchr(rawNm, '/') : nullptr;
          leaf = leaf ? (leaf + 1) : rawNm;
          char dVin[18]{};
          uint16_t seq = 0U;
          if (parseMasterFolderName(leaf, dVin, seq) && strcasecmp(dVin, normVin) == 0) {
            if (seq > maxSeq) maxSeq = seq;
          }
        }
        ent.close();
      }
      root.close();
    }

    uint16_t nextSeq = static_cast<uint16_t>(maxSeq + 1U);
    if (nextSeq == 0U) nextSeq = 1U;
    for (uint16_t guard = 0U; guard < 9999U; ++guard) {
      snprintf(sdFolder, sizeof(sdFolder), "%s/%s_%04u",
               kCimMasterDirSd, normVin, static_cast<unsigned>(nextSeq));
      if (!SD_MMC.exists(sdFolder)) break;
      nextSeq++;
    }

    if (SD_MMC.mkdir(sdFolder)) {
      char pRaw[128], pUnm[128], pXor[128], pFls[128], pMan[128];
      snprintf(pRaw, sizeof(pRaw), "%s/eeprom_raw512.bin", sdFolder);
      snprintf(pUnm, sizeof(pUnm), "%s/eeprom_unmasked512.bin", sdFolder);
      snprintf(pXor, sizeof(pXor), "%s/bootrom_xor32.bin", sdFolder);
      snprintf(pFls, sizeof(pFls), "%s/cim_flash_179k.bin", sdFolder);
      snprintf(pMan, sizeof(pMan), "%s/manifest.txt", sdFolder);

      const char* mTxt = (manifestText && manifestText[0]) ? manifestText : "GunkDiag CIM Master Backup\n";
      sdOk = writeSdChunkedExact(pRaw, raw512, kCimEepromRawBytes) &&
             writeSdChunkedExact(pUnm, unmasked512, kCimEepromRawBytes) &&
             writeSdChunkedExact(pXor, xor32, kCimEepromXorBytes) &&
             writeSdChunkedExact(pFls, app179712, kCimFlashAppBytes) &&
             writeSdChunkedExact(pMan, reinterpret_cast<const uint8_t*>(mTxt), strlen(mTxt));
    }
  }

  if (outSavedSd) *outSavedSd = sdOk;
  // Auto-append car VIN + 6-byte ISK (+ native key IDEs) to /GUNKYstuff/ISK_VAULT/known_isks.json
  (void)iskVaultUpsertFrom512(normVin, unmasked512, kCimEepromRawBytes, "CIM_MASTER_BACKUP");
  if (outPrimaryPath && outCap > 0U) {
    if (sdOk) {
      strncpy(outPrimaryPath, sdFolder, outCap - 1U);
    } else if (intOk) {
      strncpy(outPrimaryPath, intEepVirt, outCap - 1U);
    }
    outPrimaryPath[outCap - 1U] = '\0';
  }
  return sdOk || intOk;
}

bool backupStoreSaveUniqueCimEeprom(const char* vin,
                                    const uint8_t raw512[512],
                                    const uint8_t xor32[32],
                                    char* outPath,
                                    size_t outCap,
                                    bool* outWasDuplicate) {
  if (outWasDuplicate) *outWasDuplicate = false;
  if (outPath && outCap > 0U) outPath[0] = '\0';
  if (!raw512) return false;

  uint8_t snap544[kCimEepromSnapBytes]{};
  memcpy(snap544, raw512, kCimEepromRawBytes);
  if (xor32) {
    memcpy(snap544 + kCimEepromRawBytes, xor32, kCimEepromXorBytes);
  }
  const uint32_t crc = backupStoreCrc32(snap544, kCimEepromSnapBytes);

  char normVin[18]{};
  normalizeCimVinToken(vin, normVin);
  const char* v6 = (strlen(normVin) == 17U) ? (normVin + 11U) : normVin;

  // Always save/refresh internal SPIFFS rollback copy AND MicroSD copy when SD is inserted
  char intVirt[48]{};
  snprintf(intVirt, sizeof(intVirt), "/spiffs/backups/CE%s_%08lX.eep",
           v6, static_cast<unsigned long>(crc));
  const bool intOk = writeSpiffsExact(intVirt, snap544, kCimEepromSnapBytes);

  bool sdOk = false;
  char sdPath[128]{};
  if (ensureSdReadyForBackupOp()) {
    snprintf(sdPath, sizeof(sdPath), "%s/%s_EEP_%08lX.eep",
             kCimBackupDirSd, normVin, static_cast<unsigned long>(crc));
    sdOk = writeSdChunkedExact(sdPath, snap544, kCimEepromSnapBytes);
    // Auto-append car VIN + 6-byte ISK (+ native key IDEs) to /GUNKYstuff/ISK_VAULT/known_isks.json
    (void)iskVaultUpsertFrom512(normVin, snap544,
                                xor32 ? kCimEepromSnapBytes : kCimEepromRawBytes,
                                "CIM_EEPROM_BACKUP");
  }

  if (outPath && outCap > 0U) {
    const char* chosen = sdOk ? sdPath : (intOk ? intVirt : "");
    strncpy(outPath, chosen, outCap - 1U);
    outPath[outCap - 1U] = '\0';
  }
  return sdOk || intOk;
}

bool backupStoreSaveUniqueCimFlash(const char* vin,
                                   const uint8_t* app179712,
                                   char* outPath,
                                   size_t outCap,
                                   bool* outWasDuplicate) {
  if (outWasDuplicate) *outWasDuplicate = false;
  if (outPath && outCap > 0U) outPath[0] = '\0';
  if (!app179712) return false;

  const uint32_t crc = backupStoreCrc32(app179712, kCimFlashAppBytes);

  char normVin[18]{};
  normalizeCimVinToken(vin, normVin);
  const char* v6 = (strlen(normVin) == 17U) ? (normVin + 11U) : normVin;

  // Save to internal SPIFFS AND to MicroSD if inserted
  char intVirt[48]{};
  snprintf(intVirt, sizeof(intVirt), "/spiffs/backups/CF%s_%08lX.bin",
           v6, static_cast<unsigned long>(crc));
  const bool intOk = writeSpiffsExact(intVirt, app179712, kCimFlashAppBytes);

  bool sdOk = false;
  char sdPath[128]{};
  if (ensureSdReadyForBackupOp()) {
    snprintf(sdPath, sizeof(sdPath), "%s/%s_FLS_%08lX.bin",
             kCimBackupDirSd, normVin, static_cast<unsigned long>(crc));
    sdOk = writeSdChunkedExact(sdPath, app179712, kCimFlashAppBytes);
  }

  if (outPath && outCap > 0U) {
    const char* chosen = sdOk ? sdPath : (intOk ? intVirt : "");
    strncpy(outPath, chosen, outCap - 1U);
    outPath[outCap - 1U] = '\0';
  }
  return sdOk || intOk;
}

size_t backupStoreListUniqueCimBackups(CimSavedBackupEntry* outList, size_t maxEntries) {
  if (!outList || maxEntries == 0U) return 0U;
  size_t count = 0U;

  auto appendEntry = [&](CimSavedBackupKind kind, bool hasXor, bool isSpiffs, uint16_t masterSeq,
                         uint32_t sz, uint32_t crc, const char* vinTok, const char* fullPath,
                         bool deduplicateByCrc) {
    if (deduplicateByCrc) {
      for (size_t i = 0U; i < count; ++i) {
        if (outList[i].kind == kind && outList[i].crc32 == crc &&
            outList[i].isSpiffs == isSpiffs &&
            outList[i].masterSeq == 0U &&
            vinMatchesBackupLeaf(vinTok, outList[i].vin)) {
          return;
        }
      }
    }
    if (count >= maxEntries) return;
    CimSavedBackupEntry& dst = outList[count++];
    memset(&dst, 0, sizeof(dst));
    dst.kind      = kind;
    dst.hasXor32  = hasXor;
    dst.isSpiffs  = isSpiffs;
    dst.masterSeq = masterSeq;
    dst.sizeBytes = sz;
    dst.crc32     = crc;
    strncpy(dst.vin, vinTok ? vinTok : "BENCH", sizeof(dst.vin) - 1U);
    strncpy(dst.path, fullPath ? fullPath : "", sizeof(dst.path) - 1U);
  };

  // 1. Scan numbered Master Backup folders /BACKUPS/CIM/<VIN>_<NNNN>/ (each run listed explicitly!)
  if (ensureSdReadyForBackupOp() && SD_MMC.exists(kCimMasterDirSd)) {
    File root = SD_MMC.open(kCimMasterDirSd);
    if (root && root.isDirectory()) {
      for (;;) {
        File sub = root.openNextFile();
        if (!sub) break;
        if (sub.isDirectory()) {
          const char* rawNm = sub.name();
          const char* leaf  = rawNm ? strrchr(rawNm, '/') : nullptr;
          leaf = leaf ? (leaf + 1) : rawNm;
          char dVin[18]{};
          uint16_t seq = 0U;
          if (parseMasterFolderName(leaf, dVin, seq)) {
            char pRaw[128], pXor[128], pFls[128];
            snprintf(pRaw, sizeof(pRaw), "%s/%s/eeprom_raw512.bin", kCimMasterDirSd, leaf);
            snprintf(pXor, sizeof(pXor), "%s/%s/bootrom_xor32.bin", kCimMasterDirSd, leaf);
            snprintf(pFls, sizeof(pFls), "%s/%s/cim_flash_179k.bin", kCimMasterDirSd, leaf);

            bool hasXor = false;
            uint32_t eSz = 0U, eCrc = 0U;
            if (SD_MMC.exists(pRaw) && computeMasterEepromCrc32(pRaw, pXor, hasXor, eSz, eCrc)) {
              appendEntry(CIM_BAK_EEPROM_512, hasXor, false, seq, eSz, eCrc, dVin, pRaw, false);
            }
            if (SD_MMC.exists(pFls)) {
              File ff = SD_MMC.open(pFls, FILE_READ);
              uint32_t fCrc = 0U;
              if (ff && computeFileCrc32Streamed(ff, true, kCimFlashAppBytes, fCrc)) {
                appendEntry(CIM_BAK_FLASH_179K, false, false, seq,
                            static_cast<uint32_t>(kCimFlashAppBytes), fCrc, dVin, pFls, false);
              }
              if (ff) ff.close();
            }
          }
        }
        sub.close();
        if (count >= maxEntries) break;
      }
      root.close();
    }
  }

  // Sort numbered Master Backup entries newest (<NNNN> descending) first
  for (size_t i = 0U; i < count; ++i) {
    for (size_t j = i + 1U; j < count; ++j) {
      if (outList[j].masterSeq > outList[i].masterSeq) {
        CimSavedBackupEntry tmp = outList[i];
        outList[i] = outList[j];
        outList[j] = tmp;
      }
    }
  }

  // 2. Scan flat MicroSD & internal SPIFFS backup folders
  auto scanFlatDir = [&](fs::FS& fs, const char* dirPath, const char* pathPrefix, bool isSd) {
    File dir = fs.open(dirPath);
    if (!dir || !dir.isDirectory()) {
      if (dir) dir.close();
      return;
    }
    for (;;) {
      File ent = dir.openNextFile();
      if (!ent) break;
      if (!ent.isDirectory()) {
        const size_t sz = ent.size();
        const bool isEep544 = (sz == kCimEepromSnapBytes);
        const bool isEep512 = (sz == kCimEepromRawBytes);
        const bool isFls179 = (sz == kCimFlashAppBytes);
        if (isEep544 || isEep512 || isFls179) {
          const char* rawNm = ent.name();
          const char* leaf  = rawNm ? strrchr(rawNm, '/') : nullptr;
          leaf = leaf ? (leaf + 1) : rawNm;
          if (leaf && leaf[0] != '.') {
            uint32_t fcrc = 0U;
            if (computeFileCrc32Streamed(ent, isSd, sz, fcrc)) {
              char fVin[18]{};
              extractVinFromBackupLeaf(leaf, fVin);
              char full[128]{};
              snprintf(full, sizeof(full), "%s/%s", pathPrefix, leaf);
              appendEntry(isFls179 ? CIM_BAK_FLASH_179K : CIM_BAK_EEPROM_512,
                          isEep544, !isSd, 0U, static_cast<uint32_t>(sz), fcrc, fVin, full, true);
            }
          }
        }
      }
      ent.close();
      if (count >= maxEntries) break;
    }
    dir.close();
  };

  if (ensureSdReadyForBackupOp()) {
    if (SD_MMC.exists("/GUNKYstuff/BACKUPS")) scanFlatDir(SD_MMC, "/GUNKYstuff/BACKUPS", "/GUNKYstuff/BACKUPS", true);
    if (SD_MMC.exists(kCimBackupDirSd))       scanFlatDir(SD_MMC, kCimBackupDirSd, kCimBackupDirSd, true);
    if (SD_MMC.exists("/CIM_EEPROM/BACKUPS")) scanFlatDir(SD_MMC, "/CIM_EEPROM/BACKUPS", "/CIM_EEPROM/BACKUPS", true);
    if (SD_MMC.exists("/FLASHER/BACKUPS"))    scanFlatDir(SD_MMC, "/FLASHER/BACKUPS", "/FLASHER/BACKUPS", true);
  }
  if (backupStoreEnsureSpiffs()) {
    scanFlatDir(SPIFFS, kSpiffsBackupDir, "/spiffs/backups", false);
  }
  return count;
}
