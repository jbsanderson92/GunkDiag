// =============================================================================
// sd_auto_organizer.cpp - /GUNKYstuff Automatic Boot MicroSD Organizer (v2.3)
// =============================================================================

#include "sd_auto_organizer.h"

#include <Arduino.h>
#include <ctype.h>
#include <esp_task_wdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "board_hal.h"
#include "display_hw.h"
#include "sd_compat.h"
#include "shared_state.h"

namespace {

static constexpr uint32_t kTech2CardBytes  = 33554432UL; // 32 MiB PCMCIA linear flash
static constexpr uint32_t kTech2EpromBytes = 262144UL;   // 256 KiB M68K boot EPROM
static constexpr uint32_t kTrionic8Bytes   = 1048576UL;  // 1 MiB Trionic 8
static constexpr uint32_t kTrionic7Bytes   = 524288UL;   // 512 KiB Trionic 7
static constexpr size_t   kCrcWindowBytes  = 16384U;     // 16 KiB head + 16 KiB tail CRC window

static const char* const kMasterDirs[] = {
    GUNK_SD_ROOT_DIR,
    GUNK_SD_TECH2_DIR,
    GUNK_SD_SECURITY_DIR,
    GUNK_SD_SECURITY_BAK_DIR,
    GUNK_SD_FLASHER_DIR,
    GUNK_SD_FLASHER_LOG_DIR,
    GUNK_SD_FLASHER_DUMP_DIR,
    GUNK_SD_FLASHER_BAK_DIR,
    GUNK_SD_TCM_TUNES_DIR,
    GUNK_SD_TCM_BAK_DIR,
    GUNK_SD_ECU_TUNES_DIR,
    GUNK_SD_WIS_DIR,
    GUNK_SD_DOOM_DIR,
    GUNK_SD_DOOM_SAVES_DIR,
    GUNK_SD_ROMS_DIR,
    GUNK_SD_SAVES_DIR,
    GUNK_SD_TOMB_DIR,
    GUNK_SD_TOMB_DATA_DIR,
    GUNK_SD_TOMB_CACHE_DIR,
    GUNK_SD_TOMB_SAVES_DIR,
    GUNK_SD_MICROTHEFT_DIR,
};

uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    uint32_t c = ~crc;
    for (size_t i = 0U; i < len; ++i) {
        c ^= data[i];
        for (uint8_t b = 0U; b < 8U; ++b) {
            c = (c >> 1) ^ (0xEDB88320UL & (-(int32_t)(c & 1UL)));
        }
    }
    return ~c;
}

void feedWdtSafe() {
    yield();
}

void ensureParentDirs(const char* fullPath) {
    if (!fullPath || fullPath[0] != '/') return;
    char tmp[192];
    strncpy(tmp, fullPath, sizeof(tmp) - 1U);
    tmp[sizeof(tmp) - 1U] = '\0';
    for (char* p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (tmp[0] && !SD_MMC.exists(tmp)) {
                SD_MMC.mkdir(tmp);
            }
            *p = '/';
        }
    }
}

bool computeHeadTailCrc(const char* path, uint32_t& outSize, uint32_t& outHeadCrc, uint32_t& outTailCrc) {
    outSize    = 0UL;
    outHeadCrc = 0UL;
    outTailCrc = 0UL;
    File f = SD_MMC.open(path, FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        return false;
    }
    const uint32_t fsz = static_cast<uint32_t>(f.size());
    outSize = fsz;
    if (fsz == 0UL) {
        f.close();
        return true;
    }

    uint8_t buf[1024];
    const uint32_t headWant = (fsz < kCrcWindowBytes) ? fsz : static_cast<uint32_t>(kCrcWindowBytes);
    uint32_t rem = headWant;
    uint32_t hcrc = 0UL;
    while (rem > 0UL) {
        const size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : static_cast<size_t>(rem);
        const size_t got   = f.read(buf, chunk);
        if (got == 0U) break;
        hcrc = crc32Update(hcrc, buf, got);
        rem -= static_cast<uint32_t>(got);
    }
    outHeadCrc = hcrc;

    if (fsz <= kCrcWindowBytes) {
        outTailCrc = hcrc;
        f.close();
        return true;
    }

    const uint32_t tailStart = fsz - static_cast<uint32_t>(kCrcWindowBytes);
    if (!f.seek(tailStart)) {
        f.close();
        return false;
    }
    rem = static_cast<uint32_t>(kCrcWindowBytes);
    uint32_t tcrc = 0UL;
    while (rem > 0UL) {
        const size_t chunk = (rem > sizeof(buf)) ? sizeof(buf) : static_cast<size_t>(rem);
        const size_t got   = f.read(buf, chunk);
        if (got == 0U) break;
        tcrc = crc32Update(tcrc, buf, got);
        rem -= static_cast<uint32_t>(got);
    }
    outTailCrc = tcrc;
    f.close();
    feedWdtSafe();
    return true;
}

