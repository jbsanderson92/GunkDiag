#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include "sd_compat.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "build_profile.h"
#include "user_config.h"
#include "ssa_record_types.h"
#include "sec_vault.h"
#include "shared_state.h"

#ifndef SAS_HOST_TEST
extern bool sdEnsureMounted();
#endif

static constexpr const char* SAS_WORKING_CARD_PATH      = "/tech2/gunk_tech2_work.bin";
static constexpr const char* SAS_SHARD_DIR              = "/SAS_SD";
static constexpr const char* SAS_BACKUP_DIR             = "/SECURITY/BACKUPS";
static constexpr const char* SAS_LEGACY_BACKUP_DIR      = "/SAS_SD/BACKUPS";
static constexpr const char* SAS_BACKUP_GOLDEN_NAME     = "golden_master.ssa";
static constexpr const char* SAS_BACKUP_PRE_VIRGIN_NAME = "pre_reset_sas_last.ssa";
static constexpr size_t      SAS_MAX_BACKUP_CARS        = 160U; // >= 128 vehicles in OPI PSRAM

enum class SasCardStatus : uint8_t {
    NO_BIN    = 0,
    INIT_AUTH = 1,   // All 0xFF (erased flash) or uninitialized block awaiting Tech 2 "Obtain Security Access"
    VIRGIN    = 1,   // Alias for INIT_AUTH
    PRE_AUTH  = 2,   // Tech 2 collected (algo_id, seed) entries at 0x0132 awaiting solved keys
    POST_AUTH = 3    // Valid 0xB1 0x00 header + >=1 solved module seed/key records (0 pending)
};

struct SasCardInfo {
    SasCardStatus status        = SasCardStatus::NO_BIN;
    char          cardPath[64]  = "";
    char          cardName[32]  = "NO CARD";
    char          tisSerial[11] = "----------";
    char          vin[18]       = "NONE";
    char          code1[5]      = "----";
    char          code2[5]      = "----";
    uint16_t      dbVersion     = 0U;
    uint32_t      freeShotsRaw  = 0U;
    uint8_t       freeShotsLeft = 0U; // 0..16
    uint8_t       seedsTotal    = 0U;
    uint8_t       seedsSolved   = 0U;
    uint8_t       seedsPending  = 0U;
    uint32_t      fileSize      = 0U;    // full PCMCIA .bin image size (expected 32 MiB)
    bool          sectorBlank   = false; // all 714 SSA bytes @ 0x00FE0000 == 0xFF (INIT_AUTH)
    bool          hollowNoSeeds = false; // 0xB1 header present but 0x0132..0x02C9 has 0 module seeds
};

// PCMCIA linear-flash geometry of the SSA record that SsaRecordFmt modifies:
//   0x00FE0000 .. 0x00FE02C9 (714 bytes) = 20 B header (0xB1 id, status, 10 B TIS serial, DB ver, FreeShots, 0xFFFF)
//   + 11 x 26 B VINTuples @ +0x014 + 51 x 8 B SeedTuples @ +0x132. Nothing else in the 64 KB
//   sector (or the 32 MB image) is ever touched by ACCESS or RESET SAS RECORD.
static constexpr uint32_t SAS_CARD_EXPECTED_BYTES = 32UL * 1024UL * 1024UL;

enum class SasSectorBadge : uint8_t {
    NO_CARD      = 0,
    VIRGIN_BLANK = 1,   // INIT_AUTH erased 0xFF record (ready for 68K "Obtain Security Access")
    UNCONFIGURED = 2,   // PRE_AUTH seeds awaiting patch, or hollow 0-seed record needing SAS reset
    ACTIVE       = 3    // 0xB1 0x00 POST_AUTH + >=1 solved module seed/key pairs
};

inline SasSectorBadge sasSectorBadge(const SasCardInfo& info) {
    if (info.status == SasCardStatus::NO_BIN) return SasSectorBadge::NO_CARD;
    if (info.status == SasCardStatus::POST_AUTH &&
        info.seedsTotal > 0U && info.seedsPending == 0U && !info.hollowNoSeeds) {
        return SasSectorBadge::ACTIVE;
    }
    if (info.sectorBlank) return SasSectorBadge::VIRGIN_BLANK;
    return SasSectorBadge::UNCONFIGURED;
}

inline const char* sasSectorBadgeText(SasSectorBadge b) {
    switch (b) {
        case SasSectorBadge::ACTIVE:       return "POST_AUTH";
        case SasSectorBadge::VIRGIN_BLANK: return "INIT_AUTH (0xFF)";
        case SasSectorBadge::UNCONFIGURED: return "PRE_AUTH";
        default:                           return "NO CARD";
    }
}

inline const char* sasCardBadgeDetailText(const SasCardInfo& info) {
    if (info.status == SasCardStatus::NO_BIN) return "NO CARD";
    if (info.hollowNoSeeds)                   return "NO SEEDS (RESET)";
    if (info.status == SasCardStatus::POST_AUTH && info.seedsTotal > 0U && info.seedsPending == 0U) {
        return "POST_AUTH ACTIVE";
    }
    if (info.status == SasCardStatus::PRE_AUTH && info.seedsTotal > 0U) {
        return "PRE_AUTH READY";
    }
    if (info.sectorBlank) return "INIT_AUTH (0xFF)";
    return "UNCONFIGURED";
}

inline bool sasCardSizeOk(const SasCardInfo& info) {
    return info.fileSize == SAS_CARD_EXPECTED_BYTES;
}

struct RuntimeVehicleCfg {
    bool       loaded          = false;
    char       vin[18]         = USER_VEHICLE_VIN;
    Icm2Market market          = Icm2Market::US_2006;
    bool       useFahrenheit   = (UI_USE_FAHRENHEIT != 0);
    bool       useImperialMpg  = (UI_USE_IMPERIAL_MPG != 0);
    uint8_t    accFan          = 0U;
    uint8_t    accTempNibble   = 0U;
    uint8_t    accMode         = 0U;
    uint8_t    accAirDist      = 0U;
};

