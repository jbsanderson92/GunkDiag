// =============================================================================
// trionic_bin.h - Trionic 8 (1 MB .bin) & Trionic 7 (512 KB .bin) Suite Engine
// -----------------------------------------------------------------------------
// Supports raw T8Suite / T7Suite / TrionicCANFlasher .bin images from:
//   /FIRMWARE/, /ECU_TUNES/, /ECU_DUMPS/ (alongside /FLASHER/ packages)
//
// Safety Features:
//   - T8 (1,048,576 B, 2003-2011 Saab 9-3 P-Bus 0x7E0/0x7E8):
//       * Verifies Motorola MC68377 reset vector, AMD29BL802C 8-partition layout,
//         and ROM checksum integrity before any erase.
//       * Decodes Part #, SW ID, and embedded VIN for pre-flash confirmation card.
//       * Defaults to Safe Tune / Calibration + OS Flash (0x020000-0x0FFFFF),
//         preserving Bootblock and car-specific VIN/Immo/Adapt NVRAM (0x004000-0x007FFF),
//         and skips unchanged partitions when hashes match.
//       * Full 0x000000-0x0FFFFF bench cloning requires explicit Full Clone unlock.
//       * Native T8 $27 seed-key (0x01 / 0xFB) + sec_vault, Live Read -> 1 MB .bin,
//         Flash 1 MB .bin, post-flash verification, and transient U21xx DTC clear.
//   - T7 (524,288 B, Saab 9-5 / OG 9-3 P-Bus KWP-on-CAN):
//       * Verifies 524,288 B size, non-byte-swapped 68332 vector, T7 reverse-TLV
//         footer & checksum tags, native T7 $27 seed-key, Read 512 KB .bin & Flash.
// =============================================================================
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "flasher_types.h"

static constexpr uint32_t TRIONIC8_BIN_BYTES = 1048576UL; // 1 MB (0x100000)
static constexpr uint32_t TRIONIC7_BIN_BYTES = 524288UL;  // 512 KB (0x080000)

#define FLASHER_PROTO_TRIONIC8_BIN "TRIONIC8_BIN"
#define FLASHER_PROTO_TRIONIC7_BIN "TRIONIC7_BIN"

struct TrionicPartitionDef {
    uint32_t addr;
    uint32_t size;
    bool     isBootOrNvram; // true for 0x000000-0x01FFFF on T8
};

struct TrionicBinMeta {
    bool     valid;
    bool     isTrionic8;      // true = T8 1MB, false = T7 512KB
    bool     hasValidBootVec; // true if 0x000000-0x01FFFF contains valid bootblock
    bool     checksumOk;
    uint32_t resetSsp;
    uint32_t resetPc;
    uint32_t imageCrc32;
    uint32_t partCrc32[8];
    char     partNumber[24];
    char     swId[32];
    char     embeddedVin[18];
    char     engineDesc[32];
};

// Inspect & validate in-memory 1 MB T8 or 512 KB T7 .bin image
bool trionicInspectT8Bin(const uint8_t* buf, size_t len, TrionicBinMeta& out, String& errOut);
bool trionicInspectT7Bin(const uint8_t* buf, size_t len, TrionicBinMeta& out, String& errOut);

// Lightweight file-level inspection used during FlashPackageManager::scan()
bool trionicInspectSdFile(const char* fullSdPath, size_t fileSize, TrionicBinMeta& out, String& errOut);

// Native Trionic $27 Seed-Key calculators (16-bit seed -> 16-bit key)
uint16_t trionicCalcT8Key(uint16_t seed, uint8_t level);
uint16_t trionicCalcT7Key(uint16_t seed, uint8_t level);
void     trionicRegisterSecurityProvider();

// Explicit Full-Clone (Unlock Boot/NVRAM 0x000000-0x01FFFF) toggle state
bool trionicIsFullCloneUnlocked();
void trionicSetFullCloneUnlocked(bool unlock);

// Latest inspected metadata lookup for UI confirmation card
bool trionicGetCachedMeta(const char* pkgId, TrionicBinMeta& out);
void trionicCacheMeta(const char* pkgId, const TrionicBinMeta& meta);

// Partition table helper for T8 (8 partitions) & T7 (8 logical 64 KB banks)
uint8_t trionicGetPartitions(bool isT8, TrionicPartitionDef outParts[8]);

// Clear transient U21xx communication loss DTCs across P-Bus & I-Bus after $28 flash
void trionicSweepTransientU21xxDtcs();

// Live Trionic 7 (512 KB KWP-on-CAN) Read & Flash executors (progress callback driven)
typedef void (*TrionicProgressFn)(void* ctx, uint32_t doneBytes, uint32_t totalBytes, const char* stage, const char* status);
typedef bool (*TrionicAbortCheckFn)(void* ctx);

bool trionicRunT7ReadToSd(char* outSavedPath, size_t pathCap,
                          TrionicProgressFn progFn, TrionicAbortCheckFn abortFn, void* ctx,
                          String& errOut);

bool trionicRunT7FlashFromBuf(const uint8_t* binBuf, size_t binLen, const char* srcPath,
                              uint32_t resumeCompletedMask,
                              TrionicProgressFn progFn, TrionicAbortCheckFn abortFn, void* ctx,
                              String& errOut);
