/*
 * GunkDiag(TM) - In-Vehicle 03_CIM (12842079AA) $23 NVM Shadow Inspector & Backup Codec
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "cim_nvm_codec.h"
#include <string.h>

namespace CimNvmCodec {

const BlockDesc kBlocks[TOTAL_BLOCKS] = {
    { 0x00, 28, 0x12D4, 0x01B, 0x01B, false, "SYS CFG / VIN" },
    { 0x01, 42, 0x12F2, 0x057, 0x083, false, "SAS CALIBRATION" },
    { 0x02,  8, 0x131E, 0x0AF, 0x0B9, true,  "4B CODE + STATE" },
    { 0x03,  2, 0x1328, 0x0C3, 0x0C3, false, "FLAGS / STATE" },
    { 0x04, 20, 0x132C, 0x0C7, 0x0DD, true,  "ISK + ENV" },
    { 0x05,  8, 0x1342, 0x0F3, 0x0F3, false, "COUNTERS" },
    { 0x06, 35, 0x134C, 0x0FD, 0x122, true,  "KEY VAULT + CNT" },
    { 0x07, 23, 0x1371, 0x147, 0x147, true,  "REMOTE SLOTS" },
    { 0x08, 20, 0x138A, 0x160, 0x160, false, "PART / CAL META" },
    { 0x09, 20, 0x13A0, 0x176, 0x18C, true,  "ROLLING CTRS" },
    { 0x0A,  5, 0x13B6, 0x1A2, 0x1A9, true,  "IMMO LEARN ST" },
    { 0x0B,  6, 0x13BD, 0x1B0, 0x1B0, true,  "IMMO INIT SEED" },
    { 0x0C,  5, 0x13C5, 0x1B8, 0x1B8, false, "VARIANT FLAGS" },
    { 0x0D,  5, 0x13CC, 0x1BF, 0x1C6, true,  "SCL PAIRING" },
    { 0x0E, 12, 0x13D3, 0x1E5, 0x1E5, true,  "T8 BACKUP MIRR" },
    { 0x0F,  4, 0x13E1, 0x1F3, 0x1F9, false, "MARRIED MASKS" }
};

const uint8_t kBlk0BDefault[6] = { 0x01, 0x02, 0x03, 0x00, 0x05, 0x06 };

namespace {

static inline uint16_t crc16StepByte(uint16_t c) {
    for (int k = 0; k < 8; ++k) {
        c = (c & 1U) ? static_cast<uint16_t>((c >> 1U) ^ 0x8408U)
                     : static_cast<uint16_t>(c >> 1U);
    }
    return c;
}

static inline uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8U));
}

static inline void writeLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

static bool blockCopyValid(const uint8_t buf[EEPROM_SIZE], uint16_t ee, uint8_t len) {
    return readLe16(&buf[ee + len]) == crc16Mcrf4xx(&buf[ee], len);
}

static void refreshBlockCrc(uint8_t buf[EEPROM_SIZE], const BlockDesc& d) {
    const uint16_t crc = crc16Mcrf4xx(&buf[d.ee1], d.len);
    writeLe16(&buf[d.ee1 + d.len], crc);
    if (d.ee2 != d.ee1) {
        memcpy(&buf[d.ee2], &buf[d.ee1], d.len);
        writeLe16(&buf[d.ee2 + d.len], crc);
    }
}

static void fillReportFromPlain(const uint8_t plain[EEPROM_SIZE], Report& out) {
    uint8_t valid24 = 0U;
    uint8_t valid16 = 0U;
    for (size_t i = 0U; i < TOTAL_BLOCKS; ++i) {
        const BlockDesc& d = kBlocks[i];
        BlockStatus& s = out.blocks[i];
        s.blockId = d.id;
        s.len = d.len;
        s.ramAddr = d.ramAddr;
        s.ee1 = d.ee1;
        s.ee2 = d.ee2;
        s.dualCopy = (d.ee2 != d.ee1);
        s.clearedOnDefault = d.clearedOnDefault;
        s.label = d.label;

        s.calcCrc1 = crc16Mcrf4xx(&plain[d.ee1], d.len);
        s.storedCrc1 = readLe16(&plain[d.ee1 + d.len]);
        s.crc1Ok = (s.calcCrc1 == s.storedCrc1);
        if (s.crc1Ok) valid24++;

        if (s.dualCopy) {
            s.calcCrc2 = crc16Mcrf4xx(&plain[d.ee2], d.len);
            s.storedCrc2 = readLe16(&plain[d.ee2 + d.len]);
            s.crc2Ok = (s.calcCrc2 == s.storedCrc2);
            if (s.crc2Ok) valid24++;
        } else {
            s.calcCrc2 = s.calcCrc1;
            s.storedCrc2 = s.storedCrc1;
            s.crc2Ok = s.crc1Ok;
        }
        if (s.crc1Ok || s.crc2Ok) valid16++;
    }
    out.validCrcs24 = valid24;
    out.validBlocks16 = valid16;

    const BlockDesc& b2 = kBlocks[2];
    const uint16_t b2Off = out.blocks[2].crc1Ok ? b2.ee1 : (out.blocks[2].crc2Ok ? b2.ee2 : b2.ee1);
    memcpy(out.pin4, &plain[b2Off], 4U);

    const BlockDesc& b6 = kBlocks[6];
    const uint16_t b6Off = out.blocks[6].crc1Ok ? b6.ee1 : (out.blocks[6].crc2Ok ? b6.ee2 : b6.ee1);
    memcpy(out.keyIds, &plain[b6Off + 6U], 20U);
    out.keyCount = plain[b6Off + 26U];
    if (out.keyCount > 5U) {
        uint8_t c = 0U;
        for (int i = 0; i < 5; ++i) {
            const uint8_t* k = out.keyIds[i];
            if ((k[0] | k[1] | k[2] | k[3]) != 0U &&
                !(k[0] == 0xFF && k[1] == 0xFF && k[2] == 0xFF && k[3] == 0xFF)) {
                c++;
            }
        }
        out.keyCount = c;
    }

    const BlockDesc& bf = kBlocks[15];
    const uint16_t bfOff = out.blocks[15].crc1Ok ? bf.ee1 : (out.blocks[15].crc2Ok ? bf.ee2 : bf.ee1);
    out.mask4C = plain[bfOff + 0U];
    out.mask4B = plain[bfOff + 1U];
    out.mask4A = plain[bfOff + 2U];

    out.vin[0] = '\0';
    const BlockDesc& b0 = kBlocks[0];
    for (int off = 0; off + 17 <= static_cast<int>(b0.len); ++off) {
        if (memcmp(&plain[b0.ee1 + off], "YS3", 3) == 0 && isPrintableVin17(&plain[b0.ee1 + off], 17U)) {
            memcpy(out.vin, &plain[b0.ee1 + off], 17U);
            out.vin[17] = '\0';
            break;
        }
    }
    if (!out.vin[0]) {
        for (int off = 0; off <= static_cast<int>(EEPROM_SIZE) - 17; ++off) {
            if (memcmp(&plain[off], "YS3", 3) == 0 && isPrintableVin17(&plain[off], 17U)) {
                memcpy(out.vin, &plain[off], 17U);
                out.vin[17] = '\0';
                break;
            }
        }
    }
    if (!out.vin[0]) {
        strncpy(out.vin, "<BLANK/DEFAULT>", sizeof(out.vin) - 1U);
        out.vin[sizeof(out.vin) - 1U] = '\0';
    }
}

} // namespace

uint16_t crc16Mcrf4xx(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc = static_cast<uint16_t>((crc >> 8U) ^ crc16StepByte(static_cast<uint16_t>((crc ^ data[i]) & 0xFFU)));
    }
    return crc;
}

uint8_t countValidCrcs24(const uint8_t buf[EEPROM_SIZE]) {
    uint8_t ok = 0U;
    for (size_t i = 0U; i < TOTAL_BLOCKS; ++i) {
        const BlockDesc& d = kBlocks[i];
        if (blockCopyValid(buf, d.ee1, d.len)) ok++;
        if (d.ee2 != d.ee1 && blockCopyValid(buf, d.ee2, d.len)) ok++;
    }
    return ok;
}

uint8_t countValidBlocks16(const uint8_t buf[EEPROM_SIZE]) {
    uint8_t ok = 0U;
    for (size_t i = 0U; i < TOTAL_BLOCKS; ++i) {
        const BlockDesc& d = kBlocks[i];
        const bool ok1 = blockCopyValid(buf, d.ee1, d.len);
        const bool ok2 = (d.ee2 != d.ee1) && blockCopyValid(buf, d.ee2, d.len);
        if (ok1 || ok2) ok++;
    }
    return ok;
}

void wordSwap512(const uint8_t in[EEPROM_SIZE], uint8_t out[EEPROM_SIZE]) {
    for (size_t i = 0U; i < EEPROM_SIZE; i += 2U) {
        out[i]     = in[i + 1U];
        out[i + 1] = in[i];
    }
}

bool isPrintableVin17(const uint8_t* p, size_t len) {
    if (!p || len < 17U) return false;
    bool hasAlpha = false;
    for (size_t i = 0U; i < 17U; ++i) {
        const uint8_t c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) return false;
        if (c >= 'A' && c <= 'Z') hasAlpha = true;
    }
    return hasAlpha;
}

bool inspectAndDecode(const uint8_t raw512[EEPROM_SIZE],
                      uint8_t plainOut512[EEPROM_SIZE],
                      uint8_t scratch512[EEPROM_SIZE],
                      Report& out) {
    memset(&out, 0, sizeof(out));

    if (countValidCrcs24(raw512) >= MIN_VALID_CRCS) {
        memcpy(plainOut512, raw512, EEPROM_SIZE);
        out.isXorMasked   = false;
        out.isWordSwapped = false;
        fillReportFromPlain(plainOut512, out);
        return true;
    }

    wordSwap512(raw512, scratch512);
    if (countValidCrcs24(scratch512) >= MIN_VALID_CRCS) {
        memcpy(plainOut512, scratch512, EEPROM_SIZE);
        out.isXorMasked   = false;
        out.isWordSwapped = true;
        fillReportFromPlain(plainOut512, out);
        return true;
    }

    memcpy(plainOut512, raw512, EEPROM_SIZE);
    fillReportFromPlain(plainOut512, out);
    return false;
}

bool assembleFromLive23(const uint8_t* hdr27,
                        size_t hdrLen,
                        const uint8_t shadow275[275],
                        uint8_t plainOut512[EEPROM_SIZE],
                        Report& out) {
    memset(&out, 0, sizeof(out));
    memset(plainOut512, 0xFF, EEPROM_SIZE);
    if (hdr27 && hdrLen > 0U) {
        const size_t n = (hdrLen > 27U) ? 27U : hdrLen;
        memcpy(plainOut512, hdr27, n);
    }
    for (size_t i = 0U; i < TOTAL_BLOCKS; ++i) {
        const BlockDesc& d = kBlocks[i];
        const size_t sOff = static_cast<size_t>(d.ramAddr - 0x12D4U);
        if (sOff + d.len > 275U) continue;
        memcpy(&plainOut512[d.ee1], &shadow275[sOff], d.len);
        refreshBlockCrc(plainOut512, d);
    }
    fillReportFromPlain(plainOut512, out);
    return (out.validCrcs24 == TOTAL_CRC_COPIES);
}

bool provisionDefaultImage(const uint8_t plainIn512[EEPROM_SIZE],
                           uint8_t plainOut512[EEPROM_SIZE],
                           bool keepVin,
                           bool keepScl) {
    memcpy(plainOut512, plainIn512, EEPROM_SIZE);

    const uint8_t healList[3] = { 0x01, 0x0F, 0x0D };
    for (int h = 0; h < 3; ++h) {
        const uint8_t idx = healList[h];
        if (idx == 0x0D && !keepScl) continue;
        const BlockDesc& d = kBlocks[idx];
        const bool ok1 = blockCopyValid(plainOut512, d.ee1, d.len);
        const bool ok2 = blockCopyValid(plainOut512, d.ee2, d.len);
        if (ok1 && !ok2) {
            memcpy(&plainOut512[d.ee2], &plainOut512[d.ee1], d.len + 2U);
        } else if (!ok1 && ok2) {
            memcpy(&plainOut512[d.ee1], &plainOut512[d.ee2], d.len + 2U);
        }
        refreshBlockCrc(plainOut512, d);
    }

    const uint8_t keepRefresh[4] = { 0x03, 0x05, 0x08, 0x0C };
    for (int k = 0; k < 4; ++k) {
        refreshBlockCrc(plainOut512, kBlocks[keepRefresh[k]]);
    }

    if (!keepVin) {
        const BlockDesc& b0 = kBlocks[0];
        int vinOff = -1;
        for (int off = 0; off + 17 <= static_cast<int>(b0.len); ++off) {
            if (isPrintableVin17(&plainOut512[b0.ee1 + off], 17U)) {
                vinOff = off;
                break;
            }
        }
        if (vinOff >= 0) {
            const size_t clrLen = (static_cast<size_t>(vinOff) + 18U <= b0.len) ? 18U : 17U;
            memset(&plainOut512[b0.ee1 + vinOff], 0x00, clrLen);
        } else {
            memset(&plainOut512[b0.ee1], 0x00, 18U);
        }
    }
    refreshBlockCrc(plainOut512, kBlocks[0]);

    const uint8_t zeroBlocks[8] = { 0x02, 0x04, 0x06, 0x07, 0x09, 0x0A, 0x0D, 0x0E };
    for (int i = 0; i < 8; ++i) {
        const uint8_t id = zeroBlocks[i];
        if (id == 0x0D && keepScl) continue;
        const BlockDesc& d = kBlocks[id];
        memset(&plainOut512[d.ee1], 0x00, d.len);
        refreshBlockCrc(plainOut512, d);
    }

    memcpy(&plainOut512[kBlocks[0x0B].ee1], kBlk0BDefault, 6U);
    refreshBlockCrc(plainOut512, kBlocks[0x0B]);

    return (countValidCrcs24(plainOut512) == TOTAL_CRC_COPIES);
}

void encodeForChip(const uint8_t plain512[EEPROM_SIZE],
                   uint8_t out512[EEPROM_SIZE],
                   bool applyXor,
                   const uint8_t key32[32],
                   bool applyWordSwap) {
    (void)applyXor;
    (void)key32;
    memcpy(out512, plain512, EEPROM_SIZE);
    if (applyWordSwap) {
        for (size_t i = 0U; i < EEPROM_SIZE; i += 2U) {
            const uint8_t tmp = out512[i];
            out512[i]     = out512[i + 1U];
            out512[i + 1] = tmp;
        }
    }
}

} // namespace CimNvmCodec