inline bool sasIsValidVin17(const char* v) {
    if (!v) return false;
    for (int i = 0; i < 17; i++) {
        const uint8_t c = static_cast<uint8_t>(v[i]);
        if (c <= 0x20U || c >= 0x7FU) return false;
    }
    return true;
}

// Optional /vehicle_cfg.ini runtime override (caller must NOT hold Spi2Guard if lockSpi==true)
inline void sasLoadRuntimeVehicleCfg(RuntimeVehicleCfg& cfg, bool lockSpi = true) {
    strncpy(cfg.vin, USER_VEHICLE_VIN, 17);
    cfg.vin[17]        = '\0';
    cfg.market         = (UI_USE_FAHRENHEIT != 0) ? Icm2Market::US_2006
                       : ((UI_USE_IMPERIAL_MPG != 0) ? Icm2Market::UK_MIXED : Icm2Market::EU_METRIC);
    cfg.useFahrenheit  = (UI_USE_FAHRENHEIT != 0);
    cfg.useImperialMpg = (UI_USE_IMPERIAL_MPG != 0);
    cfg.accFan         = 0U;
    cfg.accTempNibble  = 0U;
    cfg.accMode        = 0U;
    cfg.accAirDist     = 0U;

    auto parseFile = [&]() {
        if (!SD.exists("/vehicle_cfg.ini")) return;
        File f = SD.open("/vehicle_cfg.ini", FILE_READ);
        if (!f) return;
        char line[96];
        while (f.available()) {
            size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1U);
            line[n] = '\0';
            char* s = line;
            while (*s == ' ' || *s == '\t' || *s == '\r') s++;
            if (*s == '\0' || *s == '#' || *s == ';' || *s == '[') continue;
            char* eq = strchr(s, '=');
            if (!eq) continue;
            *eq = '\0';
            char* k = s;
            char* v = eq + 1;
            for (int i = static_cast<int>(strlen(k)) - 1; i >= 0 && (k[i] == ' ' || k[i] == '\t'); i--) k[i] = '\0';
            while (*v == ' ' || *v == '\t' || *v == '"') v++;
            for (int i = static_cast<int>(strlen(v)) - 1; i >= 0 && (v[i] == ' ' || v[i] == '\t' || v[i] == '\r' || v[i] == '"'); i--) v[i] = '\0';

            if (strcasecmp(k, "vin") == 0 && sasIsValidVin17(v)) {
                memcpy(cfg.vin, v, 17);
                cfg.vin[17] = '\0';
            } else if (strcasecmp(k, "market") == 0) {
                if (strcasecmp(v, "EU") == 0 || strcasecmp(v, "EU_METRIC") == 0 || strcmp(v, "0") == 0) cfg.market = Icm2Market::EU_METRIC;
                else if (strcasecmp(v, "UK") == 0 || strcasecmp(v, "UK_MIXED") == 0 || strcmp(v, "1") == 0) cfg.market = Icm2Market::UK_MIXED;
                else cfg.market = Icm2Market::US_2006;
            } else if (strcasecmp(k, "use_fahrenheit") == 0) {
                cfg.useFahrenheit = (atoi(v) != 0 || strcasecmp(v, "true") == 0);
            } else if (strcasecmp(k, "use_imperial_mpg") == 0) {
                cfg.useImperialMpg = (atoi(v) != 0 || strcasecmp(v, "true") == 0);
            } else if (strcasecmp(k, "acc_fan") == 0) {
                cfg.accFan = static_cast<uint8_t>(atoi(v) & 0x07);
            } else if (strcasecmp(k, "acc_temp") == 0) {
                cfg.accTempNibble = static_cast<uint8_t>(atoi(v) & 0x0F);
            } else if (strcasecmp(k, "acc_mode") == 0) {
                cfg.accMode = static_cast<uint8_t>(atoi(v) & 0x03);
            } else if (strcasecmp(k, "acc_air_dist") == 0) {
                cfg.accAirDist = static_cast<uint8_t>(atoi(v) & 0x03);
            }
        }
        f.close();
        cfg.loaded = true;
    };

    if (lockSpi) {
        Spi2Guard guard(true);
        parseFile();
    } else {
        parseFile();
    }
}

// Persisted across soft-reboot into Tech 2 so REMOVE -> Launch Tech 2 keeps card virgin
inline bool sasGetSkipAutoSeed() {
    Preferences p;
    if (!p.begin("icm2_boot", true)) return false;
    const bool v = (p.getUChar("sas_skip", 0U) != 0U);
    p.end();
    return v;
}

inline void sasSetSkipAutoSeed(bool skip) {
    Preferences p;
    if (p.begin("icm2_boot", false)) {
        p.putUChar("sas_skip", skip ? 1U : 0U);
        p.end();
    }
}

// Must be called while SPI2 mutex is already held (or in single-threaded setup)
inline bool sasFindMasterTech2SourceNoLock(char* outPath, size_t cap) {
    if (!outPath || cap == 0U) return false;
    outPath[0] = '\0';
    static const char* const kMasterCards[] = {
        "/tech2/tech2.bin",
        "/tech2/TECH2.BIN",
        "/tech2/Saab 148.bin",
        "/tech2/saab 148.bin",
        "/tech2/saab.bin",
        "/tech2/card.bin",
        "/Saab 148.bin",
        "/tech2.bin"
    };
    for (size_t i = 0; i < sizeof(kMasterCards) / sizeof(kMasterCards[0]); i++) {
        if (SD.exists(kMasterCards[i])) {
            File f = SD.open(kMasterCards[i], FILE_READ);
            const size_t sz = f ? f.size() : 0U;
            if (f) f.close();
            if (sz >= (8UL * 1024UL * 1024UL)) {
                strncpy(outPath, kMasterCards[i], cap - 1U);
                outPath[cap - 1U] = '\0';
                return true;
            }
        }
    }
    File dir = SD.open("/tech2");
    if (dir && dir.isDirectory()) {
        while (true) {
            File ent = dir.openNextFile();
            if (!ent) break;
            const char* nm = ent.name();
            const size_t sz = ent.size();
            const bool isWork = nm && (strstr(nm, "gunk_tech2_work") != nullptr);
            const bool isBin  = nm && !isWork && (strstr(nm, ".bin") || strstr(nm, ".BIN"));
            if (!ent.isDirectory() && isBin && sz >= (8UL * 1024UL * 1024UL)) {
                strncpy(outPath, ent.path(), cap - 1U);
                outPath[cap - 1U] = '\0';
                ent.close();
                dir.close();
                return true;
            }
            ent.close();
        }
        dir.close();
    }
    return false;
}