bool endsWithCi(const char* s, const char* suffix) {
    if (!s || !suffix) return false;
    const size_t sl = strlen(s);
    const size_t xl = strlen(suffix);
    return (sl >= xl) && (strcasecmp(s + sl - xl, suffix) == 0);
}

bool startsWithCi(const char* s, const char* prefix) {
    if (!s || !prefix) return false;
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
}

void toUpperAscii(char* s) {
    if (!s) return;
    for (; *s; ++s) {
        *s = static_cast<char>(toupper(static_cast<unsigned char>(*s)));
    }
}

void splitStemExt(const char* leaf, char* stemOut, size_t stemCap, char* extOut, size_t extCap) {
    if (stemOut && stemCap) stemOut[0] = '\0';
    if (extOut && extCap)   extOut[0]  = '\0';
    if (!leaf) return;
    const char* dot = strrchr(leaf, '.');
    if (!dot || dot == leaf) {
        if (stemOut && stemCap) {
            strncpy(stemOut, leaf, stemCap - 1U);
            stemOut[stemCap - 1U] = '\0';
        }
        return;
    }
    const size_t sl = static_cast<size_t>(dot - leaf);
    if (stemOut && stemCap) {
        const size_t n = (sl < (stemCap - 1U)) ? sl : (stemCap - 1U);
        memcpy(stemOut, leaf, n);
        stemOut[n] = '\0';
    }
    if (extOut && extCap) {
        strncpy(extOut, dot, extCap - 1U);
        extOut[extCap - 1U] = '\0';
    }
}

// Strips OS / browser duplicate suffixes from stem:
//   "DOOM - Copy" -> "DOOM", "MAIN_2" -> "MAIN"
bool stripDuplicateSuffixInPlace(char* stem, bool aggressiveUnderscoreDigit) {
    if (!stem || !stem[0]) return false;
    bool changed = false;

    for (int pass = 0; pass < 3; ++pass) {
        size_t len = strlen(stem);
        while (len > 0U && stem[len - 1U] == ' ') {
            stem[--len] = '\0';
            changed = true;
        }
        if (len < 3U) break;

        // 1. Trailing " - Copy" or "_copy"
        if (endsWithCi(stem, " - Copy")) {
            stem[len - 7U] = '\0';
            changed = true;
            continue;
        }
        if (endsWithCi(stem, "_copy")) {
            stem[len - 5U] = '\0';
            changed = true;
            continue;
        }

        // 2. Trailing " (N)" or "(N)" where N is 1..99
        if (stem[len - 1U] == ')') {
            const char* lp = strrchr(stem, '(');
            if (lp && lp > stem && (len - static_cast<size_t>(lp - stem)) <= 5U) {
                bool allDigits = true;
                for (const char* p = lp + 1; p < (stem + len - 1U); ++p) {
                    if (!isdigit(static_cast<unsigned char>(*p))) { allDigits = false; break; }
                }
                if (allDigits && (lp + 1) < (stem + len - 1U)) {
                    size_t cut = static_cast<size_t>(lp - stem);
                    while (cut > 0U && stem[cut - 1U] == ' ') --cut;
                    if (cut >= 2U) {
                        stem[cut] = '\0';
                        changed = true;
                        continue;
                    }
                }
            }
        }

        // 3. Trailing "_N" (1..99 for known/aggressive asset types; 1..9 for general duplicate downloads)
        const char* us = strrchr(stem, '_');
        if (us && us > stem) {
            const char* digits = us + 1;
            const size_t dlen = strlen(digits);
            const size_t maxDigits = aggressiveUnderscoreDigit ? 2U : 1U;
            if (dlen >= 1U && dlen <= maxDigits) {
                bool allDigits = true;
                for (size_t i = 0U; i < dlen; ++i) {
                    if (!isdigit(static_cast<unsigned char>(digits[i]))) { allDigits = false; break; }
                }
                const int val = allDigits ? atoi(digits) : 0;
                const size_t baseLen = static_cast<size_t>(us - stem);
                if (allDigits && val >= 1 && baseLen >= 2U) {
                    // Protect multi-part stems where _1/_2 could be meaningful unless aggressive or known
                    const bool knownStem =
                        aggressiveUnderscoreDigit ||
                        (strncasecmp(stem, "tech2_", 6) == 0) ||
                        (strncasecmp(stem, "eprom_", 6) == 0) ||
                        (strncasecmp(stem, "candi_", 6) == 0) ||
                        (strncasecmp(stem, "dllsecurity_", 12) == 0) ||
                        (strncasecmp(stem, "sec_tables_", 11) == 0) ||
                        (strncasecmp(stem, "sec_vault_", 10) == 0);
                    if (knownStem) {
                        stem[baseLen] = '\0';
                        changed = true;
                        continue;
                    }
                }
            }
        }
        break;
    }
    return changed;
}

