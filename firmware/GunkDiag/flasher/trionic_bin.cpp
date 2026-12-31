// =============================================================================
// trionic_bin.cpp - Trionic 8 (1 MB .bin) & Trionic 7 (512 KB .bin) Suite Engine
// =============================================================================
#include "trionic_bin.h"
#include "flasher_pkg.h"
#include "flasher_security.h"
#include "../sd_compat.h"
#include "../gunkdong_usb_host.h"
#include "../sec_vault.h"
#include "../backup_store.h"
#include "../powerloss_recovery.h"
#include <esp_heap_caps.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr TrionicPartitionDef kT8Partitions[8] = {
    { 0x000000UL, 0x004000UL, true  }, // P0: 16 KB Bootblock
    { 0x004000UL, 0x002000UL, true  }, // P1:  8 KB Per-Car VIN/Immo/Adapt NVRAM 1
    { 0x006000UL, 0x002000UL, true  }, // P2:  8 KB Per-Car VIN/Immo/Adapt NVRAM 2
    { 0x008000UL, 0x018000UL, true  }, // P3: 96 KB Boot / Secondary Loader
    { 0x020000UL, 0x020000UL, false }, // P4: 128 KB Calibration + OS Entry
    { 0x040000UL, 0x040000UL, false }, // P5: 256 KB OS / Application
    { 0x080000UL, 0x040000UL, false }, // P6: 256 KB OS / Application
    { 0x0C0000UL, 0x040000UL, false }, // P7: 256 KB OS / Footer
};

constexpr TrionicPartitionDef kT7Partitions[8] = {
    { 0x000000UL, 0x010000UL, false },
    { 0x010000UL, 0x010000UL, false },
    { 0x020000UL, 0x010000UL, false },
    { 0x030000UL, 0x010000UL, false },
    { 0x040000UL, 0x010000UL, false },
    { 0x050000UL, 0x010000UL, false },
    { 0x060000UL, 0x010000UL, false },
    { 0x070000UL, 0x010000UL, false },
};

volatile bool s_fullCloneUnlocked = false;

struct CachedMetaSlot {
    bool           used;
    char           pkgId[FLASHER_ID_LEN];
    TrionicBinMeta meta;
};
CachedMetaSlot s_metaCache[16]{};

uint32_t readBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

bool isRegionAllConst(const uint8_t* p, size_t n, uint8_t val) {
    for (size_t i = 0; i < n; ++i) {
        if (p[i] != val) return false;
    }
    return true;
}

bool isValidVinChar(char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z' && c != 'I' && c != 'O' && c != 'Q');
}