// Ensures /tech2/gunk_tech2_work.bin exists by cloning master /tech2/tech2.bin strictly READ-ONLY
inline bool sasEnsureWorkingTech2CardNoLock(char* outWorkPath, size_t cap) {
    if (outWorkPath && cap > 0U) outWorkPath[0] = '\0';
    if (SD.exists(SAS_WORKING_CARD_PATH)) {
        File wf = SD.open(SAS_WORKING_CARD_PATH, FILE_READ);
        const size_t wsz = wf ? wf.size() : 0U;
        if (wf) wf.close();
        if (wsz >= (8UL * 1024UL * 1024UL)) {
            if (outWorkPath && cap > 0U) {
                strncpy(outWorkPath, SAS_WORKING_CARD_PATH, cap - 1U);
                outWorkPath[cap - 1U] = '\0';
            }
            return true;
        }
    }

    char srcPath[64] = "";
    if (!sasFindMasterTech2SourceNoLock(srcPath, sizeof(srcPath))) {
        return false;
    }

    File src = SD.open(srcPath, FILE_READ); // STRICT READ-ONLY ON MASTER IMAGE!
    if (!src) return false;
    const size_t totalSz = src.size();
    if (totalSz < (8UL * 1024UL * 1024UL)) {
        src.close();
        return false;
    }
    if (!SD.exists("/tech2")) {
        (void)SD.mkdir("/tech2");
    }

    const size_t chunkCap = 65536U;
    uint8_t* buf = static_cast<uint8_t*>(malloc(chunkCap));
    if (!buf) {
        src.close();
        return false;
    }

    File dst = SD.open(SAS_WORKING_CARD_PATH, FILE_WRITE);
    if (!dst) {
        free(buf);
        src.close();
        return false;
    }

    size_t copied = 0U;
    bool copyOk = true;
    while (copied < totalSz) {
        const size_t want = ((totalSz - copied) > chunkCap) ? chunkCap : (totalSz - copied);
        if (src.read(buf, want) != want || dst.write(buf, want) != want) {
            copyOk = false;
            break;
        }
        copied += want;
    }
    dst.flush();
    dst.close();
    src.close();
    free(buf);

    if (!copyOk) {
        (void)SD.remove(SAS_WORKING_CARD_PATH);
        return false;
    }
    if (outWorkPath && cap > 0U) {
        strncpy(outWorkPath, SAS_WORKING_CARD_PATH, cap - 1U);
        outWorkPath[cap - 1U] = '\0';
    }
    return true;
}

inline bool sasFindTech2CardPathNoLock(char* outPath, size_t cap) {
    if (!outPath || cap == 0U) return false;
    outPath[0] = '\0';
    static const char* const kKnownCards[] = {
        "/tech2/gunk_tech2_work.bin",
        "/GUNKYstuff/TECH2/gunk_tech2_work.bin",
        "/tech2/Saab 148.bin",
        "/tech2/saab 148.bin",
        "/tech2/tech2.bin",
        "/tech2/TECH2.BIN",
        "/tech2/saab.bin",
        "/tech2/card.bin",
        "/Saab 148.bin",
        "/tech2.bin"
    };
    for (size_t i = 0; i < sizeof(kKnownCards) / sizeof(kKnownCards[0]); i++) {
        if (SD.exists(kKnownCards[i])) {
            File f = SD.open(kKnownCards[i], FILE_READ);
            const size_t sz = f ? f.size() : 0U;
            if (f) f.close();
            if (sz >= (8UL * 1024UL * 1024UL)) {
                strncpy(outPath, kKnownCards[i], cap - 1U);
                outPath[cap - 1U] = '\0';
                return true;
            }
        }
    }
    File dir = SD.open("/tech2");
    if (dir && dir.isDirectory()) {
        while (true) {
            File ent = dir.openNextFile();
            if (!ent) break;
            const char* nm = ent.name();
            const size_t sz = ent.size();
            const bool isBin = nm && (strstr(nm, ".bin") || strstr(nm, ".BIN"));
            if (!ent.isDirectory() && isBin && sz >= (8UL * 1024UL * 1024UL)) {
                strncpy(outPath, ent.path(), cap - 1U);
                outPath[cap - 1U] = '\0';
                ent.close();
                dir.close();
                return true;
            }
            ent.close();
        }
        dir.close();
    }
    return false;
}

// Resolve active vehicle VIN: /icm2_eeprom.bin if non-blank -> /vehicle_cfg.ini -> snapVin -> USER_VEHICLE_VIN
inline void sasResolveActiveVehicleVinNoLock(char outVin[18], const char* snapVin = nullptr) {
    
    RuntimeVehicleCfg rcfg{};
    sasLoadRuntimeVehicleCfg(rcfg, false);
    if (rcfg.loaded && sasIsValidVin17(rcfg.vin)) {
        memcpy(outVin, rcfg.vin, 17);
        outVin[17] = '\0';
        return;
    }
    if (snapVin && sasIsValidVin17(snapVin)) {
        memcpy(outVin, snapVin, 17);
        outVin[17] = '\0';
        return;
    }
    snprintf(outVin, 18U, "%s", USER_VEHICLE_VIN);
}