bool isTr1AssetStem(const char* cleanStem) {
    if (!cleanStem || !cleanStem[0]) return false;
    if (strcasecmp(cleanStem, "GYM") == 0 ||
        strcasecmp(cleanStem, "TITLE") == 0 ||
        strcasecmp(cleanStem, "TITLEH") == 0 ||
        strcasecmp(cleanStem, "MAIN") == 0) {
        return true;
    }
    if (startsWithCi(cleanStem, "LEVEL") || startsWithCi(cleanStem, "CUT")) {
        return true;
    }
    return false;
}

// Renders a brief boot banner strictly when loose/legacy files are actually being organized.
// Note: Caller already holds Spi2Guard in single-threaded setup(), so never re-lock g_spi2Mutex here.
void maybeShowOrganizingBanner(SdAutoOrganizeSummary& sum, bool allowBanner) {
    if (sum.toastShown) return;
    sum.toastShown = true;
    Serial.println("[GUNKYstuff] Auto-scanning SD card files...");
    if (!allowBanner || !g_displayHw.spriteReady()) return;

    auto& tft = g_displayHw.rawTft();
    tft.fillScreen(0x0841U);
    tft.fillRoundRect(48, 122, 384, 76, 10, 0x10A3U);
    tft.drawRoundRect(48, 122, 384, 76, 10, 0x067AU);
    tft.setTextDatum(MC_DATUM);
    tft.setFont(&fonts::Font2);
    tft.setTextColor(0x07FFU);
    tft.drawString("GUNKYstuff SD ORGANIZER", 240, 146);
    tft.setTextColor(0xFFFFU);
    tft.drawString("Auto-scanning SD card files...", 240, 172);
    if (g_displayHw.currentBacklight() < 90U) {
        g_displayHw.setBacklight(165U);
    }
}