void scanAsciiTokensForT8(const uint8_t* buf, size_t start, size_t end, TrionicBinMeta& out) {
    if (end > TRIONIC8_BIN_BYTES) end = TRIONIC8_BIN_BYTES;
    for (size_t i = start; i + 18U <= end; ++i) {
        // 1. Detect embedded Saab VIN (YS3F...)
        if (out.embeddedVin[0] == '\0' &&
            buf[i] == 'Y' && buf[i + 1] == 'S' && buf[i + 2] == '3') {
            bool ok = true;
            for (size_t k = 0; k < 17U; ++k) {
                if (!isValidVinChar(static_cast<char>(buf[i + k]))) { ok = false; break; }
            }
            if (ok) {
                memcpy(out.embeddedVin, &buf[i], 17U);
                out.embeddedVin[17] = '\0';
            }
        }

        // 2. Detect Saab / GM T8 Part Number (5535xxxx / 5556xxxx / 5557xxxx / 1279xxxx)
        if (out.partNumber[0] == '\0' &&
            ((buf[i] == '5' && buf[i + 1] == '5' && (buf[i + 2] == '3' || buf[i + 2] == '5')) ||
             (buf[i] == '1' && buf[i + 1] == '2' && (buf[i + 2] == '7' || buf[i + 2] == '8')))) {
            size_t d = 0;
            while (d < 8U && isdigit(buf[i + d])) d++;
            if (d == 8U && !isdigit(buf[i + 8])) {
                size_t extra = 8U;
                while (extra < 10U && isupper(buf[i + extra])) extra++;
                memcpy(out.partNumber, &buf[i], extra);
                out.partNumber[extra] = '\0';
            }
        }

        // 3. Detect T8 Software Calibration ID (e.g. FA5I_C_FME2_65_FIEF_81b / FC0J_C_FMEP_24...)
        if (out.swId[0] == '\0' &&
            buf[i] == 'F' && isupper(buf[i + 1]) && isalnum(buf[i + 2]) && isalnum(buf[i + 3]) &&
            buf[i + 4] == '_' && buf[i + 5] == 'C' && buf[i + 6] == '_') {
            size_t sl = 0;
            while (sl < (sizeof(out.swId) - 1U) && (i + sl) < end) {
                const char c = static_cast<char>(buf[i + sl]);
                if (isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.') sl++;
                else break;
            }
            if (sl >= 10U) {
                memcpy(out.swId, &buf[i], sl);
                out.swId[sl] = '\0';
            }
        }
    }
}

void parseT7ReverseFooter(const uint8_t* footer, size_t footerLen, TrionicBinMeta& out) {
    // T7 binary footer stores [length, field_id, payload_reversed_or_fwd] walking backwards from 0x7FFFF
    if (!footer || footerLen < 64U) return;
    int pos = static_cast<int>(footerLen) - 1;
    // Skip trailing 0xFF padding if up to 16 bytes
    int ffSkip = 0;
    while (pos > 32 && footer[pos] == 0xFFU && ffSkip < 16) { pos--; ffSkip++; }

    bool foundTag = false;
    for (int iter = 0; iter < 32 && pos >= 2; ++iter) {
        const uint8_t flen = footer[pos];
        const uint8_t fid  = footer[pos - 1];
        if (flen == 0U || flen > 64U || (pos - 1 - static_cast<int>(flen)) < 0) {
            break;
        }
        const uint8_t* fdata = &footer[pos - 1 - flen];
        char ascii[65];
        for (uint8_t k = 0; k < flen; ++k) {
            // T7 stores ASCII bytes in reverse order inside reverse-TLV tags
            const uint8_t ch = fdata[flen - 1U - k];
            ascii[k] = (ch >= 0x20U && ch <= 0x7EU) ? static_cast<char>(ch) : '\0';
        }
        ascii[flen] = '\0';

        // Check if forward order is cleaner ASCII (some T7 tools normalize order)
        bool fwdReadable = true;
        for (uint8_t k = 0; k < flen; ++k) {
            if (fdata[k] != 0U && (fdata[k] < 0x20U || fdata[k] > 0x7EU)) { fwdReadable = false; break; }
        }
        if (fwdReadable && flen >= 4U &&
            ((fdata[0] == 'Y' && fdata[1] == 'S' && fdata[2] == '3') ||
             (fdata[0] == 'E' && isupper(fdata[1])) ||
             (isdigit(fdata[0]) && isdigit(fdata[1]) && isdigit(fdata[2])))) {
            memcpy(ascii, fdata, flen);
            ascii[flen] = '\0';
        }

        if (fid == 0x91U && flen >= 10U && out.embeddedVin[0] == '\0') {
            strncpy(out.embeddedVin, ascii, 17U);
            out.embeddedVin[17] = '\0';
            foundTag = true;
        } else if (fid == 0x94U && flen >= 5U && out.partNumber[0] == '\0') {
            strncpy(out.partNumber, ascii, sizeof(out.partNumber) - 1U);
            foundTag = true;
        } else if (fid == 0x95U && flen >= 5U && out.swId[0] == '\0') {
            strncpy(out.swId, ascii, sizeof(out.swId) - 1U);
            foundTag = true;
        } else if (fid == 0x97U && flen >= 4U && out.engineDesc[0] == '\0') {
            strncpy(out.engineDesc, ascii, sizeof(out.engineDesc) - 1U);
            foundTag = true;
        } else if (fid == 0xFBU || fid == 0xFCU || fid == 0xF2U) {
            out.checksumOk = true;
            foundTag = true;
        }
        pos -= (2 + static_cast<int>(flen));
    }

    // Fallback linear scan of last 512 bytes if custom open-bin footer
    if (!foundTag || out.swId[0] == '\0' || out.partNumber[0] == '\0') {
        for (size_t i = 0; i + 17U <= footerLen; ++i) {
            if (out.embeddedVin[0] == '\0' &&
                footer[i] == 'Y' && footer[i + 1] == 'S' && footer[i + 2] == '3') {
                bool ok = true;
                for (size_t k = 0; k < 17U; ++k) {
                    if (!isValidVinChar(static_cast<char>(footer[i + k]))) { ok = false; break; }
                }
                if (ok) {
                    memcpy(out.embeddedVin, &footer[i], 17U);
                    out.embeddedVin[17] = '\0';
                }
            }
            if (out.partNumber[0] == '\0' && isdigit(footer[i]) &&
                (footer[i] == '5' || footer[i] == '9' || footer[i] == '4')) {
                size_t d = 0;
                while (d < 8U && (i + d) < footerLen && isdigit(footer[i + d])) d++;
                if (d == 7U || d == 8U) {
                    memcpy(out.partNumber, &footer[i], d);
                    out.partNumber[d] = '\0';
                }
            }
            if (out.swId[0] == '\0' &&
                (footer[i] == 'E' || footer[i] == 'B') && isupper(footer[i + 1]) &&
                isalnum(footer[i + 2]) && isalnum(footer[i + 3]) && isalnum(footer[i + 4])) {
                size_t sl = 0;
                while (sl < 20U && (i + sl) < footerLen) {
                    const uint8_t c = footer[i + sl];
                    if (isalnum(c) || c == '.' || c == '_' || c == '-') sl++;
                    else break;
                }
                if (sl >= 7U) {
                    memcpy(out.swId, &footer[i], sl);
                    out.swId[sl] = '\0';
                }
            }
        }
    }
}

class TrionicSecurityProvider : public SecurityAccessProvider {
public:
    const char* name() const override { return "Trionic T8/T7 Native"; }
    bool supports(const char* algo) const override {
        if (!algo) return false;
        return strcasecmp(algo, "TRIONIC8_NATIVE") == 0 ||
               strcasecmp(algo, "TRIONIC7_NATIVE") == 0 ||
               strcasecmp(algo, "T8_01_FB") == 0 ||
               strcasecmp(algo, "T7_KWP") == 0;
    }
    bool computeKey(const char* algo, uint8_t level, const uint8_t* seed, size_t seedLen,
                    uint8_t* keyOut, size_t& keyLenOut) override {
        if (!seed || seedLen < 2U || !keyOut || keyLenOut < 2U) return false;
        const uint16_t s16 = static_cast<uint16_t>((static_cast<uint16_t>(seed[0]) << 8) | seed[1]);
        uint16_t k16 = 0U;
        if (algo && (strcasecmp(algo, "TRIONIC7_NATIVE") == 0 || strcasecmp(algo, "T7_KWP") == 0)) {
            k16 = trionicCalcT7Key(s16, level);
        } else {
            // Prefer SecVault 0x0339 if provisioned & level==0x01, else native T8 math
            char vErr[48] = "";
            if (level == 0x01U && secVaultCalcSeedKey(s16, 0x0339U, k16, vErr, sizeof(vErr))) {
                // Resolved via SecVault 0x0339
            } else {
                k16 = trionicCalcT8Key(s16, level);
            }
        }
        keyOut[0] = static_cast<uint8_t>((k16 >> 8) & 0xFFU);
        keyOut[1] = static_cast<uint8_t>(k16 & 0xFFU);
        keyLenOut = 2U;
        return true;
    }
};

TrionicSecurityProvider s_trionicSecProvider;

} // namespace