inline void sasParseSsaBuffer(const uint8_t ssa[SsaRecordFmt::SSA_LEN], SasCardInfo& out) {
    out.sectorBlank   = true;
    out.hollowNoSeeds = false;
    for (size_t i = 0U; i < SsaRecordFmt::SSA_LEN; i++) {
        if (ssa[i] != 0xFFU) { out.sectorBlank = false; break; }
    }
    const uint8_t idByte = ssa[0x00];
    const uint8_t stByte = ssa[0x01];

    bool serialPrintable = true;
    for (int i = 0; i < 10; i++) {
        const uint8_t c = ssa[0x02 + i];
        if (c < 0x20U || c >= 0x7FU) { serialPrintable = false; break; }
        out.tisSerial[i] = static_cast<char>(c);
    }
    if (serialPrintable) out.tisSerial[10] = '\0';
    else                 strcpy(out.tisSerial, "----------");
    const bool tisSerialOk = SsaRecordFmt::isValidTisSerial(ssa + 0x02U);

    // Inspect all 51 8-byte SeedTuples @ 0x0132..0x02C9: [uint32_be algo_id][uint16_be seed][uint16_be key]
    out.seedsTotal   = 0U;
    out.seedsSolved  = 0U;
    out.seedsPending = 0U;
    for (uint8_t i = 0U; i < 51U; i++) {
        const uint8_t* st = ssa + 0x132U + (i * 8U);
        if (!SsaRecordFmt::isValidSeedSlot(st)) continue;
        out.seedsTotal++;
        const uint16_t algo16 = static_cast<uint16_t>((static_cast<uint16_t>(st[2]) << 8) | st[3]);
        const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(st[4]) << 8) | st[5]);
        const uint16_t key16  = static_cast<uint16_t>((static_cast<uint16_t>(st[6]) << 8) | st[7]);
        bool slotSolved = (idByte == 0xB1U && stByte == 0x00U && tisSerialOk &&
                           seed16 != 0x0000U && seed16 != 0xFFFFU &&
                           key16 != 0x0000U && key16 != 0xFFFFU);
        if (slotSolved && SsaRecordFmt::isBuiltin68kAlgo(algo16)) {
            slotSolved = SsaRecordFmt::isBuiltin68kSolved(seed16, algo16, key16);
        }
        if (slotSolved) {
            out.seedsSolved++;
        } else {
            out.seedsPending++;
        }
    }

    // Extract first populated VINTuple across all 11 26-byte slots @ 0x0014..0x0131
    auto extractCode4 = [](const uint8_t* p, char dst[5]) {
        for (int i = 0; i < 4; i++) {
            if (p[i] == 0xFFU || p[i] < 0x20U || p[i] >= 0x7FU) {
                strcpy(dst, "----");
                return;
            }
            dst[i] = static_cast<char>(p[i]);
        }
        dst[4] = '\0';
    };
    strcpy(out.vin,   "NONE");
    strcpy(out.code1, "----");
    strcpy(out.code2, "----");
    for (uint8_t i = 0U; i < 11U; i++) {
        const uint8_t* slot = ssa + 0x14U + (i * 26U);
        if (SsaRecordFmt::isValidVinSlot(slot)) {
            memcpy(out.vin, slot, 17U);
            out.vin[17] = '\0';
            extractCode4(slot + 18U, out.code1);
            extractCode4(slot + 22U, out.code2);
            break;
        }
    }

    if (idByte != 0xB1U) {
        out.dbVersion     = 0U;
        out.freeShotsRaw  = 0U;
        out.freeShotsLeft = 0U;
        // If module seeds are already present at 0x0132, treat as PRE_AUTH awaiting authorization; else INIT_AUTH.
        out.status        = (out.seedsTotal > 0U) ? SasCardStatus::PRE_AUTH : SasCardStatus::INIT_AUTH;
        return;
    }

    out.dbVersion     = static_cast<uint16_t>((static_cast<uint16_t>(ssa[0x0C]) << 8) | ssa[0x0D]);
    out.freeShotsRaw  = (static_cast<uint32_t>(ssa[0x0E]) << 24) |
                        (static_cast<uint32_t>(ssa[0x0F]) << 16) |
                        (static_cast<uint32_t>(ssa[0x10]) << 8)  |
                        static_cast<uint32_t>(ssa[0x11]);
    out.freeShotsLeft = static_cast<uint8_t>(__builtin_popcount(out.freeShotsRaw & 0x0000FFFFUL));

    if (out.seedsTotal == 0U) {
        // Hollow 0xB1 record with empty 0x0132..0x02C9 (e.g. broken SDCARD.bin) -> NEVER report POST_AUTH!
        out.hollowNoSeeds = true;
        out.status        = SasCardStatus::INIT_AUTH;
        return;
    }

    out.status = (stByte == 0x00U && tisSerialOk && sasIsValidVin17(out.vin) && out.seedsPending == 0U)
                     ? SasCardStatus::POST_AUTH
                     : SasCardStatus::PRE_AUTH;
}

inline bool sasInspectCardNoLock(SasCardInfo& out, const char* explicitPath = nullptr) {
    out = SasCardInfo{};
    if (explicitPath && explicitPath[0]) {
        strncpy(out.cardPath, explicitPath, sizeof(out.cardPath) - 1U);
    } else if (!sasFindTech2CardPathNoLock(out.cardPath, sizeof(out.cardPath))) {
        return false;
    }
    const char* slash = strrchr(out.cardPath, '/');
    strncpy(out.cardName, slash ? (slash + 1) : out.cardPath, sizeof(out.cardName) - 1U);
    out.cardName[sizeof(out.cardName) - 1U] = '\0';

    File f = SD.open(out.cardPath, FILE_READ);
    out.fileSize = f ? static_cast<uint32_t>(f.size()) : 0U;
    if (!f || f.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (f) f.close();
        out.status = SasCardStatus::NO_BIN;
        return false;
    }
    uint8_t ssa[SsaRecordFmt::SSA_LEN];
    f.seek(SsaRecordFmt::SSA_OFFSET);
    const size_t got = f.read(ssa, sizeof(ssa));
    f.close();
    if (got != sizeof(ssa)) {
        out.status = SasCardStatus::NO_BIN;
        return false;
    }
    sasParseSsaBuffer(ssa, out);
    return true;
}