// Safely moves srcPath -> dstPath with ZERO replication and ZERO data loss.
void moveOrDeduplicateFile(const char* srcPath,
                           const char* dstPath,
                           SdAutoOrganizeSummary& sum,
                           bool allowBanner) {
    if (!srcPath || !dstPath || !srcPath[0] || !dstPath[0]) return;
    if (strcmp(srcPath, dstPath) == 0) return;

    // FAT32 case-insensitive same-path rename (e.g. /GUNKYstuff/TOMB/DATA/gym.phd -> GYM.PHD):
    // NEVER treat as two separate files, or SD_MMC.remove(srcPath) would delete the only file!
    if (strcasecmp(srcPath, dstPath) == 0) {
        maybeShowOrganizingBanner(sum, allowBanner);
        char tmpPath[196];
        snprintf(tmpPath, sizeof(tmpPath), "%s.__gunkcase__", srcPath);
        if (SD_MMC.exists(tmpPath)) SD_MMC.remove(tmpPath);
        if (SD_MMC.rename(srcPath, tmpPath)) {
            if (SD_MMC.rename(tmpPath, dstPath)) {
                sum.renamedCount++;
            } else {
                SD_MMC.rename(tmpPath, srcPath);
            }
        }
        return;
    }

    ensureParentDirs(dstPath);

    if (!SD_MMC.exists(dstPath)) {
        maybeShowOrganizingBanner(sum, allowBanner);
        if (SD_MMC.rename(srcPath, dstPath)) {
            sum.movedCount++;
            Serial.printf("[GUNKYstuff] Moved %s -> %s\n", srcPath, dstPath);
        }
        return;
    }

    // Target path already exists at a distinct location: compare exact byte size + head/tail CRC32!
    uint32_t srcSz = 0UL, srcHead = 0UL, srcTail = 0UL;
    uint32_t dstSz = 0UL, dstHead = 0UL, dstTail = 0UL;
    if (!computeHeadTailCrc(srcPath, srcSz, srcHead, srcTail) ||
        !computeHeadTailCrc(dstPath, dstSz, dstHead, dstTail)) {
        return; // Fail-safe: leave both files untouched if read fails
    }

    if (srcSz == dstSz && srcHead == dstHead && srcTail == dstTail) {
        maybeShowOrganizingBanner(sum, allowBanner);
        if (SD_MMC.remove(srcPath)) {
            sum.dedupedCount++;
            Serial.printf("[GUNKYstuff] Removed verified duplicate %s (matches %s, %lu B)\n",
                          srcPath, dstPath, static_cast<unsigned long>(dstSz));
        }
        return;
    }

    // Distinct valid file! Never overwrite dstPath and never delete srcPath.
    // If srcPath is outside /GUNKYstuff/, relocate it under a non-colliding sibling name in dstDir.
    if (!startsWithCi(srcPath, "/GUNKYstuff/")) {
        const char* slash = strrchr(dstPath, '/');
        if (!slash) return;
        char dirPart[144];
        const size_t dl = static_cast<size_t>(slash - dstPath);
        if (dl >= sizeof(dirPart)) return;
        memcpy(dirPart, dstPath, dl);
        dirPart[dl] = '\0';

        char stem[96], ext[24];
        splitStemExt(slash + 1, stem, sizeof(stem), ext, sizeof(ext));
        for (int alt = 1; alt <= 16; ++alt) {
            char altDst[200];
            snprintf(altDst, sizeof(altDst), "%s/%s_alt%d%s", dirPart, stem, alt, ext);
            if (!SD_MMC.exists(altDst)) {
                maybeShowOrganizingBanner(sum, allowBanner);
                if (SD_MMC.rename(srcPath, altDst)) {
                    sum.movedCount++;
                    Serial.printf("[GUNKYstuff] Preserved distinct file %s -> %s\n", srcPath, altDst);
                }
                break;
            }
        }
    }
}