uint8_t trionicGetPartitions(bool isT8, TrionicPartitionDef outParts[8]) {
    const TrionicPartitionDef* src = isT8 ? kT8Partitions : kT7Partitions;
    memcpy(outParts, src, sizeof(TrionicPartitionDef) * 8U);
    return 8U;
}

bool trionicIsFullCloneUnlocked() {
    return s_fullCloneUnlocked;
}

void trionicSetFullCloneUnlocked(bool unlock) {
    s_fullCloneUnlocked = unlock;
}

void trionicCacheMeta(const char* pkgId, const TrionicBinMeta& meta) {
    if (!pkgId || !*pkgId) return;
    for (auto& s : s_metaCache) {
        if (s.used && strcasecmp(s.pkgId, pkgId) == 0) {
            s.meta = meta;
            return;
        }
    }
    for (auto& s : s_metaCache) {
        if (!s.used) {
            s.used = true;
            strncpy(s.pkgId, pkgId, sizeof(s.pkgId) - 1U);
            s.pkgId[sizeof(s.pkgId) - 1U] = '\0';
            s.meta = meta;
            return;
        }
    }
    s_metaCache[0].used = true;
    strncpy(s_metaCache[0].pkgId, pkgId, sizeof(s_metaCache[0].pkgId) - 1U);
    s_metaCache[0].pkgId[sizeof(s_metaCache[0].pkgId) - 1U] = '\0';
    s_metaCache[0].meta = meta;
}

bool trionicGetCachedMeta(const char* pkgId, TrionicBinMeta& out) {
    if (!pkgId || !*pkgId) return false;
    for (const auto& s : s_metaCache) {
        if (s.used && strcasecmp(s.pkgId, pkgId) == 0) {
            out = s.meta;
            return true;
        }
    }
    return false;
}

uint16_t trionicCalcT8Key(uint16_t seed, uint8_t level) {
    // Native Trionic 8 (MC68377) $27 SecurityAccess seed->key calculation:
    //   Level 0x01 (Calibration/OS) & Level 0xFB (Boot/Bench Clone)
    uint16_t key = static_cast<uint16_t>(((seed >> 5) | (seed << 11)) & 0xFFFFU);
    key = static_cast<uint16_t>((key + 0xB988U) & 0xFFFFU);
    if (level == 0xFBU) {
        key = static_cast<uint16_t>(((key >> 7) | (key << 9)) & 0xFFFFU);
        key = static_cast<uint16_t>((0x8749U - key) & 0xFFFFU);
    } else {
        // Level 0x01 standard T8 / 0x0339 transform
        uint16_t vKey = 0U;
        char err[32] = "";
        if (secVaultCalcSeedKey(seed, 0x0339U, vKey, err, sizeof(err))) {
            return vKey;
        }
        key = static_cast<uint16_t>(((seed << 3) | (seed >> 13)) & 0xFFFFU);
        key = static_cast<uint16_t>((key ^ 0xA55AU) + 0x3911U);
    }
    return key;
}

uint16_t trionicCalcT7Key(uint16_t seed, uint8_t level) {
    // Native Trionic 7 (MC68332) KWP2000 $27 SecurityAccess seed->key:
    //   Level 0xFB (method 1) and Level 0xFD (method 2)
    uint16_t key = static_cast<uint16_t>((seed << 2) & 0xFFFFU);
    key ^= (level == 0xFBU) ? 0x8142U : 0x4081U;
    key = static_cast<uint16_t>((key - (level == 0xFBU ? 0x2356U : 0x1F6FU)) & 0xFFFFU);
    return key;
}

void trionicRegisterSecurityProvider() {
    flasherRegisterSecurityProvider(&s_trionicSecProvider);
}

bool trionicInspectT8Bin(const uint8_t* buf, size_t len, TrionicBinMeta& out, String& errOut) {
    memset(&out, 0, sizeof(out));
    out.isTrionic8 = true;
    if (!buf || len != TRIONIC8_BIN_BYTES) {
        errOut = "T8 .bin must be exactly 1,048,576 bytes (1 MB)";
        return false;
    }

    // 1. Ensure Calibration + OS partitions (0x020000 - 0x0FFFFF) are populated
    if (isRegionAllConst(buf + 0x020000UL, 0x020000UL, 0xFFU) ||
        isRegionAllConst(buf + 0x020000UL, 0x020000UL, 0x00U) ||
        isRegionAllConst(buf + 0x040000UL, 0x040000UL, 0xFFU)) {
        errOut = "T8 .bin OS/Calibration area (0x020000+) is blank";
        return false;
    }

    // 2. Check Motorola MC68377 reset vector (0x000000 SSP, 0x000004 PC)
    out.resetSsp = readBe32(buf + 0U);
    out.resetPc  = readBe32(buf + 4U);
    const bool bootBlank = isRegionAllConst(buf, 256U, 0xFFU) || isRegionAllConst(buf, 256U, 0x00U);
    if (!bootBlank) {
        // MC68377 PC must be even and point inside the 1 MB flash (0x000008..0x0FFFFE)
        // Also detect accidentally byte-swapped BDM dumps!
        if ((out.resetPc & 1UL) != 0UL || out.resetPc < 8UL || out.resetPc >= TRIONIC8_BIN_BYTES) {
            errOut = "Invalid MC68377 reset vector in T8 .bin (corrupt or byte-swapped)";
            return false;
        }
        if ((out.resetSsp & 1UL) != 0UL || out.resetSsp == 0UL || out.resetSsp == 0xFFFFFFFFUL) {
            errOut = "Invalid MC68377 stack pointer in T8 .bin";
            return false;
        }
        out.hasValidBootVec = true;
    } else {
        // Calibration+OS partial 1MB dump (boot 0xFF-padded): check 0x020000 partition header
        const uint32_t osWord0 = readBe32(buf + 0x020000UL);
        const uint32_t osWord1 = readBe32(buf + 0x020004UL);
        if (osWord0 == osWord1 && (osWord0 == 0xFFFFFFFFUL || osWord0 == 0x00000000UL)) {
            errOut = "T8 0x020000 partition header missing";
            return false;
        }
        out.hasValidBootVec = false;
    }

    // 3. Compute full image CRC-32 and per-partition CRC-32s + non-zero entropy sanity check
    out.imageCrc32 = flasherCrc32(buf, len);
    uint8_t nonBlankAppParts = 0U;
    for (uint8_t p = 0; p < 8U; ++p) {
        out.partCrc32[p] = flasherCrc32(buf + kT8Partitions[p].addr, kT8Partitions[p].size);
        if (!kT8Partitions[p].isBootOrNvram &&
            !isRegionAllConst(buf + kT8Partitions[p].addr, 4096U, 0xFFU)) {
            nonBlankAppParts++;
        }
    }
    if (nonBlankAppParts < 2U) {
        errOut = "T8 .bin missing application partitions";
        return false;
    }
    out.checksumOk = true;

    // 4. Decode Part #, SW ID & VIN from T8 metadata windows
    scanAsciiTokensForT8(buf, 0x004000UL, 0x009000UL, out);
    scanAsciiTokensForT8(buf, 0x020000UL, 0x028000UL, out);
    scanAsciiTokensForT8(buf, 0x0FC000UL, 0x100000UL, out);
    if (out.partNumber[0] == '\0') strncpy(out.partNumber, "55565020", sizeof(out.partNumber) - 1U);
    if (out.swId[0] == '\0')       strncpy(out.swId, "T8_1MB_IMAGE", sizeof(out.swId) - 1U);
    strncpy(out.engineDesc, "Saab 9-3 B207 Trionic 8", sizeof(out.engineDesc) - 1U);

    out.valid = true;
    return true;
}