inline bool sasInspectCard(SasCardInfo& out, const char* explicitPath = nullptr) {
#ifndef SAS_HOST_TEST
    (void)sdEnsureMounted();
#endif
    Spi2Guard guard(true);
    return sasInspectCardNoLock(out, explicitPath);
}

// Fresh-handle read-back of the 714-byte SSA record (used to verify every "r+" write)
inline bool sasReadSsaNoLock(const char* cardPath, uint8_t out[SsaRecordFmt::SSA_LEN]) {
    if (!cardPath || !cardPath[0]) return false;
    File f = SD.open(cardPath, FILE_READ);
    if (!f || f.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (f) f.close();
        return false;
    }
    f.seek(SsaRecordFmt::SSA_OFFSET);
    const size_t got = f.read(out, SsaRecordFmt::SSA_LEN);
    f.close();
    return got == SsaRecordFmt::SSA_LEN;
}


struct SasBackupEntry {
    char          fullPath[88]  = "";
    char          fileName[48]  = "";
    SasCardStatus status        = SasCardStatus::INIT_AUTH;
    bool          sectorBlank   = false;
    bool          hollowNoSeeds = false;
    bool          isRollback    = false;
    char          vin[18]       = "NONE";
    uint16_t      modelYear     = 0U;
    char          dateStr[20]   = "";
    char          code1[5]      = "----";
    char          code2[5]      = "----";
    uint8_t       seedsSolved   = 0U;
    uint8_t       seedsTotal    = 0U;
    uint8_t       seedsPending  = 0U;
    uint8_t       freeShotsLeft = 0U;
};

inline void sasEnsureBackupDirNoLock() {
    if (!SD.exists(SEC_VAULT_DIR))  SD.mkdir(SEC_VAULT_DIR);
    if (!SD.exists(SAS_BACKUP_DIR)) SD.mkdir(SAS_BACKUP_DIR);
}

inline bool sasIsSsaExtension(const char* name) {
    if (!name) return false;
    const size_t n = strlen(name);
    if (n <= 4U) return false;
    const char* ext = name + n - 4U;
    return (strcasecmp(ext, ".ssa") == 0) || (strcasecmp(ext, ".bin") == 0);
}

