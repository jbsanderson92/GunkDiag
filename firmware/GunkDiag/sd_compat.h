/*
 * GunkDiag(TM) - Unified SD_MMC <-> s3_master SD Compatibility Shim
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Bridges s3_master's SD.begin / SD.open / SD.exists / SD.mkdir / SD.totalBytes
 * calls transparently onto 4-bit SD_MMC mounted at "/sdcard" (matching POSIX
 * fopen("/sdcard/...") used by WIS, Tech2, CubeBoy, DOOM, and OpenLara).
 */
#pragma once
#ifndef GUNKDIAG_SD_COMPAT_H_
#define GUNKDIAG_SD_COMPAT_H_

#include "board_hal.h"
#include <FS.h>
#include <SD_MMC.h>
#include <SPI.h>

class GunkSdCompat {
public:
  bool begin() { return boardHalEnsureSd(); }
  bool begin(uint8_t, SPIClass& = SPI, uint32_t = 0, const char* = "/sdcard", uint8_t = 12, bool = false) {
    return boardHalEnsureSd();
  }
  void end() {
    // Keep 4-bit SD_MMC clean; boardHalUnmountSd() is called explicitly right before esp_restart()
  }
  sdcard_type_t cardType() { return boardHalEnsureSd() ? SD_MMC.cardType() : CARD_NONE; }
  uint64_t cardSize()      { return boardHalEnsureSd() ? SD_MMC.cardSize() : 0ULL; }
  uint64_t totalBytes()    { return boardHalEnsureSd() ? SD_MMC.totalBytes() : 0ULL; }
  uint64_t usedBytes()     { return boardHalEnsureSd() ? SD_MMC.usedBytes() : 0ULL; }

  File open(const char* path, const char* mode = FILE_READ, const bool create = false) {
    if (!boardHalEnsureSd()) return File();
    return SD_MMC.open(path, mode, create);
  }
  File open(const String& path, const char* mode = FILE_READ, const bool create = false) {
    return open(path.c_str(), mode, create);
  }
  bool exists(const char* path)   { return boardHalEnsureSd() && SD_MMC.exists(path); }
  bool exists(const String& path) { return exists(path.c_str()); }
  bool remove(const char* path)   { return boardHalEnsureSd() && SD_MMC.remove(path); }
  bool remove(const String& path) { return remove(path.c_str()); }
  bool rename(const char* pathFrom, const char* pathTo) {
    return boardHalEnsureSd() && SD_MMC.rename(pathFrom, pathTo);
  }
  bool rename(const String& pathFrom, const String& pathTo) {
    return rename(pathFrom.c_str(), pathTo.c_str());
  }
  bool mkdir(const char* path)    { return boardHalEnsureSd() && SD_MMC.mkdir(path); }
  bool mkdir(const String& path)  { return mkdir(path.c_str()); }
  bool rmdir(const char* path)    { return boardHalEnsureSd() && SD_MMC.rmdir(path); }
  bool rmdir(const String& path)  { return rmdir(path.c_str()); }

  fs::FS* operator&() {
    (void)boardHalEnsureSd();
    return &SD_MMC;
  }
  operator fs::FS&() {
    (void)boardHalEnsureSd();
    return SD_MMC;
  }
};

inline GunkSdCompat& gdSdCompat() {
  static GunkSdCompat s_inst;
  return s_inst;
}

#ifdef SD
  #undef SD
#endif
#define SD (gdSdCompat())

#endif // GUNKDIAG_SD_COMPAT_H_