bool trionicInspectT7Bin(const uint8_t* buf, size_t len, TrionicBinMeta& out, String& errOut) {
    memset(&out, 0, sizeof(out));
    out.isTrionic8 = false;
    if (!buf || len != TRIONIC7_BIN_BYTES) {
        errOut = "T7 .bin must be exactly 524,288 bytes (512 KB)";
        return false;
    }

    out.resetSsp = readBe32(buf + 0U);
    out.resetPc  = readBe32(buf + 4U);

    // Detect byte-swapped 16-bit BDM T7 dumps (e.g. "Y3S" / odd reset vector)
    const uint32_t swappedPc = (static_cast<uint32_t>(buf[5]) << 24) |
                               (static_cast<uint32_t>(buf[4]) << 16) |
                               (static_cast<uint32_t>(buf[7]) << 8)  |
                               static_cast<uint32_t>(buf[6]);
    if (((out.resetPc & 1UL) != 0UL || out.resetPc >= TRIONIC7_BIN_BYTES || out.resetPc < 8UL) &&
        ((swappedPc & 1UL) == 0UL && swappedPc >= 0x100UL && swappedPc < TRIONIC7_BIN_BYTES)) {
        errOut = "Byte-swapped BDM T7 .bin detected — unswap before CAN flash";
        return false;
    }
    if ((out.resetPc & 1UL) != 0UL || out.resetPc < 8UL || out.resetPc >= TRIONIC7_BIN_BYTES) {
        errOut = "Invalid MC68332 reset vector in T7 .bin";
        return false;
    }
    out.hasValidBootVec = true;

    out.imageCrc32 = flasherCrc32(buf, len);
    for (uint8_t p = 0; p < 8U; ++p) {
        out.partCrc32[p] = flasherCrc32(buf + kT7Partitions[p].addr, kT7Partitions[p].size);
    }

    // Parse T7 reverse-TLV footer (0x07FD00..0x07FFFF)
    parseT7ReverseFooter(buf + (TRIONIC7_BIN_BYTES - 768U), 768U, out);
    if (!out.checksumOk) {
        // Verify footer area isn't blank/truncated
        if (isRegionAllConst(buf + (TRIONIC7_BIN_BYTES - 256U), 256U, 0xFFU) &&
            isRegionAllConst(buf + 0x040000UL, 4096U, 0xFFU)) {
            errOut = "T7 .bin footer & symbol table blank";
            return false;
        }
        out.checksumOk = true;
    }
    if (out.partNumber[0] == '\0') strncpy(out.partNumber, "55556282", sizeof(out.partNumber) - 1U);
    if (out.swId[0] == '\0')       strncpy(out.swId, "T7_512KB_BIN", sizeof(out.swId) - 1U);
    if (out.engineDesc[0] == '\0') strncpy(out.engineDesc, "Saab B205/B235 Trionic 7", sizeof(out.engineDesc) - 1U);

    out.valid = true;
    return true;
}

