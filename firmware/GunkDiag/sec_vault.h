#pragma once
// =============================================================================
// sec_vault.h - tech2.bin-Derived GMLAN $27 Security Cipher Vault (OPI PSRAM)
// -----------------------------------------------------------------------------
// Generates /SECURITY/sec_vault.bin ONLY when a mounted tech2.bin on MicroSD
// holds a valid TIS2000 / GlobalTIS Security Access (POST_AUTH) authorization
// block @ 0x00FE0000. Keeps raw $27 4-round seed-key tables out of firmware
// when ICM_ENABLE_SAS_GRANT == 0.
// =============================================================================
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "build_profile.h"

static constexpr const char* SEC_VAULT_DIR             = "/SECURITY";
static constexpr const char* SEC_VAULT_BACKUPS_DIR     = "/SECURITY/BACKUPS";
static constexpr const char* SEC_VAULT_PATH            = "/SECURITY/sec_vault.bin";
static constexpr const char* SEC_VAULT_EXT_TABLES_PATH = "/SECURITY/sec_tables.bin";

static constexpr uint32_t SEC_VAULT_MAGIC        = 0x31564353UL; // 'SCV1'
static constexpr uint16_t SEC_VAULT_VERSION      = 0x0001U;
static constexpr uint32_t SEC_TECH2_68K_OFFSET   = 0x0050AD66UL;
static constexpr size_t   SEC_TECH2_68K_LEN      = 66U;
static constexpr uint32_t SEC_TECH2_CH_OFFSET    = 0x005D28FEUL;
static constexpr size_t   SEC_TECH2_CH_COUNT     = 193U;
static constexpr size_t   SEC_TECH2_CH_STRIDE    = 52U;
static constexpr size_t   SEC_EXT_TABLES_BYTES   = 3U * 256U * 13U; // 9984 B

static constexpr uint16_t SEC_VAULT_FLG_AUTHORIZED = (1U << 0);
static constexpr uint16_t SEC_VAULT_FLG_68K_OK     = (1U << 1);
static constexpr uint16_t SEC_VAULT_FLG_CH_OK      = (1U << 2);
static constexpr uint16_t SEC_VAULT_FLG_EXT_TABLES = (1U << 3);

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

// Decode Saab / ISO 3779 10th VIN character (vin[9]) to 4-digit model year (0 if unknown)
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

// Strict check whether a 714-byte SSA block holds a valid TIS/GlobalTIS POST_AUTH grant
bool secVaultIsSsaAuthorized(const uint8_t* ssa714,
                             uint8_t* outSolved = nullptr,
                             uint8_t* outVinCount = nullptr);

// Inspect mounted tech2.bin on SD and generate /SECURITY/sec_vault.bin ONLY if authorized.
// If tech2.bin has NO valid Security Access, does NOT generate sec_vault.bin (and invalidates stale vault).
// NoLock variant requires caller to hold Spi2Guard.
bool secVaultSyncFromTech2NoLock(SecVaultStatus& outStatus, const char* explicitCardPath = nullptr);
bool secVaultSyncFromTech2(SecVaultStatus& outStatus, const char* explicitCardPath = nullptr);

// Check whether /SECURITY/sec_vault.bin is present, valid, and loaded into OPI PSRAM.
bool secVaultEnsureLoaded(char* errOut = nullptr, size_t errCap = 0U);
void secVaultInvalidateCache();

// Read cached or on-disk vault metadata without touching tech2.bin.
bool secVaultGetCachedStatus(SecVaultStatus& outStatus);

// Look up a 4-char IMMO/INFO PIN for vin17 from the authorized SAS VIN tuples inside sec_vault.bin.
bool secVaultLookupVinPins(const char* vin17, char immoOut[4], char infoOut[4]);

// Resolve ECU channel $27 algoId extracted from tech2.bin @ 0x005D28FE (returns 0 if not matched).
uint16_t secVaultLookupChannelAlgo(uint16_t reqId, uint16_t respId, uint8_t reqLevel = 0x01U);

// Compute GMLAN $27 16-bit key for (seed, algoId).
// - When ICM_ENABLE_SAS_GRANT == 0: strictly routes through PSRAM /SECURITY/sec_vault.bin.
//   Sets errOut = "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN" if vault hasn't been generated.
// - When ICM_ENABLE_SAS_GRANT == 1: prefers vault if loaded, with internal SsaRecordFmt fallback.
bool secVaultCalcSeedKey(uint16_t seed, uint16_t algoId, uint16_t& keyOut,
                         char* errOut = nullptr, size_t errCap = 0U);