// Classifies a single loose or in-folder file into its canonical /GUNKYstuff/... path.
// Returns true when outDst receives a canonical target path.
bool classifyFileToGunkyTarget(const char* srcDir,
                               const char* leaf,
                               uint32_t fileSize,
                               char* outDst,
                               size_t dstCap) {
    if (!leaf || !leaf[0] || leaf[0] == '.' || strncmp(leaf, "._", 2) == 0 || !outDst || dstCap == 0U) {
        return false;
    }
    outDst[0] = '\0';

    // Keep root handheld runtime config markers intact in root
    if (strcasecmp(srcDir, "/") == 0) {
        if (strcasecmp(leaf, "vehicle_cfg.ini") == 0 ||
            strcasecmp(leaf, "icm2_eeprom.bin") == 0 ||
            strcasecmp(leaf, "READY.TXT") == 0 ||
            strcasecmp(leaf, "VAULT.BIN") == 0) {
            return false;
        }
    }

    char stem[96];
    char ext[24];
    splitStemExt(leaf, stem, sizeof(stem), ext, sizeof(ext));

    const bool isTombExt =
        (strcasecmp(ext, ".phd") == 0) ||
        (strcasecmp(ext, ".pcx") == 0 && startsWithCi(stem, "TITLEH")) ||
        (strcasecmp(ext, ".sfx") == 0 && startsWithCi(stem, "MAIN"));
    const bool isAggExt =
        isTombExt ||
        (strcasecmp(ext, ".grp") == 0) ||
        (strcasecmp(ext, ".wad") == 0) ||
        (strcasecmp(ext, ".gb") == 0) ||
        (strcasecmp(ext, ".gbc") == 0);

    stripDuplicateSuffixInPlace(stem, isAggExt);

    // 1. OpenLara (.PHD, TITLEH*.PCX, MAIN*.SFX)
    if (strcasecmp(ext, ".phd") == 0) {
        toUpperAscii(stem);
        snprintf(outDst, dstCap, "%s/%s.PHD", GUNK_SD_TOMB_DATA_DIR, stem);
        return true;
    }
    if (strcasecmp(ext, ".pcx") == 0 &&
        (startsWithCi(stem, "TITLEH") || startsWithCi(srcDir, "/tomb") || startsWithCi(srcDir, GUNK_SD_TOMB_DIR))) {
        if (startsWithCi(stem, "TITLEH")) {
            snprintf(outDst, dstCap, "%s/TITLEH.PCX", GUNK_SD_TOMB_DATA_DIR);
        } else {
            toUpperAscii(stem);
            snprintf(outDst, dstCap, "%s/%s.PCX", GUNK_SD_TOMB_DATA_DIR, stem);
        }
        return true;
    }
    if (strcasecmp(ext, ".sfx") == 0 &&
        (startsWithCi(stem, "MAIN") || startsWithCi(srcDir, "/tomb") || startsWithCi(srcDir, GUNK_SD_TOMB_DIR))) {
        if (startsWithCi(stem, "MAIN")) {
            snprintf(outDst, dstCap, "%s/MAIN.SFX", GUNK_SD_TOMB_DATA_DIR);
        } else {
            toUpperAscii(stem);
            snprintf(outDst, dstCap, "%s/%s.SFX", GUNK_SD_TOMB_DATA_DIR, stem);
        }
        return true;
    }

    // 3. DOOM (.WAD and doomsav*.dsg)
    if (strcasecmp(ext, ".wad") == 0) {
        toUpperAscii(stem);
        snprintf(outDst, dstCap, "%s/%s.WAD", GUNK_SD_DOOM_DIR, stem);
        return true;
    }
    if (strcasecmp(ext, ".dsg") == 0 && startsWithCi(stem, "doomsav")) {
        snprintf(outDst, dstCap, "%s/%s.dsg", GUNK_SD_DOOM_SAVES_DIR, stem);
        return true;
    }

    // 4. CubeBoy 8-Bit Handheld ROMs (.gb / .gbc) and SRAM/RTC saves (.sav / .rtc)
    if (strcasecmp(ext, ".gb") == 0 || strcasecmp(ext, ".gbc") == 0) {
        char lowExt[8];
        strncpy(lowExt, ext, sizeof(lowExt) - 1U);
        lowExt[sizeof(lowExt) - 1U] = '\0';
        for (char* p = lowExt; *p; ++p) *p = static_cast<char>(tolower(static_cast<unsigned char>(*p)));
        snprintf(outDst, dstCap, "%s/%s%s", GUNK_SD_ROMS_DIR, stem, lowExt);
        return true;
    }
    if (strcasecmp(ext, ".sav") == 0 || strcasecmp(ext, ".rtc") == 0) {
        char lowExt[8];
        strncpy(lowExt, ext, sizeof(lowExt) - 1U);
        lowExt[sizeof(lowExt) - 1U] = '\0';
        for (char* p = lowExt; *p; ++p) *p = static_cast<char>(tolower(static_cast<unsigned char>(*p)));
        snprintf(outDst, dstCap, "%s/%s%s", GUNK_SD_SAVES_DIR, stem, lowExt);
        return true;
    }

    // 5. Security Vault / DLL / Tables / SSA Backups
    if (strcasecmp(ext, ".dll") == 0 && (startsWithCi(stem, "dllsecurity") || strcasecmp(stem, "DLLSEC") == 0)) {
        snprintf(outDst, dstCap, "%s/dllsecurity.dll", GUNK_SD_SECURITY_DIR);
        return true;
    }
    if (strcasecmp(ext, ".bin") == 0 && startsWithCi(stem, "sec_tables")) {
        snprintf(outDst, dstCap, "%s/sec_tables.bin", GUNK_SD_SECURITY_DIR);
        return true;
    }
    if (strcasecmp(ext, ".bin") == 0 && startsWithCi(stem, "sec_vault")) {
        snprintf(outDst, dstCap, "%s/sec_vault.bin", GUNK_SD_SECURITY_DIR);
        return true;
    }
    if (strcasecmp(ext, ".ssa") == 0) {
        snprintf(outDst, dstCap, "%s/%s.ssa", GUNK_SD_SECURITY_BAK_DIR, stem);
        return true;
    }

    // 6. Tech 2: 33,554,432 B PCMCIA card .bin, 262,144 B eprom*.bin, candi*.bin
    if (strcasecmp(ext, ".bin") == 0) {
        if (fileSize == kTech2CardBytes) {
            snprintf(outDst, dstCap, "%s/tech2.bin", GUNK_SD_TECH2_DIR);
            return true;
        }
        if (fileSize == kTech2EpromBytes && startsWithCi(stem, "eprom")) {
            snprintf(outDst, dstCap, "%s/eprom.bin", GUNK_SD_TECH2_DIR);
            return true;
        }
        if (fileSize >= 65536UL && fileSize <= 131072UL && startsWithCi(stem, "candi")) {
            snprintf(outDst, dstCap, "%s/candi.bin", GUNK_SD_TECH2_DIR);
            return true;
        }
        if (strcasecmp(stem, "ssa_nvram") == 0) {
            snprintf(outDst, dstCap, "%s/ssa_nvram.bin", GUNK_SD_TECH2_DIR);
            return true;
        }
    }

    // 7. Loose TCM Tunes (55560820* / ~64 KB .bin/.gbf) and Trionic 7/8 ECU Tunes (512 KB / 1 MB .bin)
    if ((strcasecmp(ext, ".gbf") == 0 || strcasecmp(ext, ".bin") == 0) &&
        (startsWithCi(stem, "55560820") || (fileSize >= 65536UL && fileSize <= 66048UL && strcasecmp(ext, ".gbf") == 0))) {
        snprintf(outDst, dstCap, "%s/%s%s", GUNK_SD_TCM_TUNES_DIR, stem, ext);
        return true;
    }
    if (strcasecmp(ext, ".bin") == 0 && (fileSize == kTrionic8Bytes || fileSize == kTrionic7Bytes) &&
        (strcasecmp(srcDir, "/") == 0 || strcasecmp(srcDir, GUNK_SD_ROOT_DIR) == 0)) {
        snprintf(outDst, dstCap, "%s/%s.bin", GUNK_SD_ECU_TUNES_DIR, stem);
        return true;
    }

    return false;
}