inline void sasFormatWallTimestamp(char* outTs, size_t cap) {
    if (!outTs || cap == 0U) return;
    const time_t nowT = time(nullptr);
    struct tm tmBuf{};
    if (nowT >= 1700000000 && localtime_r(&nowT, &tmBuf) != nullptr && (tmBuf.tm_year + 1900) >= 2024) {
        snprintf(outTs, cap, "%04d%02d%02d_%02d%02d%02d",
                 tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                 tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
    } else {
        const uint32_t s = static_cast<uint32_t>(millis() / 1000UL);
        snprintf(outTs, cap, "00000000_%06lu", static_cast<unsigned long>(s % 1000000UL));
    }
}

inline void sasExtractDateDisplayFromNameOrMtime(const char* baseName, time_t mtime, char* outDate, size_t cap) {
    if (!outDate || cap == 0U) return;
    outDate[0] = '\0';
    if (baseName) {
        const size_t n = strlen(baseName);
        for (size_t i = 0U; i + 15U <= n; ++i) {
            bool digitsOk = (baseName[i + 8U] == '_');
            for (size_t k = 0U; digitsOk && k < 15U; ++k) {
                if (k == 8U) continue;
                const char c = baseName[i + k];
                if (c < '0' || c > '9') digitsOk = false;
            }
            if (digitsOk && !(baseName[i] == '0' && baseName[i + 1] == '0')) {
                snprintf(outDate, cap, "%.4s-%.2s-%.2s %.2s:%.2s",
                         baseName + i, baseName + i + 4U, baseName + i + 6U,
                         baseName + i + 9U, baseName + i + 11U);
                return;
            }
        }
    }
    struct tm tmBuf{};
    if (mtime >= 1577836800 && localtime_r(&mtime, &tmBuf) != nullptr && (tmBuf.tm_year + 1900) >= 2020) {
        snprintf(outDate, cap, "%04d-%02d-%02d %02d:%02d",
                 tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                 tmBuf.tm_hour, tmBuf.tm_min);
        return;
    }
    snprintf(outDate, cap, "SAVED BACKUP");
}

inline void sasSanitizeBackupName(const char* inName, char* outName, size_t cap) {
    if (!outName || cap == 0U) return;
    outName[0] = '\0';
    if (!inName || !inName[0]) return;
    const char* base = strrchr(inName, '/');
    base = base ? (base + 1) : inName;
    size_t j = 0U;
    for (size_t i = 0U; base[i] != '\0' && (j + 1U) < cap; ++i) {
        const char c = base[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        outName[j++] = ok ? c : '_';
    }
    outName[j] = '\0';
    if (!sasIsSsaExtension(outName) && (j + 5U) < cap) {
        memcpy(outName + j, ".ssa", 5U);
    }
}

inline void sasBuildAutoBackupName(const SasCardInfo& info, char* outName, size_t cap) {
    if (!outName || cap == 0U) return;
    char ts[20];
    sasFormatWallTimestamp(ts, sizeof(ts));
    if (sasIsValidVin17(info.vin)) {
        snprintf(outName, cap, "%s_%s.ssa", info.vin, ts);
    } else {
        snprintf(outName, cap, "CARD_%s.ssa", ts);
    }
}

inline bool sasWriteBackupBufferNoLock(const uint8_t ssa[SsaRecordFmt::SSA_LEN], const char* fileName) {
    char clean[48];
    sasSanitizeBackupName(fileName, clean, sizeof(clean));
    if (!clean[0]) return false;

    sasEnsureBackupDirNoLock();
    char fullPath[96];
    snprintf(fullPath, sizeof(fullPath), "%s/%s", SAS_BACKUP_DIR, clean);

    File wf = SD.open(fullPath, FILE_WRITE);
    if (!wf) return false;
    const size_t wr = wf.write(ssa, SsaRecordFmt::SSA_LEN);
    wf.flush();
    wf.close();
    if (wr != SsaRecordFmt::SSA_LEN) return false;

    File rf = SD.open(fullPath, FILE_READ);
    if (!rf || rf.size() != SsaRecordFmt::SSA_LEN) {
        if (rf) rf.close();
        return false;
    }
    uint8_t rb[SsaRecordFmt::SSA_LEN];
    const size_t rd = rf.read(rb, sizeof(rb));
    rf.close();
    return (rd == sizeof(rb)) && (memcmp(rb, ssa, sizeof(rb)) == 0);
}

inline bool sasBackupSsaNoLock(const char* explicitFileName,
                               char* outSavedName, size_t savedCap,
                               char* msgOut, size_t msgCap,
                               const char* explicitCardPath = nullptr) {
    if (outSavedName && savedCap) outSavedName[0] = '\0';

    char cardPath[64] = "";
    if (explicitCardPath && explicitCardPath[0]) {
        strncpy(cardPath, explicitCardPath, sizeof(cardPath) - 1U);
    } else if (!sasFindTech2CardPathNoLock(cardPath, sizeof(cardPath))) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO 32 MB CARD ON SD");
        return false;
    }

    uint8_t ssa[SsaRecordFmt::SSA_LEN];
    if (!sasReadSsaNoLock(cardPath, ssa)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SSA READ @FE0000 FAILED");
        return false;
    }

    SasCardInfo info{};
    sasParseSsaBuffer(ssa, info);
    if (!secVaultIsSsaAuthorized(ssa) || info.status != SasCardStatus::POST_AUTH ||
        info.seedsSolved == 0U || info.seedsPending > 0U || info.sectorBlank || info.hollowNoSeeds) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO VALID SECURITY ACCESS ON 32 MB CARD");
        return false;
    }

    char targetName[48];
    if (explicitFileName && explicitFileName[0]) {
        sasSanitizeBackupName(explicitFileName, targetName, sizeof(targetName));
    } else {
        sasBuildAutoBackupName(info, targetName, sizeof(targetName));
    }

    if (!sasWriteBackupBufferNoLock(ssa, targetName)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SSA BACKUP WRITE FAILED");
        return false;
    }

    // Auto-seed golden_master.ssa the first time a verified POST_AUTH SSA block is backed up
    if ((!explicitFileName || !explicitFileName[0]) &&
        info.status == SasCardStatus::POST_AUTH && info.seedsTotal > 0U &&
        info.seedsPending == 0U && !info.hollowNoSeeds) {
        char goldenPath[96];
        snprintf(goldenPath, sizeof(goldenPath), "%s/%s", SAS_BACKUP_DIR, SAS_BACKUP_GOLDEN_NAME);
        if (!SD.exists(goldenPath)) {
            (void)sasWriteBackupBufferNoLock(ssa, SAS_BACKUP_GOLDEN_NAME);
        }
    }

    if (outSavedName && savedCap) {
        strncpy(outSavedName, targetName, savedCap - 1U);
        outSavedName[savedCap - 1U] = '\0';
    }
    if (msgOut && msgCap) {
        snprintf(msgOut, msgCap, "SAVED %s", targetName);
    }
    return true;
}

inline bool sasBackupSsa(const char* explicitFileName,
                         char* outSavedName, size_t savedCap,
                         char* msgOut, size_t msgCap) {
#ifndef SAS_HOST_TEST
    (void)sdEnsureMounted();
#endif
    Spi2Guard guard(true);
    return sasBackupSsaNoLock(explicitFileName, outSavedName, savedCap, msgOut, msgCap, nullptr);
}