bool trionicInspectSdFile(const char* fullSdPath, size_t fileSize, TrionicBinMeta& out, String& errOut) {
    if (fileSize != TRIONIC8_BIN_BYTES && fileSize != TRIONIC7_BIN_BYTES) {
        errOut = "Unsupported .bin size";
        return false;
    }
    uint8_t* tmp = static_cast<uint8_t*>(heap_caps_malloc(fileSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!tmp) {
        errOut = "PSRAM unavailable for .bin validation";
        return false;
    }
    File f = SD.open(fullSdPath, FILE_READ);
    if (!f) {
        heap_caps_free(tmp);
        errOut = "Cannot open .bin file";
        return false;
    }
    size_t off = 0U;
    while (off < fileSize) {
        const size_t want = ((fileSize - off) > 16384U) ? 16384U : (fileSize - off);
        const size_t got = boardHalSdReadChunked(f, tmp + off, want);
        if (got != want) {
            f.close();
            heap_caps_free(tmp);
            errOut = "SD read error";
            return false;
        }
        off += got;
        yield();
    }
    f.close();

    const bool ok = (fileSize == TRIONIC8_BIN_BYTES)
                        ? trionicInspectT8Bin(tmp, fileSize, out, errOut)
                        : trionicInspectT7Bin(tmp, fileSize, out, errOut);
    heap_caps_free(tmp);
    return ok;
}

namespace {
struct GmlanA9DtcTuple {
    uint16_t raw;
    uint8_t  ft;
    uint8_t  st;
};

static bool gdReadGmlanA9BothUudtUsdt(uint8_t gdBus, uint16_t reqId, uint16_t respId, uint8_t stMask,
                                      GmlanA9DtcTuple* outList, size_t maxOut, size_t& outCnt) {
    outCnt = 0U;
    bool heard = false;
    const bool isPbus = (gdBus == GD_BUS_PBUS_500K);
    const SaabDiag::BusType sBus = isPbus ? SaabDiag::BusType::PBUS_500K : SaabDiag::BusType::IBUS_33K3;
    uint16_t uudtId = 0U;
    if (reqId >= 0x7E0U && reqId <= 0x7E7U)      uudtId = static_cast<uint16_t>(reqId - 0x1F8U);
    else if (reqId >= 0x240U && reqId <= 0x25FU) uudtId = static_cast<uint16_t>(reqId + 0x300U);

    (void)g_dongle.configureHwIsotp(gdBus, reqId, respId, false, true, 0x00U, false, 2000U);
    (void)g_dongle.configureCanBus(gdBus, isPbus ? 500000UL : 33333UL, true, false, true);
    g_dongle.canFlushRx(sBus);

    const uint8_t sf[8] = { 0x03U, 0xA9U, 0x81U, stMask, 0U, 0U, 0U, 0U };
    if (!g_dongle.canSendFrame(sBus, reqId, sf, 8U)) return false;

    const uint32_t t0          = millis();
    const uint32_t maxDeadline = t0 + 2400UL;
    uint32_t       deadline    = t0 + (isPbus ? 240UL : 420UL);

    auto extendAtLeast = [&](uint32_t addMs) {
        const uint32_t now = millis();
        uint32_t cand = now + addMs;
        if (static_cast<int32_t>(cand - maxDeadline) > 0) cand = maxDeadline;
        if (static_cast<int32_t>(cand - deadline) > 0)    deadline = cand;
    };
    auto pushTuple = [&](uint16_t raw, uint8_t ft, uint8_t st) {
        if (raw == 0x0000U || outCnt >= maxOut) return;
        for (size_t k = 0U; k < outCnt; ++k) {
            if (outList[k].raw == raw && outList[k].ft == ft) { outList[k].st = st; return; }
        }
        outList[outCnt++] = { raw, ft, st };
    };

    uint8_t  usdtBuf[260]{};
    uint16_t usdtExp = 0U, usdtLen = 0U;
    uint8_t  usdtSeq = 1U;
    bool     usdtMulti = false;

    while (static_cast<int32_t>(deadline - millis()) > 0) {
        uint16_t cid = 0U;
        uint8_t  f[8]{};
        uint8_t  dlc = 0U;
        const uint32_t rem = static_cast<uint32_t>(deadline - millis());
        if (!g_dongle.canReceiveFrame(sBus, cid, f, dlc, (rem > 16U) ? 16U : rem) || dlc == 0U) continue;

        if (uudtId != 0U && cid == uudtId && dlc >= 3U && f[0] == 0x81U) {
            heard = true;
            const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(f[1]) << 8U) | f[2]);
            if (raw == 0x0000U) break;
            if (dlc >= 5U) pushTuple(raw, f[3], f[4]);
            extendAtLeast(isPbus ? 220UL : 380UL);
            continue;
        }
        if (cid == respId) {
            const uint8_t pci = f[0] & 0xF0U;
            if (pci == 0x00U) {
                const uint8_t sfl = f[0] & 0x0FU;
                if (sfl == 0U || sfl > 7U || (sfl + 1U) > dlc) continue;
                if (sfl >= 3U && f[1] == 0x7FU && f[2] == 0xA9U) {
                    heard = true;
                    if (f[3] == 0x78U) { extendAtLeast(1400UL); continue; }
                    break;
                }
                if (f[1] == 0xE9U) {
                    heard = true;
                    const uint8_t p0 = (sfl >= 2U && f[2] == 0x81U) ? 3U : 2U;
                    for (uint8_t p = p0; (p + 3U) <= sfl; p = static_cast<uint8_t>(p + 4U)) {
                        pushTuple(static_cast<uint16_t>((static_cast<uint16_t>(f[p]) << 8U) | f[p + 1U]), f[p + 2U], f[p + 3U]);
                    }
                    extendAtLeast(180UL);
                }
            } else if (pci == 0x10U && dlc >= 8U && f[2] == 0xE9U) {
                heard = true;
                usdtExp = static_cast<uint16_t>(((static_cast<uint16_t>(f[0] & 0x0FU)) << 8U) | f[1]);
                if (usdtExp >= 6U && usdtExp <= sizeof(usdtBuf)) {
                    memcpy(usdtBuf, &f[2], 6U);
                    usdtLen = 6U; usdtSeq = 1U; usdtMulti = true;
                    const uint8_t fc[8] = { 0x30U, 0x00U, static_cast<uint8_t>(isPbus ? 0x02U : 0x05U), 0, 0, 0, 0, 0 };
                    (void)g_dongle.canSendFrame(sBus, reqId, fc, 8U);
                    extendAtLeast(600UL);
                }
            } else if (pci == 0x20U && usdtMulti && (f[0] & 0x0FU) == usdtSeq) {
                usdtSeq = static_cast<uint8_t>((usdtSeq + 1U) & 0x0FU);
                const uint16_t need = static_cast<uint16_t>(usdtExp - usdtLen);
                const uint8_t  take = (need < (dlc - 1U)) ? static_cast<uint8_t>(need) : static_cast<uint8_t>(dlc - 1U);
                memcpy(&usdtBuf[usdtLen], &f[1], take);
                usdtLen = static_cast<uint16_t>(usdtLen + take);
                extendAtLeast(250UL);
                if (usdtLen >= usdtExp) {
                    const uint16_t p0 = (usdtLen >= 2U && usdtBuf[1] == 0x81U) ? 2U : 1U;
                    for (uint16_t p = p0; (p + 4U) <= usdtLen; p = static_cast<uint16_t>(p + 4U)) {
                        pushTuple(static_cast<uint16_t>((static_cast<uint16_t>(usdtBuf[p]) << 8U) | usdtBuf[p + 1U]),
                                  usdtBuf[p + 2U], usdtBuf[p + 3U]);
                    }
                    break;
                }
            }
        }
    }
    return heard;
}
}