void scanAndClassifyLooseDir(const char* dirPath, SdAutoOrganizeSummary& sum, bool allowBanner) {
    File dir = SD_MMC.open(dirPath);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        return;
    }

    struct PendingItem {
        char     leaf[96];
        uint32_t size;
    };
    static constexpr size_t kMaxBatch = 48U;
    PendingItem* batch = static_cast<PendingItem*>(malloc(sizeof(PendingItem) * kMaxBatch));
    if (!batch) {
        dir.close();
        return;
    }

    size_t n = 0U;
    for (File ent = dir.openNextFile(); ent && n < kMaxBatch; ent = dir.openNextFile()) {
        if (!ent.isDirectory()) {
            const char* nm = ent.name();
            const char* base = strrchr(nm, '/');
            base = base ? (base + 1) : nm;
            if (base && base[0] && base[0] != '.') {
                strncpy(batch[n].leaf, base, sizeof(batch[n].leaf) - 1U);
                batch[n].leaf[sizeof(batch[n].leaf) - 1U] = '\0';
                batch[n].size = static_cast<uint32_t>(ent.size());
                ++n;
            }
        }
        ent.close();
    }
    dir.close();

    for (size_t i = 0U; i < n; ++i) {
        char srcFull[192];
        if (strcmp(dirPath, "/") == 0) {
            snprintf(srcFull, sizeof(srcFull), "/%s", batch[i].leaf);
        } else {
            snprintf(srcFull, sizeof(srcFull), "%s/%s", dirPath, batch[i].leaf);
        }
        char dstFull[192];
        if (classifyFileToGunkyTarget(dirPath, batch[i].leaf, batch[i].size, dstFull, sizeof(dstFull))) {
            moveOrDeduplicateFile(srcFull, dstFull, sum, allowBanner);
        }
        feedWdtSafe();
    }
    free(batch);
}