inline size_t sasListBackupsNoLock(SasBackupEntry* outList, size_t maxEntries) {
    if (!outList || maxEntries == 0U) return 0U;
    sasEnsureBackupDirNoLock();

    static const char* const kDirs[2] = { SAS_BACKUP_DIR, SAS_LEGACY_BACKUP_DIR };
    size_t count = 0U;
    for (size_t dIdx = 0U; dIdx < 2U && count < maxEntries; ++dIdx) {
        const char* dirPath = kDirs[dIdx];
        if (!SD.exists(dirPath)) continue;
        File dir = SD.open(dirPath);
        if (!dir || !dir.isDirectory()) {
            if (dir) dir.close();
            continue;
        }
        while (count < maxEntries) {
            File ent = dir.openNextFile();
            if (!ent) break;
            const bool isDir = ent.isDirectory();
            const size_t sz  = ent.size();
            const char* rawN = ent.name();
            const char* base = rawN ? strrchr(rawN, '/') : nullptr;
            base = base ? (base + 1) : rawN;
            if (!isDir && base && sasIsSsaExtension(base) && sz == SsaRecordFmt::SSA_LEN) {
                bool dupName = false;
                for (size_t k = 0U; k < count; ++k) {
                    if (strcasecmp(outList[k].fileName, base) == 0) {
                        dupName = true;
                        break;
                    }
                }
                if (!dupName) {
                    uint8_t ssa[SsaRecordFmt::SSA_LEN];
                    const time_t mtime = ent.getLastWrite();
                    if (ent.read(ssa, sizeof(ssa)) == sizeof(ssa)) {
                        SasCardInfo parsed{};
                        sasParseSsaBuffer(ssa, parsed);
                        SasBackupEntry& dst = outList[count++];
                        dst = SasBackupEntry{};
                        snprintf(dst.fullPath, sizeof(dst.fullPath), "%s/%s", dirPath, base);
                        strncpy(dst.fileName, base, sizeof(dst.fileName) - 1U);
                        dst.fileName[sizeof(dst.fileName) - 1U] = '\0';
                        dst.status        = parsed.status;
                        dst.sectorBlank   = parsed.sectorBlank;
                        dst.hollowNoSeeds = parsed.hollowNoSeeds;
                        dst.isRollback    = (strncasecmp(base, "ROLLBACK_", 9U) == 0) ||
                                            (strcasecmp(base, SAS_BACKUP_PRE_VIRGIN_NAME) == 0);
                        memcpy(dst.vin, parsed.vin, sizeof(dst.vin));
                        dst.modelYear = sasIsValidVin17(parsed.vin) ? secDecodeSaabVinYear(parsed.vin[9]) : 0U;
                        sasExtractDateDisplayFromNameOrMtime(base, mtime, dst.dateStr, sizeof(dst.dateStr));
                        memcpy(dst.code1, parsed.code1, sizeof(dst.code1));
                        memcpy(dst.code2, parsed.code2, sizeof(dst.code2));
                        dst.seedsSolved   = parsed.seedsSolved;
                        dst.seedsTotal    = parsed.seedsTotal;
                        dst.seedsPending  = parsed.seedsPending;
                        dst.freeShotsLeft = parsed.freeShotsLeft;
                    }
                }
            }
            ent.close();
        }
        dir.close();
    }

    // Sort priority: active vehicle backups newest/alphabetical first -> golden_master -> rollbacks last
    auto rankOf = [](const SasBackupEntry& e) -> int {
        if (strcasecmp(e.fileName, SAS_BACKUP_GOLDEN_NAME) == 0) return 1;
        if (e.isRollback)                                        return 2;
        return 0;
    };
    for (size_t i = 0U; i + 1U < count; ++i) {
        for (size_t j = i + 1U; j < count; ++j) {
            const int ri = rankOf(outList[i]);
            const int rj = rankOf(outList[j]);
            const bool swapIt = (rj < ri) ||
                                (rj == ri && strcmp(outList[j].dateStr, outList[i].dateStr) > 0) ||
                                (rj == ri && strcmp(outList[j].dateStr, outList[i].dateStr) == 0 &&
                                 strcasecmp(outList[j].fileName, outList[i].fileName) < 0);
            if (swapIt) {
                SasBackupEntry tmp = outList[i];
                outList[i] = outList[j];
                outList[j] = tmp;
            }
        }
    }
    return count;
}

inline size_t sasListBackups(SasBackupEntry* outList, size_t maxEntries) {
#ifndef SAS_HOST_TEST
    (void)sdEnsureMounted();
#endif
    Spi2Guard guard(true);
    return sasListBackupsNoLock(outList, maxEntries);
}

inline bool sasRestoreSsaNoLock(const char* backupFileOrPath,
                                SasCardInfo& outInfo,
                                char* msgOut, size_t msgCap,
                                const char* explicitCardPath = nullptr) {
    if (!backupFileOrPath || !backupFileOrPath[0]) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "INVALID BACKUP PATH");
        return false;
    }

    char backupPath[96] = "";
    char clean[48] = "";
    if (backupFileOrPath[0] == '/') {
        strncpy(backupPath, backupFileOrPath, sizeof(backupPath) - 1U);
        const char* sl = strrchr(backupPath, '/');
        strncpy(clean, sl ? (sl + 1) : backupPath, sizeof(clean) - 1U);
    } else {
        sasSanitizeBackupName(backupFileOrPath, clean, sizeof(clean));
        if (!clean[0]) {
            if (msgOut && msgCap) snprintf(msgOut, msgCap, "INVALID .SSA FILENAME");
            return false;
        }
        snprintf(backupPath, sizeof(backupPath), "%s/%s", SAS_BACKUP_DIR, clean);
        if (!SD.exists(backupPath)) {
            snprintf(backupPath, sizeof(backupPath), "%s/%s", SAS_LEGACY_BACKUP_DIR, clean);
        }
    }
    if (!SD.exists(backupPath)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "BACKUP NOT FOUND");
        return false;
    }

    File bf = SD.open(backupPath, FILE_READ);
    if (!bf || bf.size() != SsaRecordFmt::SSA_LEN) {
        if (bf) bf.close();
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "BAD BACKUP SIZE (NEED 714B)");
        return false;
    }
    uint8_t ssa[SsaRecordFmt::SSA_LEN];
    const size_t rd = bf.read(ssa, sizeof(ssa));
    bf.close();
    if (rd != sizeof(ssa)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "BACKUP READ FAILED");
        return false;
    }

    char cardPath[64] = "";
    if (explicitCardPath && explicitCardPath[0]) {
        strncpy(cardPath, explicitCardPath, sizeof(cardPath) - 1U);
    } else if (!sasEnsureWorkingTech2CardNoLock(cardPath, sizeof(cardPath))) {
        outInfo = SasCardInfo{};
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO 32 MB CARD ON SD");
        return false;
    }

    // Auto-save rollback copy of tech2.bin's current non-blank SAS sector before overwriting
    {
        uint8_t curSsa[SsaRecordFmt::SSA_LEN];
        if (sasReadSsaNoLock(cardPath, curSsa) && memcmp(curSsa, ssa, sizeof(ssa)) != 0) {
            SasCardInfo curInfo{};
            sasParseSsaBuffer(curSsa, curInfo);
            if (!curInfo.sectorBlank) {
                char ts[20];
                sasFormatWallTimestamp(ts, sizeof(ts));
                char rbName[48];
                if (sasIsValidVin17(curInfo.vin)) {
                    snprintf(rbName, sizeof(rbName), "ROLLBACK_%.17s_%s.ssa", curInfo.vin, ts);
                } else {
                    snprintf(rbName, sizeof(rbName), "ROLLBACK_CARD_%s.ssa", ts);
                }
                (void)sasWriteBackupBufferNoLock(curSsa, rbName);
            }
        }
    }

    File cf = SD.open(cardPath, "r+");
    if (!cf || cf.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (cf) cf.close();
        sasInspectCardNoLock(outInfo, cardPath);
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "68K CARD OPEN r+ FAILED");
        return false;
    }

    cf.seek(SsaRecordFmt::SSA_OFFSET);
    const size_t wr = cf.write(ssa, sizeof(ssa));
    cf.flush();
    cf.close();

    if (SD.exists("/tech2/ssa_nvram.bin")) {
        SD.remove("/tech2/ssa_nvram.bin");
    }

    uint8_t rb[SsaRecordFmt::SSA_LEN];
    const bool verified = (wr == sizeof(ssa)) &&
                          sasReadSsaNoLock(cardPath, rb) &&
                          (memcmp(rb, ssa, sizeof(ssa)) == 0);
    sasInspectCardNoLock(outInfo, cardPath);
    sasSetSkipAutoSeed(outInfo.sectorBlank);

    // Regenerate /SECURITY/sec_vault.bin immediately from updated tech2.bin
    SecVaultStatus vst{};
    const bool vaultOk = verified && secVaultSyncFromTech2NoLock(vst, cardPath);

    if (msgOut && msgCap) {
        if (!verified) {
            snprintf(msgOut, msgCap, (wr != sizeof(ssa)) ? "WRITE FAILED" : "VERIFY FAILED");
        } else if (vaultOk) {
            snprintf(msgOut, msgCap, "LOADED %s -> VAULT READY", outInfo.vin);
        } else {
            snprintf(msgOut, msgCap, "LOADED %s (NO SAS VAULT)", clean);
        }
    }
    return verified;
}