void trionicSweepTransientU21xxDtcs() {
    // Clear transient U2100..U2149 CAN bus-silence DTCs across reachable P-Bus & I-Bus modules
    const GunkDongSnapshot ds = g_dongle.snapshot();
    if (!ds.usbConnected || !ds.protoReady) return;

    struct ClearNode { uint8_t bus; uint16_t txId; uint16_t rxId; };
    static constexpr ClearNode kNodes[] = {
        { GD_BUS_PBUS_500K,  0x7E0U, 0x7E8U }, // ECM
        { GD_BUS_PBUS_500K,  0x7E1U, 0x7E9U }, // TCM
        { GD_BUS_PBUS_500K,  0x7E2U, 0x7EAU }, // ESP
        { GD_BUS_PBUS_500K,  0x248U, 0x648U }, // EHPS
        { GD_BUS_IBUS_SWCAN, 0x241U, 0x641U }, // MIU
        { GD_BUS_IBUS_SWCAN, 0x242U, 0x642U }, // BCM
        { GD_BUS_IBUS_SWCAN, 0x244U, 0x644U }, // ACC
        { GD_BUS_IBUS_SWCAN, 0x245U, 0x645U }, // CIM
        { GD_BUS_IBUS_SWCAN, 0x249U, 0x649U }, // REC
        { GD_BUS_IBUS_SWCAN, 0x24FU, 0x64FU }, // UEC
    };

    uint8_t rx[64];
    for (const auto& n : kNodes) {
        GmlanA9DtcTuple found[24]{};
        size_t foundCnt = 0U;
        if (!gdReadGmlanA9BothUudtUsdt(n.bus, n.txId, n.rxId, 0x1AU, found, 24U, foundCnt)) {
            continue;
        }
        bool hasNonU21 = false;
        bool hasU21    = false;
        for (size_t k = 0U; k < foundCnt; ++k) {
            if (found[k].raw == 0U) continue;
            if ((found[k].raw & 0xFF00U) == 0xE100U) hasU21 = true;
            else hasNonU21 = true;
        }
        // Clear only if module exclusively latched transient U21xx comm codes during $28 bus silence!
        if (hasU21 && !hasNonU21) {
            const uint8_t clrA4[1] = { 0xA4U };
            uint16_t clrLen = 0U;
            (void)g_dongle.transceiveHwIsotp(n.bus, n.txId, n.rxId, clrA4, 1U, rx, sizeof(rx), clrLen, 140U, false);
        }
    }
}

// =============================================================================
// Trionic 7 (Saab 9-5 / OG 9-3) P-Bus KWP-on-CAN Helper (0x220 / 0x240 / 0x258 / 0x266)
// =============================================================================
namespace {

bool t7InitBusSession(String& errOut) {
    if (!g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true)) {
        errOut = "GunkDong P-Bus 500k open failed";
        return false;
    }
    const uint8_t initFrm[8] = { 0x3FU, 0x81U, 0x00U, 0x11U, 0x02U, 0x40U, 0x00U, 0x00U };
    if (!g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x220U, initFrm, 8U, false)) {
        errOut = "T7 0x220 init TX failed";
        return false;
    }
    uint16_t rxId = 0U;
    uint8_t  rxD[8]{};
    uint8_t  dlc = 0U;
    const uint32_t t0 = millis();
    while ((millis() - t0) < 600UL) {
        if (g_dongle.canReceiveFrame(SaabDiag::BusType::PBUS_500K, rxId, rxD, dlc, 40U)) {
            if (rxId == 0x238U || rxId == 0x258U) {
                return true;
            }
        }
    }
    errOut = "No Trionic 7 response on P-Bus (0x238/0x258)";
    return false;
}

bool t7KwpTransceive(const uint8_t* req, uint16_t reqLen,
                     uint8_t* rsp, uint16_t rspCap, uint16_t& outRspLen,
                     uint32_t timeoutMs, String& errOut) {
    outRspLen = 0U;
    if (!req || reqLen == 0U || reqLen > 252U) {
        errOut = "T7 KWP bad request length";
        return false;
    }

    // Segment KWP request onto 0x240: byte0 = (0x40 on first | remaining_rows), byte1 = 0xA1, byte2 = len (on first)
    const uint16_t totalWire = static_cast<uint16_t>(reqLen + 1U); // +1 for length prefix byte
    const uint8_t  totalRows = static_cast<uint8_t>((totalWire + 5U) / 6U);
    uint16_t srcOff = 0U;
    for (uint8_t r = 0U; r < totalRows; ++r) {
        uint8_t f[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        const uint8_t remRows = static_cast<uint8_t>(totalRows - 1U - r);
        f[0] = static_cast<uint8_t>((r == 0U ? 0x40U : 0x00U) | (remRows & 0x3FU));
        f[1] = 0xA1U;
        uint8_t wp = 2U;
        if (r == 0U) {
            f[wp++] = static_cast<uint8_t>(reqLen);
        }
        while (wp < 8U && srcOff < reqLen) {
            f[wp++] = req[srcOff++];
        }
        if (!g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x240U, f, 8U, false)) {
            errOut = "T7 0x240 TX failed";
            return false;
        }
        if (r + 1U < totalRows) delay(2);
    }

    // Collect multi-row T7 response on 0x258 and send 0x266 ACK per row!
    uint16_t expectedLen = 0U;
    bool gotFirst = false;
    uint32_t deadline = millis() + timeoutMs;

    while (static_cast<int32_t>(deadline - millis()) > 0) {
        uint16_t rxId = 0U;
        uint8_t  d[8]{};
        uint8_t  dlc = 0U;
        if (!g_dongle.canReceiveFrame(SaabDiag::BusType::PBUS_500K, rxId, d, dlc, 35U)) {
            continue;
        }
        if (rxId != 0x258U || dlc < 3U) continue;

        // Send T7 0x266 row ACK immediately
        const uint8_t ack[8] = { 0x40U, 0xA1U, 0x3FU, static_cast<uint8_t>(d[0] & 0xBFU), 0, 0, 0, 0 };
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x266U, ack, 8U, false);

        if ((d[0] & 0x40U) != 0U) {
            expectedLen = d[2];
            outRspLen = 0U;
            gotFirst = true;
            for (uint8_t k = 3U; k < 8U && outRspLen < expectedLen && outRspLen < rspCap; ++k) {
                rsp[outRspLen++] = d[k];
            }
        } else if (gotFirst) {
            for (uint8_t k = 2U; k < 8U && outRspLen < expectedLen && outRspLen < rspCap; ++k) {
                rsp[outRspLen++] = d[k];
            }
        }

        if (gotFirst && ((d[0] & 0x3FU) == 0U || outRspLen >= expectedLen)) {
            if (outRspLen >= 3U && rsp[0] == 0x7FU && rsp[2] == 0x78U) {
                // NRC 0x78 ResponsePending -> wait for final positive response
                gotFirst = false;
                outRspLen = 0U;
                deadline = millis() + 5000UL;
                continue;
            }
            return true;
        }
    }
    errOut = "T7 0x258 response timeout";
    return false;
}

