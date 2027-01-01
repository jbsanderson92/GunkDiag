/*
 * GunkDiag(TM) - Clean-Room PCMCIA SSA Sector Geometry & Slot Validators
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure structural inspection of the 714-byte SSA authorization block on a
 * user-supplied tech2.bin card. Contains zero embedded $27 seed-key tables
 * and zero hardcoded cipher constants.
 */
#pragma once
#ifndef GUNKDIAG_SSA_RECORD_TYPES_H_
#define GUNKDIAG_SSA_RECORD_TYPES_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

class SsaRecordFmt {
public:
    static constexpr uint32_t SSA_OFFSET = 0x00FE0000UL;
    static constexpr size_t   SSA_LEN    = 714U;

    struct AuthSummary {
        uint8_t vinsFound;
        uint8_t vinsMissing;
        uint8_t seedsSolved;
        char    firstVin[18];
        char    firstImmo[5];
        char    firstInfo[5];
    };

    static bool isBuiltin68kAlgo(uint16_t algo) {
        return (algo == 0xFF01U) || (algo == 0xFF02U) || ((algo & 0xFFU) == 0U);
    }

    static uint16_t calcBuiltin68kSeedKey(uint16_t seed, uint16_t algo, uint16_t extractedXor) {
        if (algo == 0xFF01U) return static_cast<uint16_t>(~(seed ^ extractedXor));
        if (algo == 0xFF02U) return seed;
        return static_cast<uint16_t>(~seed);
    }

    static bool isBuiltin68kSolved(uint16_t seed, uint16_t algo, uint16_t key) {
        if (algo == 0xFF02U) return key == seed;
        if ((algo & 0xFFU) == 0U) return key == static_cast<uint16_t>(~seed);
        return (key != 0x0000U) && (key != 0xFFFFU);
    }

    static uint16_t calcFourRoundFromTable(uint16_t seed, uint16_t algo,
                                           const uint8_t* tbl0,
                                           const uint8_t* tbl1,
                                           const uint8_t* tbl2) {
        if (!tbl0 || !tbl1 || !tbl2) return 0U;
        if (algo == 0x03FCU) algo = 0x034FU;
        uint16_t val = seed;
        const uint8_t hiLo = static_cast<uint8_t>((algo >> 8) & 0x0FU);
        const uint8_t hiHi = static_cast<uint8_t>((algo >> 12) & 0x0FU);
        const uint8_t* tbl = (hiLo == 3U) ? ((hiHi == 1U) ? tbl2 : tbl1) : tbl0;
        const size_t off   = static_cast<size_t>(algo & 0xFFU) * 13U;

        for (uint8_t step = 0U; step < 4U; step++) {
            const uint8_t  op   = tbl[off + 1U + step * 3U];
            const uint8_t  a0   = tbl[off + 2U + step * 3U];
            const uint8_t  a1   = tbl[off + 3U + step * 3U];
            const uint16_t be16 = static_cast<uint16_t>((static_cast<uint16_t>(a0) << 8) | a1);
            const uint16_t le16 = static_cast<uint16_t>(a0 | (static_cast<uint16_t>(a1) << 8));
            switch (op) {
                case 0x05: val = static_cast<uint16_t>((val << 8) | (val >> 8)); break;
                case 0x14: val = static_cast<uint16_t>(val + be16); break;
                case 0x2A: val = static_cast<uint16_t>(~val); if (a0 < a1) val++; break;
                case 0x37: val &= le16; break;
                case 0x4C: { const uint8_t s = a0 & 0x0FU; if (s) val = static_cast<uint16_t>((val << s) | (val >> (16U - s))); break; }
                case 0x52: val |= le16; break;
                case 0x6B: { const uint8_t s = a1 & 0x0FU; if (s) val = static_cast<uint16_t>((val >> s) | (val << (16U - s))); break; }
                case 0x75: val = static_cast<uint16_t>(val + le16); break;
                case 0x7E: val = static_cast<uint16_t>((val << 8) | (val >> 8)); val = static_cast<uint16_t>(val + ((a0 < a1) ? le16 : be16)); break;
                case 0x98: val = static_cast<uint16_t>(val - be16); break;
                case 0xF8: val = static_cast<uint16_t>(val - le16); break;
                default:   break;
            }
        }
        return val;
    }

    static bool isValidVinSlot(const uint8_t* slot) {
        if (!slot || slot[0] == 0xFFU || slot[0] == 0x00U) return false;
        for (uint8_t i = 0U; i < 17U; i++) {
            const uint8_t c = slot[i];
            if (c <= 0x20U || c >= 0x7FU) return false;
        }
        return true;
    }

    static bool isValidTisSerial(const uint8_t s10[10]) {
        if (!s10 || s10[0] != 'S') return false;
        bool nonZeroDigit = false;
        for (uint8_t i = 1U; i < 10U; i++) {
            if (s10[i] < '0' || s10[i] > '9') return false;
            if (s10[i] != '0') nonZeroDigit = true;
        }
        return nonZeroDigit;
    }

    static bool isValidSeedSlot(const uint8_t slot[8]) {
        if (!slot) return false;
        const uint32_t algo32 = (static_cast<uint32_t>(slot[0]) << 24) |
                                (static_cast<uint32_t>(slot[1]) << 16) |
                                (static_cast<uint32_t>(slot[2]) << 8)  |
                                static_cast<uint32_t>(slot[3]);
        if (algo32 == 0xFFFFFFFFUL || algo32 == 0x00000000UL) return false;
        if ((algo32 >> 16) == 0xFFFFU) return false;
        return true;
    }

    static uint8_t countValidSeedSlots(const uint8_t ssa[SSA_LEN]) {
        uint8_t cnt = 0U;
        for (uint8_t i = 0U; i < 51U; i++) {
            if (isValidSeedSlot(ssa + 0x132U + (i * 8U))) cnt++;
        }
        return cnt;
    }
};

#ifndef GUNKDIAG_ICM2_MARKET_DEFINED
#define GUNKDIAG_ICM2_MARKET_DEFINED
enum class Icm2Market : uint8_t {
    EU_METRIC = 0,
    UK_MIXED  = 1,
    US_2006   = 2
};
#endif

#endif // GUNKDIAG_SSA_RECORD_TYPES_H_
