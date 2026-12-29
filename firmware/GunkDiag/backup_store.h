/*
 * GunkDiag(TM) - Zero-MicroSD Resilient Rollback & Master Backup Store (SD_MMC + SPIFFS)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once

#include <Arduino.h>
#include <FS.h>
#include <stddef.h>
#include <stdint.h>

bool backupStoreEnsureSpiffs();
bool backupStoreIsSpiffsPath(const char* path);

// Writes data[0..len-1] to preferredSdPath on MicroSD if mounted, else to
// internal SPIFFS (/spiffs/backups/<leaf>). Populates actualOutPath with the
// canonical stored path.
bool backupStoreWrite(const char* preferredSdPath,
                      const uint8_t* data,
                      size_t len,
                      char* actualOutPath = nullptr,
                      size_t outCap = 0);

bool backupStoreExists(const char* path);
bool backupStoreRead(const char* path, uint8_t* dst, size_t cap, size_t& outLen);
size_t backupStoreFileSize(const char* path);

// ---- CIM EEPROM (512B + 32B XOR) & Flash (179,712B) Backups ----
static constexpr size_t kCimEepromRawBytes   = 512U;
static constexpr size_t kCimEepromXorBytes   = 32U;
static constexpr size_t kCimEepromSnapBytes  = kCimEepromRawBytes + kCimEepromXorBytes; // 544 B
static constexpr size_t kCimFlashAppBytes    = 179712U;

enum CimSavedBackupKind : uint8_t {
    CIM_BAK_EEPROM_512 = 0, // 544 B (raw512 + xor32) or 512 B raw 93LC66A
    CIM_BAK_FLASH_179K = 1  // 179,712 B M16C/6N4 application flash (0x0D0000..0x0FBDFF)
};

struct CimSavedBackupEntry {
    CimSavedBackupKind kind;
    bool               hasXor32;
    bool               isSpiffs;
    uint16_t           masterSeq; // >0 when from /BACKUPS/CIM/<VIN>_<NNNN>/
    uint32_t           sizeBytes;
    uint32_t           crc32;
    char               vin[18];
    char               path[128];
};

uint32_t backupStoreCrc32(const uint8_t* data, size_t len);
uint32_t backupStoreCrc32Update(uint32_t crc, const uint8_t* data, size_t len);

// Mandatory CIM Master Backup: saves EVERY time it runs (never skips on duplicate CRC32!):
//   1. Always updates internal SPIFFS rollback snapshot (/spiffs/backups/...)
//   2. Whenever MicroSD is inserted, creates a NEW numbered folder /BACKUPS/CIM/<VIN>_<NNNN>/
//      containing eeprom_raw512.bin, eeprom_unmasked512.bin, bootrom_xor32.bin,
//      cim_flash_179k.bin, and manifest.txt.
bool backupStoreSaveCimMasterBackup(const char* vin,
                                    const uint8_t raw512[512],
                                    const uint8_t unmasked512[512],
                                    const uint8_t xor32[32],
                                    const uint8_t* app179712,
                                    const char* manifestText,
                                    char* outPrimaryPath,
                                    size_t outCap,
                                    bool* outSavedSd = nullptr,
                                    bool* outSavedInternal = nullptr);

// Reads an EEPROM backup (544B .eep, 512B .bin, or /BACKUPS/CIM/<VIN>_<NNNN>/eeprom_raw512.bin +
// sibling bootrom_xor32.bin -> 544B) into dst544.
bool backupStoreReadCimEeprom(const char* path, uint8_t dst544[544], size_t& outLen);

// Saves fresh EEPROM backup to internal SPIFFS AND to MicroSD if inserted.
bool backupStoreSaveUniqueCimEeprom(const char* vin,
                                    const uint8_t raw512[512],
                                    const uint8_t xor32[32],
                                    char* outPath,
                                    size_t outCap,
                                    bool* outWasDuplicate);

template <size_t N>
inline bool backupStoreSaveUniqueCimEeprom(const char* vin,
                                           const uint8_t raw512[512],
                                           const uint8_t xor32[32],
                                           char (&outPath)[N],
                                           bool& outWasDuplicate) {
    return backupStoreSaveUniqueCimEeprom(vin, raw512, xor32, outPath, N, &outWasDuplicate);
}

bool backupStoreSaveUniqueCimFlash(const char* vin,
                                   const uint8_t* app179712,
                                   char* outPath,
                                   size_t outCap,
                                   bool* outWasDuplicate);

template <size_t N>
inline bool backupStoreSaveUniqueCimFlash(const char* vin,
                                          const uint8_t* app179712,
                                          char (&outPath)[N],
                                          bool& outWasDuplicate) {
    return backupStoreSaveUniqueCimFlash(vin, app179712, outPath, N, &outWasDuplicate);
}

size_t backupStoreListUniqueCimBackups(CimSavedBackupEntry* outList, size_t maxEntries);