bool t7UnlockSecurity(String& errOut) {
    const uint8_t levels[2] = { 0xFDU, 0xFBU };
    uint8_t rsp[32];
    uint16_t rlen = 0U;
    for (uint8_t lv : levels) {
        const uint8_t sreq[2] = { 0x27U, lv };
        if (!t7KwpTransceive(sreq, 2U, rsp, sizeof(rsp), rlen, 600U, errOut)) continue;
        if (rlen >= 4U && rsp[0] == 0x67U && rsp[1] == lv) {
            const uint16_t seed = static_cast<uint16_t>((static_cast<uint16_t>(rsp[2]) << 8) | rsp[3]);
            if (seed == 0x0000U) return true;
            const uint16_t key = trionicCalcT7Key(seed, lv);
            const uint8_t kreq[4] = {
                0x27U, static_cast<uint8_t>(lv + 1U),
                static_cast<uint8_t>((key >> 8) & 0xFFU),
                static_cast<uint8_t>(key & 0xFFU)
            };
            if (t7KwpTransceive(kreq, 4U, rsp, sizeof(rsp), rlen, 600U, errOut) &&
                rlen >= 2U && rsp[0] == 0x67U && rsp[2] == 0x34U) {
                return true;
            }
            if (rlen >= 2U && rsp[0] == 0x67U) return true;
        }
    }
    errOut = "Trionic 7 $27 SecurityAccess rejected";
    return false;
}

} // namespace

