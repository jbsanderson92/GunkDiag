#pragma once
// =============================================================================
// sec_vault.h - Internal NVS + SD GMLAN $27 Security Cipher Vault (OPI PSRAM)
// -----------------------------------------------------------------------------
// Supports on-device hardware-salted SCV1 generation into internal sec_nvs
// (0xFE0000, 64 KB) from USB-collected files (COLLECT_FILES.BAT / GUNK_SETUP)
// or MicroSD (/SECURITY/* and /tech2/tech2.bin), working even with no MicroSD
// card inserted once provisioned.
// =============================================================================
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "build_profile.h"

static constexpr const char* SEC_VAULT_DIR             = "/GUNKYstuff/SECURITY";
static constexpr const char* SEC_VAULT_BACKUPS_DIR     = "/GUNKYstuff/SECURITY/BACKUPS";
static constexpr const char* SEC_VAULT_PATH            = "/GUNKYstuff/SECURITY/sec_vault.bin";
static constexpr const char* SEC_VAULT_EXT_TABLES_PATH = "/GUNKYstuff/SECURITY/sec_tables.bin";

static constexpr uint32_t SEC_VAULT_MAGIC        = 0x31564353UL; // 'SCV1'
static constexpr uint16_t SEC_VAULT_VERSION      = 0x0001U;
static constexpr uint32_t SEC_TECH2_68K_OFFSET   = 0x0050AD66UL;
static constexpr size_t   SEC_TECH2_68K_LEN      = 66U;
static constexpr uint32_t SEC_TECH2_CH_OFFSET    = 0x005D28FEUL;
static constexpr size_t   SEC_TECH2_CH_COUNT     = 193U;
static constexpr size_t   SEC_TECH2_CH_STRIDE    = 52U;
static constexpr size_t   SEC_EXT_TABLES_BYTES   = 3U * 256U * 13U; // 9984 B

static constexpr uint16_t SEC_VAULT_FLG_AUTHORIZED   = (1U << 0);
static constexpr uint16_t SEC_VAULT_FLG_68K_OK       = (1U << 1);
static constexpr uint16_t SEC_VAULT_FLG_CH_OK        = (1U << 2);
static constexpr uint16_t SEC_VAULT_FLG_EXT_TABLES   = (1U << 3);
static constexpr uint16_t SEC_VAULT_FLG_NVS_OFFLINE  = (1U << 4);
static constexpr uint16_t SEC_VAULT_FLG_RAW_USB_PIPE = (1U << 5);

struct __attribute__((packed)) SecVaultChannelRec {
    uint16_t reqId;
    uint16_t respId;
    uint16_t secAlgoId;
    uint8_t  reqLevel;
    uint8_t  keyLevel;
};
static_assert(sizeof(SecVaultChannelRec) == 8U, "SecVaultChannelRec must be 8 bytes");

struct __attribute__((packed)) SecVaultHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    uint32_t hwSalt;
    uint32_t payloadLen;
    char     activeVin[18];
    uint16_t modelYear;
    char     tisSerial[12];
    char     immoPin[5];
    char     infoPin[5];
    uint8_t  solvedCount;
    uint8_t  vinSlotCount;
    uint16_t channelCount;
    uint16_t xorConstFF01;
    uint8_t  reserved[16];
};
static_assert(sizeof(SecVaultHeader) == 80U, "SecVaultHeader must be 80 bytes");

struct SecVaultStatus {
    bool     cardFound;
    bool     cardAuthorized;
    bool     vaultReady;
    bool     hasExtTables;
    char     cardName[32];
    char     activeVin[18];
    uint16_t modelYear;
    char     tisSerial[12];
    char     immoPin[5];
    char     infoPin[5];
    uint8_t  solvedCount;
    uint8_t  vinSlotCount;
    uint8_t  freeShotsLeft;
    char     bannerTitle[48];
    char     bannerSub[88];
};

enum SecVaultActiveSource : uint8_t {
    SEC_SRC_NONE         = 0,
    SEC_SRC_INTERNAL_NVS = 1,
    SEC_SRC_SD_FALLBACK  = 2
};

struct SecNvsDiagInfo {
    bool                 nvsConfigured;
    bool                 hasExtTables;
    uint32_t             storedBytes;
    uint16_t             channelCount;
    uint8_t              solvedSeeds;
    SecVaultActiveSource activeSource;
    uint32_t             hwSalt;
};

// Decode ISO 3779 10th VIN character (vin[9]) to 4-digit model year (0 if unknown)
inline uint16_t secDecodeSaabVinYear(char c) {
    if (c >= '1' && c <= '9') return static_cast<uint16_t>(2000U + static_cast<uint16_t>(c - '0'));
    switch (c) {
        case 'V': case 'v': return 1997U;
        case 'W': case 'w': return 1998U;
        case 'X': case 'x': return 1999U;
        case 'Y': case 'y': return 2000U;
        case 'A': case 'a': return 2010U;
        case 'B': case 'b': return 2011U;
        case 'C': case 'c': return 2012U;
        case 'D': case 'd': return 2013U;
        case 'E': case 'e': return 2014U;
        default:            return 0U;
    }
}

bool secVaultIsSsaAuthorized(const uint8_t* ssa714,
                             uint8_t* outSolved = nullptr,
                             uint8_t* outVinCount = nullptr);

bool secVaultSyncFromTech2NoLock(SecVaultStatus& outStatus, const char* explicitCardPath = nullptr);
bool secVaultSyncFromTech2(SecVaultStatus& outStatus, const char* explicitCardPath = nullptr);

bool secVaultEnsureLoaded(char* errOut = nullptr, size_t errCap = 0U);
void secVaultInvalidateCache();

bool secVaultGetCachedStatus(SecVaultStatus& outStatus);
bool secVaultLookupVinPins(const char* vin17, char immoOut[4], char infoOut[4]);
uint16_t secVaultLookupChannelAlgo(uint16_t reqId, uint16_t respId, uint8_t reqLevel = 0x01U);

bool secVaultCalcSeedKey(uint16_t seed, uint16_t algoId, uint16_t& keyOut,
                         char* errOut = nullptr, size_t errCap = 0U);
bool secVaultSelfTest0365(char* errOut = nullptr, size_t errCap = 0U);

uint32_t secVaultDeviceSalt();
bool     secVaultImportBufferToNvs(const uint8_t* rawBuf, size_t rawLen, char* msgOut = nullptr, size_t msgCap = 0U);
bool     secVaultClearNvs();

// Structural 11-opcode detector for contiguous 3 x 256 x 13 (9,984 B) step tables
bool     secFindContiguousStepTables9984(const uint8_t* buf, size_t len, size_t& outOffset);

// On-device hardware-salted SCV1 builder + NVS writer (used by USB File Collector & SD Builder)
bool     secVaultAssembleAndSaveToNvs(const uint8_t* extTables9984,
                                      const uint8_t* ssa714,
                                      const uint8_t* solver68k66,
                                      const SecVaultChannelRec* channels,
                                      uint16_t channelCount,
                                      char* msgOut = nullptr,
                                      size_t msgCap = 0U);

// Dedicated Offline NVS Setup submenu operations
void     secVaultQueryNvsDiag(SecNvsDiagInfo& out);
bool     secVaultBuildNvsFromSd(char* msgOut, size_t msgCap);
bool     secVaultVerifyNvsCache(char* msgOut, size_t msgCap);