void migrateTreeRecursive(const char* legacyDir,
                          const char* targetDir,
                          uint8_t depth,
                          SdAutoOrganizeSummary& sum,
                          bool allowBanner) {
    if (depth > 4U || !SD_MMC.exists(legacyDir)) return;
    File dir = SD_MMC.open(legacyDir);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        return;
    }

    struct EntryInfo {
        char     leaf[96];
        uint32_t size;
        bool     isDir;
    };
    static constexpr size_t kMaxEntries = 64U;
    EntryInfo* list = static_cast<EntryInfo*>(malloc(sizeof(EntryInfo) * kMaxEntries));
    if (!list) {
        dir.close();
        return;
    }

    size_t count = 0U;
    for (File ent = dir.openNextFile(); ent && count < kMaxEntries; ent = dir.openNextFile()) {
        const char* nm = ent.name();
        const char* base = strrchr(nm, '/');
        base = base ? (base + 1) : nm;
        if (base && base[0] && strcmp(base, ".") != 0 && strcmp(base, "..") != 0) {
            strncpy(list[count].leaf, base, sizeof(list[count].leaf) - 1U);
            list[count].leaf[sizeof(list[count].leaf) - 1U] = '\0';
            list[count].size  = ent.isDirectory() ? 0UL : static_cast<uint32_t>(ent.size());
            list[count].isDir = ent.isDirectory();
            ++count;
        }
        ent.close();
    }
    dir.close();

    for (size_t i = 0U; i < count; ++i) {
        char srcChild[192];
        snprintf(srcChild, sizeof(srcChild), "%s/%s", legacyDir, list[i].leaf);

        if (list[i].isDir) {
            char subLeaf[96];
            strncpy(subLeaf, list[i].leaf, sizeof(subLeaf) - 1U);
            subLeaf[sizeof(subLeaf) - 1U] = '\0';
            // Normalize known subfolder casing (DATA, CACHE, SAVES, BACKUPS, LOGS, DUMPS)
            if (strcasecmp(subLeaf, "data") == 0 ||
                strcasecmp(subLeaf, "cache") == 0 ||
                strcasecmp(subLeaf, "saves") == 0 ||
                strcasecmp(subLeaf, "backups") == 0 ||
                strcasecmp(subLeaf, "logs") == 0 ||
                strcasecmp(subLeaf, "dumps") == 0) {
                toUpperAscii(subLeaf);
            }
            char dstChildDir[192];
            snprintf(dstChildDir, sizeof(dstChildDir), "%s/%s", targetDir, subLeaf);
            if (!SD_MMC.exists(dstChildDir)) SD_MMC.mkdir(dstChildDir);
            migrateTreeRecursive(srcChild, dstChildDir, depth + 1U, sum, allowBanner);
        } else {
            char dstFull[192];
            if (!classifyFileToGunkyTarget(legacyDir, list[i].leaf, list[i].size, dstFull, sizeof(dstFull))) {
                snprintf(dstFull, sizeof(dstFull), "%s/%s", targetDir, list[i].leaf);
            }
            moveOrDeduplicateFile(srcChild, dstFull, sum, allowBanner);
        }
        feedWdtSafe();
    }

    free(list);

    // Remove legacy directory if now completely empty
    File chk = SD_MMC.open(legacyDir);
    bool empty = true;
    if (chk && chk.isDirectory()) {
        File any = chk.openNextFile();
        if (any) {
            empty = false;
            any.close();
        }
    }
    if (chk) chk.close();
    if (empty) {
        SD_MMC.rmdir(legacyDir);
    }
}

} // namespace

