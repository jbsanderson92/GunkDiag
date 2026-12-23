/*
 * GunkDiag(TM) - In-Vehicle 03_CIM (12842079AA) $23 NVM Shadow Inspector & Backup Codec
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Clean-room plaintext 512-byte NVM block layout & CRC-16/MCRF4XX validator for
 * in-vehicle GMLAN $23 RAM shadow backups and saved backup inspection.
 */
#pragma once
#ifndef GUNKDIAG_SAAB_DIAG_CIM_NVM_CODEC_H_
#define GUNKDIAG_SAAB_DIAG_CIM_NVM_CODEC_H_

#include <stddef.h>
#include <stdint.h>

namespace CimNvmCodec {

static constexpr size_t EEPROM_SIZE      = 512U;
static constexpr size_t TOTAL_BLOCKS     = 16U;
static constexpr size_t TOTAL_CRC_COPIES = 24U;
static constexpr size_t MIN_VALID_CRCS   = 16U;

struct BlockDesc {
    uint8_t     id;
    uint8_t     len;
    uint16_t    ramAddr;
    uint16_t    ee1;
    uint16_t    ee2;
    bool        clearedOnDefault;
    const char* label;
};

struct BlockStatus {
    uint8_t     blockId;
    uint8_t     len;
    uint16_t    ramAddr;
    uint16_t    ee1;
    uint16_t    ee2;
    bool        dualCopy;
    bool        crc1Ok;
    bool        crc2Ok;
    bool        clearedOnDefault;
    uint16_t    storedCrc1;
    uint16_t    calcCrc1;
    uint16_t    storedCrc2;
    uint16_t    calcCrc2;
    const char* label;
};

struct Report {
    uint8_t     validCrcs24;
    uint8_t     validBlocks16;
    bool        isXorMasked;
    bool        isWordSwapped;
    uint8_t     key32[32];
    uint8_t     pin4[4];
    uint8_t     keyCount;
    uint8_t     keyIds[5][4];
    uint8_t     mask4C;
    uint8_t     mask4B;
    uint8_t     mask4A;
    char        vin[18];
    BlockStatus blocks[TOTAL_BLOCKS];
};

extern const BlockDesc kBlocks[TOTAL_BLOCKS];
extern const uint8_t   kBlk0BDefault[6];

uint16_t crc16Mcrf4xx(const uint8_t* data, size_t len);
uint8_t  countValidCrcs24(const uint8_t buf[EEPROM_SIZE]);
uint8_t  countValidBlocks16(const uint8_t buf[EEPROM_SIZE]);
void     wordSwap512(const uint8_t in[EEPROM_SIZE], uint8_t out[EEPROM_SIZE]);
bool     isPrintableVin17(const uint8_t* p, size_t len);

bool inspectAndDecode(const uint8_t raw512[EEPROM_SIZE],
                      uint8_t plainOut512[EEPROM_SIZE],
                      uint8_t scratch512[EEPROM_SIZE],
                      Report& out);

bool assembleFromLive23(const uint8_t* hdr27,
                        size_t hdrLen,
                        const uint8_t shadow275[275],
                        uint8_t plainOut512[EEPROM_SIZE],
                        Report& out);

bool provisionDefaultImage(const uint8_t plainIn512[EEPROM_SIZE],
                           uint8_t plainOut512[EEPROM_SIZE],
                           bool keepVin,
                           bool keepScl);

void encodeForChip(const uint8_t plain512[EEPROM_SIZE],
                   uint8_t out512[EEPROM_SIZE],
                   bool applyXor,
                   const uint8_t key32[32],
                   bool applyWordSwap);

} // namespace CimNvmCodec

#endif // GUNKDIAG_SAAB_DIAG_CIM_NVM_CODEC_H_