inline bool sasRestoreSsa(const char* backupFileName,
                          SasCardInfo& outInfo,
                          char* msgOut, size_t msgCap) {
#ifndef SAS_HOST_TEST
    (void)sdEnsureMounted();
#endif
    Spi2Guard guard(true);
    return sasRestoreSsaNoLock(backupFileName, outInfo, msgOut, msgCap, nullptr);
}

// RESET SAS RECORD / REMOVE flow: automatically saves /SECURITY/BACKUPS/pre_reset_sas_last.ssa if the active
// 714-byte SSA block is non-blank, then restores ONLY 0x00FE0000..0x00FE02C9 to erased-flash (0xFF)
// via "r+", invalidates /tech2/ssa_nvram.bin, and read-back verifies all 714 bytes == 0xFF.
inline bool sasRemoveAccessNoLock(SasCardInfo& outInfo, char* msgOut, size_t msgCap,
                                  const char* explicitPath = nullptr) {
    char cardPath[64] = "";
    if (explicitPath && explicitPath[0]) {
        strncpy(cardPath, explicitPath, sizeof(cardPath) - 1U);
    } else if (!sasEnsureWorkingTech2CardNoLock(cardPath, sizeof(cardPath))) {
        outInfo = SasCardInfo{};
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO 32 MB CARD ON SD");
        return false;
    }

    // Auto-save safety snapshot before wiping a non-blank (POST_AUTH / PRE_AUTH / HOLLOW) SSA block
    bool savedSafety = false;
    {
        uint8_t curSsa[SsaRecordFmt::SSA_LEN];
        if (sasReadSsaNoLock(cardPath, curSsa)) {
            SasCardInfo preInfo{};
            sasParseSsaBuffer(curSsa, preInfo);
            if (!preInfo.sectorBlank) {
                savedSafety = sasWriteBackupBufferNoLock(curSsa, SAS_BACKUP_PRE_VIRGIN_NAME);
            }
        }
    }

    File f = SD.open(cardPath, "r+");
    if (!f || f.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (f) f.close();
        sasInspectCardNoLock(outInfo, cardPath);
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "CARD OPEN r+ FAILED");
        return false;
    }

    uint8_t ff[SsaRecordFmt::SSA_LEN];
    memset(ff, 0xFF, sizeof(ff));
    f.seek(SsaRecordFmt::SSA_OFFSET);
    const size_t wr = f.write(ff, sizeof(ff));
    f.flush();
    f.close();

    if (SD.exists("/tech2/ssa_nvram.bin")) {
        SD.remove("/tech2/ssa_nvram.bin");
    }
    secVaultInvalidateCache();
    if (SD.exists(SEC_VAULT_PATH)) {
        SD.remove(SEC_VAULT_PATH);
    }

    sasSetSkipAutoSeed(true);
    bool verified = false;
    if (wr == sizeof(ff)) {
        uint8_t rb[SsaRecordFmt::SSA_LEN];
        verified = sasReadSsaNoLock(cardPath, rb) && (memcmp(rb, ff, sizeof(ff)) == 0);
    }
    sasInspectCardNoLock(outInfo, cardPath);
    if (msgOut && msgCap) {
        if (wr != sizeof(ff)) {
            snprintf(msgOut, msgCap, "SAS RESET WRITE FAILED");
        } else if (!verified) {
            snprintf(msgOut, msgCap, "SAS RESET VERIFY FAILED");
        } else if (savedSafety) {
            snprintf(msgOut, msgCap, "SAS RECORD RESET (UNDO SAVED)");
        } else {
            snprintf(msgOut, msgCap, "SAS RECORD RESET: 714B @FE0000 = 0xFF");
        }
    }
    return verified;
}

inline bool sasRemoveAccess(SasCardInfo& outInfo, char* msgOut, size_t msgCap) {
#ifndef SAS_HOST_TEST
    (void)sdEnsureMounted();
#endif
    Spi2Guard guard(true);
    return sasRemoveAccessNoLock(outInfo, msgOut, msgCap, nullptr);
}