bool sdAutoEnsureGunkyDirs() {
    if (!boardHalSdMounted()) return false;
    Spi2Guard guard(true);
    bool allOk = true;
    for (size_t i = 0U; i < (sizeof(kMasterDirs) / sizeof(kMasterDirs[0])); ++i) {
        if (!SD_MMC.exists(kMasterDirs[i])) {
            if (!SD_MMC.mkdir(kMasterDirs[i])) {
                allOk = false;
            }
        }
    }
    return allOk;
}

SdAutoOrganizeSummary sdAutoOrganizeOnBoot(bool showDisplayBanner) {
    SdAutoOrganizeSummary sum{};
    if (!boardHalSdMounted()) {
        return sum;
    }
    sum.ran = true;

    sdAutoEnsureGunkyDirs();

    Spi2Guard guard(true);

    // 1. Scan loose files in SD root "/", "/GUNKYstuff", and target folders where users may drop "_1"/"(1)" files
    scanAndClassifyLooseDir("/", sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_ROOT_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_TOMB_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_TOMB_DATA_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_DOOM_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_ROMS_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_TECH2_DIR, sum, showDisplayBanner);
    scanAndClassifyLooseDir(GUNK_SD_SECURITY_DIR, sum, showDisplayBanner);

    // 2. Migrate legacy root folders into /GUNKYstuff/<ALL_CAPS>
    struct LegacyMap {
        const char* legacyDir;
        const char* targetDir;
    };
    static const LegacyMap kLegacyFolders[] = {
        { "/tech2",          GUNK_SD_TECH2_DIR        },
        { "/SECURITY",       GUNK_SD_SECURITY_DIR     },
        { "/SAS_SD/BACKUPS", GUNK_SD_SECURITY_BAK_DIR },
        { "/FLASHER",        GUNK_SD_FLASHER_DIR      },
        { "/TCM_TUNES",      GUNK_SD_TCM_TUNES_DIR    },
        { "/ECU_TUNES",      GUNK_SD_ECU_TUNES_DIR    },
        { "/ECU_DUMPS",      GUNK_SD_ECU_TUNES_DIR    },
        { "/FIRMWARE",       GUNK_SD_ECU_TUNES_DIR    },
        { "/wis",            GUNK_SD_WIS_DIR          },
        { "/doom",           GUNK_SD_DOOM_DIR         },
        { "/roms",           GUNK_SD_ROMS_DIR         },
        { "/saves",          GUNK_SD_SAVES_DIR        },
        { "/tomb",           GUNK_SD_TOMB_DIR         },
    };
    for (size_t i = 0U; i < (sizeof(kLegacyFolders) / sizeof(kLegacyFolders[0])); ++i) {
        if (SD_MMC.exists(kLegacyFolders[i].legacyDir)) {
            migrateTreeRecursive(kLegacyFolders[i].legacyDir, kLegacyFolders[i].targetDir, 0U, sum, showDisplayBanner);
        }
    }

    if (sum.movedCount > 0U || sum.dedupedCount > 0U || sum.renamedCount > 0U) {
        Serial.printf("[GUNKYstuff] Organized SD: moved=%u deduped=%u normalized=%u\n",
                      static_cast<unsigned>(sum.movedCount),
                      static_cast<unsigned>(sum.dedupedCount),
                      static_cast<unsigned>(sum.renamedCount));
    }
    return sum;
}