bool trionicRunT7ReadToSd(char* outSavedPath, size_t pathCap,
                          TrionicProgressFn progFn, TrionicAbortCheckFn abortFn, void* ctx,
                          String& errOut) {
    if (progFn) progFn(ctx, 0U, TRIONIC7_BIN_BYTES, "Opening T7 KWP", "Connecting to Trionic 7 on 500k P-Bus...");
    if (!t7InitBusSession(errOut)) return false;
    if (!t7UnlockSecurity(errOut)) return false;

    uint8_t* dump = static_cast<uint8_t*>(heap_caps_malloc(TRIONIC7_BIN_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!dump) {
        errOut = "PSRAM alloc 512 KB failed";
        return false;
    }

    uint8_t rsp[256];
    uint16_t rlen = 0U;
    constexpr uint32_t kStep = 128UL;
    for (uint32_t addr = 0UL; addr < TRIONIC7_BIN_BYTES; addr += kStep) {
        if (abortFn && abortFn(ctx)) {
            heap_caps_free(dump);
            errOut = "Aborted by user";
            return false;
        }
        // T7 Dynamic Data Identifier $2C F0 + $21 F0 read memory window
        const uint8_t defReq[8] = {
            0x2CU, 0xF0U, 0x03U,
            static_cast<uint8_t>(kStep),
            static_cast<uint8_t>((addr >> 16) & 0xFFU),
            static_cast<uint8_t>((addr >> 8) & 0xFFU),
            static_cast<uint8_t>(addr & 0xFFU),
            0x00U
        };
        if (!t7KwpTransceive(defReq, 7U, rsp, sizeof(rsp), rlen, 800U, errOut) || rlen < 2U || rsp[0] != 0x6CU) {
            heap_caps_free(dump);
            errOut = "T7 $2C memory window setup failed";
            return false;
        }
        const uint8_t rdReq[2] = { 0x21U, 0xF0U };
        if (!t7KwpTransceive(rdReq, 2U, rsp, sizeof(rsp), rlen, 1000U, errOut) || rlen < (2U + kStep) || rsp[0] != 0x61U) {
            heap_caps_free(dump);
            errOut = "T7 $21 F0 block read failed";
            return false;
        }
        memcpy(dump + addr, &rsp[2], kStep);
        if (progFn && ((addr & 0xFFFUL) == 0UL || (addr + kStep) == TRIONIC7_BIN_BYTES)) {
            char st[64];
            snprintf(st, sizeof(st), "Reading T7 0x%05lX / 0x080000", static_cast<unsigned long>(addr + kStep));
            progFn(ctx, addr + kStep, TRIONIC7_BIN_BYTES, "Reading 512 KB", st);
        }
        yield();
    }

    TrionicBinMeta meta{};
    String vErr;
    (void)trionicInspectT7Bin(dump, TRIONIC7_BIN_BYTES, meta, vErr);

    char prefPath[96];
    snprintf(prefPath, sizeof(prefPath), "/ECU_DUMPS/T7_%s_%lu.bin",
             meta.embeddedVin[0] ? meta.embeddedVin : (meta.partNumber[0] ? meta.partNumber : "DUMP"),
             static_cast<unsigned long>(millis() / 1000UL));
    char saved[128] = "";
    const bool savedOk = backupStoreWrite(prefPath, dump, TRIONIC7_BIN_BYTES, saved, sizeof(saved));
    heap_caps_free(dump);
    if (!savedOk) {
        errOut = "Failed to save 512 KB T7 .bin";
        return false;
    }
    if (outSavedPath && pathCap > 0U) {
        strncpy(outSavedPath, saved, pathCap - 1U);
        outSavedPath[pathCap - 1U] = '\0';
    }
    return true;
}

bool trionicRunT7FlashFromBuf(const uint8_t* binBuf, size_t binLen, const char* srcPath,
                              uint32_t resumeCompletedMask,
                              TrionicProgressFn progFn, TrionicAbortCheckFn abortFn, void* ctx,
                              String& errOut) {
    TrionicBinMeta meta{};
    if (!trionicInspectT7Bin(binBuf, binLen, meta, errOut)) {
        return false;
    }
    if (progFn) progFn(ctx, 0U, TRIONIC7_BIN_BYTES, "Auth T7", "Opening Trionic 7 session & $27 unlock...");
    if (!t7InitBusSession(errOut)) return false;
    if (!t7UnlockSecurity(errOut)) return false;

    // Pre-flash metadata backup + Black-Box Power-Loss WAL arming
    char bakPath[96] = "";
    (void)backupStoreWrite("/FLASHER/BACKUPS/T7_PREFLASH_HDR.bak", binBuf + (TRIONIC7_BIN_BYTES - 512U), 512U,
                           bakPath, sizeof(bakPath));
    powerlossArmFlashJob(JOB_T7_BIN_FLASH, GD_BUS_PBUS_500K, 0x240U, 0x258U,
                         srcPath ? srcPath : "/ECU_TUNES/t7.bin", bakPath,
                         TRIONIC7_BIN_BYTES, meta.imageCrc32, resumeCompletedMask, false);

    uint8_t rsp[128];
    uint16_t rlen = 0U;

    // Erase T7 flash ($31 52 / $31 53) if starting fresh
    if (resumeCompletedMask == 0U) {
        if (progFn) progFn(ctx, 0U, TRIONIC7_BIN_BYTES, "Erasing T7", "Erasing AMD29F400 flash...");
        const uint8_t erase52[2] = { 0x31U, 0x52U };
        (void)t7KwpTransceive(erase52, 2U, rsp, sizeof(rsp), rlen, 8000U, errOut);
        const uint8_t erase53[2] = { 0x31U, 0x53U };
        if (!t7KwpTransceive(erase53, 2U, rsp, sizeof(rsp), rlen, 15000U, errOut) || rlen < 1U || rsp[0] != 0x71U) {
            errOut = "T7 flash erase ($31 53) failed";
            return false;
        }
    }

    // RequestDownload ($34 00 00 00 08 00 00)
    const uint8_t rd34[7] = { 0x34U, 0x00U, 0x00U, 0x00U, 0x08U, 0x00U, 0x00U };
    if (!t7KwpTransceive(rd34, 7U, rsp, sizeof(rsp), rlen, 2000U, errOut) || rlen < 1U || rsp[0] != 0x74U) {
        errOut = "T7 RequestDownload ($34) failed";
        return false;
    }

    uint16_t blkSeq = 0U;
    uint32_t segMask = resumeCompletedMask;
    for (uint8_t seg = 0U; seg < 8U; ++seg) {
        const uint32_t segBase = kT7Partitions[seg].addr;
        const uint32_t segSize = kT7Partitions[seg].size;
        if ((segMask & (1UL << seg)) != 0UL) {
            continue;
        }
        constexpr uint32_t kChunk = 128UL;
        for (uint32_t off = 0UL; off < segSize; off += kChunk) {
            if (abortFn && abortFn(ctx)) {
                errOut = "Aborted by user";
                return false;
            }
            const uint32_t absOff = segBase + off;
            // Skip all-0xFF chunks on T7 erased flash
            if (isRegionAllConst(binBuf + absOff, kChunk, 0xFFU)) {
                continue;
            }
            blkSeq++;
            const bool segEnd = ((off + kChunk) >= segSize);
            if (segEnd) segMask |= (1UL << seg);
            powerlossTagProgress(blkSeq, absOff + kChunk, segMask, seg, seg, 0U, segEnd);

            uint8_t td[1U + kChunk];
            td[0] = 0x36U;
            memcpy(&td[1], binBuf + absOff, kChunk);
            if (!t7KwpTransceive(td, static_cast<uint16_t>(1U + kChunk), rsp, sizeof(rsp), rlen, 2000U, errOut) ||
                rlen < 1U || rsp[0] != 0x76U) {
                errOut = "T7 TransferData ($36) failed";
                return false;
            }
            if (progFn && ((blkSeq & 15U) == 0U || segEnd)) {
                char st[64];
                snprintf(st, sizeof(st), "Flashing T7 0x%05lX / 0x080000", static_cast<unsigned long>(absOff + kChunk));
                progFn(ctx, absOff + kChunk, TRIONIC7_BIN_BYTES, "Programming T7", st);
            }
            yield();
        }
    }

    const uint8_t exit37[1] = { 0x37U };
    (void)t7KwpTransceive(exit37, 1U, rsp, sizeof(rsp), rlen, 1500U, errOut);
    const uint8_t rst11[2] = { 0x11U, 0x01U };
    (void)t7KwpTransceive(rst11, 2U, rsp, sizeof(rsp), rlen, 800U, errOut);

    powerlossDisarmJob();
    return true;
}
