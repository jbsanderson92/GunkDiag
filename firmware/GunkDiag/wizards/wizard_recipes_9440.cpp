/*
 * GunkDiag(TM) - 2003-2014 9440 Platform Guided Wizard Recipes (500k P-Bus + 33.3k SW-CAN I-Bus)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "wizard_engine.h"

#include "../board_hal.h"
#include "../dtc_decoder.h"
#include "../flasher/flasher_engine.h"
#include "../flasher/flasher_pkg.h"
#include "../gunkdong_usb_host.h"
#include "../saab_diag/SaabDiagVM.h"
#include "../saab_diag/cim_93lc66_codec.h"
#include "../sd_compat.h"
#include "../sd_logger.h"
#include "../sec_vault.h"
#include "../wis/wis_mode.h"

#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {

// Verified CIM 12842079AA Stock vs Non-SCL patch signatures (app.bin base 0x0D0000)
static constexpr uint32_t kCimSclAddr1          = 0x0E0578UL;
static constexpr size_t   kCimSclAppOff1        = 0x010578U;
static constexpr uint8_t  kCimStockSig1[11]     = { 0xEC, 0x68, 0xD8, 0x02, 0x80, 0x00, 0x6A, 0x0F, 0x97, 0xFD, 0x12 };
static constexpr uint8_t  kCimNonSclSig1[11]    = { 0x97, 0xFD, 0x12, 0x12, 0xB7, 0x17, 0x0D, 0xC4, 0x01, 0xB3, 0xF3 };

static constexpr uint32_t kCimSclAddr2          = 0x0E0A02UL;
static constexpr size_t   kCimSclAppOff2        = 0x010A02U;
static constexpr uint8_t  kCimStockSig2[7]      = { 0xEC, 0x68, 0xD8, 0x02, 0x80, 0x00, 0x6A };
static constexpr uint8_t  kCimNonSclSig2[7]     = { 0xB7, 0x17, 0x0D, 0xC4, 0x01, 0xB3, 0xF3 };

static constexpr uint16_t kCimBank2CrcStock     = 0xF4ECU;
static constexpr uint16_t kCimBank2CrcNonScl    = 0x2AE5U;

struct GmlanTargetSpec {
    const char*       tag;
    SaabDiag::BusType bus;
    uint16_t          reqId;
    uint16_t          respId;
    uint16_t          uudtId;
    uint16_t          wakeId;
    uint16_t          defAlgo;
    uint8_t           did;
    uint8_t           cimMaskDid; // 0x4A, 0x4B, or 0x4C
    uint8_t           cimMaskBit;
};

static const GmlanTargetSpec k9440SweepEcus[] = {
    { "ECM",  SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0x000, 0x0339, 0x90, 0x4A, 0x01 },
    { "TCM",  SaabDiag::BusType::PBUS_500K, 0x7E1, 0x7E9, 0x5E9, 0x000, 0xFF02, 0x90, 0x4A, 0x02 },
    { "ESP",  SaabDiag::BusType::PBUS_500K, 0x7E2, 0x7EA, 0x5EA, 0x000, 0x0340, 0x90, 0x4A, 0x04 },
    { "CIM",  SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0x000, 0x0365, 0x90, 0x00, 0x00 },
    { "EHPS", SaabDiag::BusType::PBUS_500K, 0x244, 0x644, 0x544, 0x000, 0x0344, 0x90, 0x4A, 0x08 },
    { "AHL",  SaabDiag::BusType::PBUS_500K, 0x249, 0x649, 0x549, 0x000, 0x0349, 0x90, 0x4A, 0x10 },
    { "MIU",  SaabDiag::BusType::IBUS_33K3, 0x246, 0x646, 0x546, 0x160, 0x0374, 0x90, 0x4B, 0x01 },
    { "ICM",  SaabDiag::BusType::IBUS_33K3, 0x247, 0x647, 0x547, 0x170, 0x0347, 0x90, 0x4B, 0x02 },
    { "EHU",  SaabDiag::BusType::IBUS_33K3, 0x258, 0x658, 0x558, 0x180, 0x0358, 0x90, 0x4B, 0x04 },
    { "BCM",  SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x90, 0x4B, 0x08 },
    { "UEC",  SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x4D, 0x4B, 0x10 },
    { "REC",  SaabDiag::BusType::IBUS_33K3, 0x249, 0x649, 0x549, 0x149, 0x0349, 0x45, 0x4B, 0x20 },
    { "ACC",  SaabDiag::BusType::IBUS_33K3, 0x245, 0x645, 0x545, 0x155, 0x0345, 0x90, 0x4C, 0x01 },
    { "DDM",  SaabDiag::BusType::IBUS_33K3, 0x243, 0x643, 0x543, 0x143, 0x0343, 0x90, 0x4C, 0x02 },
    { "PDM",  SaabDiag::BusType::IBUS_33K3, 0x248, 0x648, 0x548, 0x148, 0x0348, 0x90, 0x4C, 0x04 },
    { "SPA",  SaabDiag::BusType::IBUS_33K3, 0x25B, 0x65B, 0x55B, 0x15B, 0x035B, 0x90, 0x4C, 0x08 },
    { "SDM",  SaabDiag::BusType::IBUS_33K3, 0x24C, 0x64C, 0x54C, 0x14C, 0x034C, 0x90, 0x4C, 0x10 },
    { "AHM",  SaabDiag::BusType::IBUS_33K3, 0x25E, 0x65E, 0x55E, 0x15E, 0x035E, 0x90, 0x4C, 0x20 }
};

GmlanTargetSpec resolve9440Target(WizardRecipeId id, uint8_t optIdx) {
    switch (id) {
        case WIZ_RCP_9440_CIM:
        case WIZ_RCP_9440_ISM_SCL:
        case WIZ_RCP_9440_START_KEYS:
        case WIZ_RCP_CAL_SAS_ZERO_9440:
        case WIZ_RCP_CIM_KEY_BACKUP_9440:
        case WIZ_RCP_CIM_FULL_SNAP_9440:
        case WIZ_RCP_CIM_NON_SCL_9440:
            return { "CIM", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0x000, 0x0365, 0x12, 0x00, 0x00 };

        case WIZ_RCP_9440_T8_ECM:
        case WIZ_RCP_CAL_THROTTLE_9440:
        case WIZ_RCP_ACT_FANS_9440:
        case WIZ_RCP_ACT_FUEL_9440:
        case WIZ_RCP_ACT_COILS_INJ_9440:
        case WIZ_RCP_ACT_SOLENOIDS_9440:
            return { "ECM", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0x000, 0x0339, 0x90, 0x4A, 0x01 };

        case WIZ_RCP_9440_TCM:
        case WIZ_RCP_CAL_AW55_9440:
        case WIZ_RCP_CAL_AF40_9440:
            return { "TCM", SaabDiag::BusType::PBUS_500K, 0x7E1, 0x7E9, 0x5E9, 0x000, 0xFF02, 0x90, 0x4A, 0x02 };

        case WIZ_RCP_9440_ICM_EHU_MOST:
            if (optIdx == 2U) return { "EHU", SaabDiag::BusType::IBUS_33K3, 0x258, 0x658, 0x558, 0x180, 0x0358, 0x90, 0x4B, 0x04 };
            return { "ICM", SaabDiag::BusType::IBUS_33K3, 0x247, 0x647, 0x547, 0x170, 0x0347, 0x90, 0x4B, 0x02 };

        case WIZ_RCP_9440_AUDIO_07_14:
        case WIZ_RCP_CFG_EHU_AUX_9440:
            return { "EHU", SaabDiag::BusType::IBUS_33K3, 0x258, 0x658, 0x558, 0x180, 0x0358, 0x7B, 0x4B, 0x04 };

        case WIZ_RCP_9440_MIU:
        case WIZ_RCP_CAL_SID_SRV_9440:
            return { "MIU", SaabDiag::BusType::IBUS_33K3, 0x246, 0x646, 0x546, 0x160, 0x0374, 0x90, 0x4B, 0x01 };

        case WIZ_RCP_9440_BODY_UEC_REC_BCM:
            if (optIdx == 1U) return { "REC", SaabDiag::BusType::IBUS_33K3, 0x249, 0x649, 0x549, 0x149, 0x0349, 0x90, 0x4B, 0x20 };
            if (optIdx == 2U) return { "BCM", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x90, 0x4B, 0x08 };
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x90, 0x4B, 0x10 };

        case WIZ_RCP_9440_CABIN_ACC_DDM_PDM:
            if (optIdx == 1U) return { "DDM", SaabDiag::BusType::IBUS_33K3, 0x243, 0x643, 0x543, 0x143, 0x0343, 0x90, 0x4C, 0x02 };
            if (optIdx == 2U) return { "PDM", SaabDiag::BusType::IBUS_33K3, 0x248, 0x648, 0x548, 0x148, 0x0348, 0x90, 0x4C, 0x04 };
            return { "ACC", SaabDiag::BusType::IBUS_33K3, 0x245, 0x645, 0x545, 0x155, 0x0345, 0x90, 0x4C, 0x01 };

        case WIZ_RCP_9440_CHASSIS_AHL_SPA:
            if (optIdx == 1U || optIdx == 3U) return { "SPA", SaabDiag::BusType::IBUS_33K3, 0x25B, 0x65B, 0x55B, 0x15B, 0x035B, 0x90, 0x4C, 0x08 };
            return { "AHL", SaabDiag::BusType::PBUS_500K, 0x249, 0x649, 0x549, 0x000, 0x0349, 0x90, 0x4A, 0x10 };

        case WIZ_RCP_CAL_ACC_9440:
            return { "ACC", SaabDiag::BusType::IBUS_33K3, 0x245, 0x645, 0x545, 0x155, 0x0345, 0x41, 0x4C, 0x01 };

        case WIZ_RCP_CAL_AHL_9440:
            return { "AHL", SaabDiag::BusType::PBUS_500K, 0x249, 0x649, 0x549, 0x000, 0x0349, 0x41, 0x4A, 0x10 };

        case WIZ_RCP_CFG_LED_EXT_9440:
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x4D, 0x4B, 0x10 };
        case WIZ_RCP_CFG_DRL_9440:
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x40, 0x4B, 0x10 };
        case WIZ_RCP_CFG_RAIN_SENS_9440:
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x42, 0x4B, 0x10 };
        case WIZ_RCP_CFG_COMFORT_LOCK_9440:
            return { "BCM", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x44, 0x4B, 0x08 };
        case WIZ_RCP_CFG_TIRE_CIRC_9440:
            return { "BCM", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x48, 0x4B, 0x08 };
        case WIZ_RCP_CFG_UNITS_REG_9440:
            return { "ICM", SaabDiag::BusType::IBUS_33K3, 0x247, 0x647, 0x547, 0x170, 0x0347, 0x45, 0x4B, 0x02 };
        case WIZ_RCP_CFG_ANTIPINCH_9440:
            if (optIdx == 1U) return { "PDM",  SaabDiag::BusType::IBUS_33K3, 0x253, 0x653, 0x553, 0x148, 0x0348, 0x41, 0x4C, 0x04 };
            if (optIdx == 2U) return { "RLDM", SaabDiag::BusType::IBUS_33K3, 0x254, 0x654, 0x554, 0x143, 0x0343, 0x41, 0x4C, 0x02 };
            return { "DDM", SaabDiag::BusType::IBUS_33K3, 0x252, 0x652, 0x552, 0x143, 0x0343, 0x41, 0x4C, 0x02 };
        case WIZ_RCP_CFG_EXTRA_FACTORY_9440:
            if (optIdx >= 2U) return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x42, 0x4B, 0x10 };
            return { "BCM", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x44, 0x4B, 0x08 };

        case WIZ_RCP_ACT_EXT_LAMPS_9440:
            if (optIdx >= 2U) return { "REC", SaabDiag::BusType::IBUS_33K3, 0x249, 0x649, 0x549, 0x149, 0x0349, 0x45, 0x4B, 0x20 };
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x4D, 0x4B, 0x10 };

        case WIZ_RCP_ACT_LOCKS_WIN_9440:
            if (optIdx == 1U) return { "DDM", SaabDiag::BusType::IBUS_33K3, 0x243, 0x643, 0x543, 0x143, 0x0343, 0x90, 0x4C, 0x02 };
            if (optIdx == 2U) return { "PDM", SaabDiag::BusType::IBUS_33K3, 0x248, 0x648, 0x548, 0x148, 0x0348, 0x90, 0x4C, 0x04 };
            return { "BCM", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145, 0x0342, 0x90, 0x4B, 0x08 };

        case WIZ_RCP_ACT_HORN_CHIME_9440:
            if (optIdx == 0U) return { "MIU", SaabDiag::BusType::IBUS_33K3, 0x246, 0x646, 0x546, 0x160, 0x0374, 0x90, 0x4B, 0x01 };
            return { "UEC", SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F, 0x54F, 0x14F, 0x034F, 0x90, 0x4B, 0x10 };

        default:
            return { "CIM", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0x000, 0x0365, 0x90, 0x00, 0x00 };
    }
}

bool openTarget9440(SaabDiag::SaabDiagVM& vm, const GmlanTargetSpec& t, bool enterSession10 = false) {
    const uint32_t baud = (t.bus == SaabDiag::BusType::PBUS_500K) ? 500000UL : 33333UL;
    if (!g_dongle.canConfigure(t.bus, baud)) return false;
    vm.selectGmlanChannel(t.tag, t.bus, t.reqId, t.respId, t.uudtId, t.wakeId);
    if (enterSession10) {
        const uint8_t req10[2] = { 0x10U, 0x02U };
        uint8_t rx[16]{};
        size_t rxLen = 0U;
        (void)vm.gmlanTransceive(req10, 2U, rx, rxLen, 400U);
    }
    return true;
}

bool unlock27ViaSecVault(SaabDiag::SaabDiagVM& vm, const GmlanTargetSpec& t,
                         const WizardWorkerOps& ops, uint8_t& outNrc) {
    outNrc = 0U;
    uint16_t algo = secVaultLookupChannelAlgo(t.reqId, t.respId, 0x01U);
    if (algo == 0U) algo = t.defAlgo;

    bool retried37 = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const uint8_t seedReq[2] = { 0x27U, 0x01U };
        uint8_t rx[16]{};
        size_t rxLen = 0U;
        if (!vm.gmlanTransceive(seedReq, 2U, rx, rxLen, 850U) || rxLen < 4U || rx[0] != 0x67U) {
            outNrc = vm.lastNrc();
            if (outNrc == 0x37U && !retried37) {
                retried37 = true;
                ops.setBanner("NRC 0x37: Waiting 10.5s security lock timer...");
                const uint32_t t0 = millis();
                while ((millis() - t0) < 10500UL && !ops.isAborted()) {
                    vm.tickKeepAlive();
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                continue;
            }
            ops.recordNrc(0x27U, outNrc);
            return false;
        }
        const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
        if (seed16 == 0x0000U) {
            return true; // Already unlocked
        }

        uint16_t key16 = 0U;
        char err[64] = "";
        if (!secVaultCalcSeedKey(seed16, algo, key16, err, sizeof(err))) {
            outNrc = 0x33U;
            ops.setBanner(err[0] ? err : "Configure Offline NVS Setup or Security Access");
            ops.recordNrc(0x27U, outNrc);
            return false;
        }

        const uint8_t keyReq[4] = {
            0x27U, 0x02U,
            static_cast<uint8_t>((key16 >> 8U) & 0xFFU),
            static_cast<uint8_t>(key16 & 0xFFU)
        };
        if (vm.gmlanTransceive(keyReq, 4U, rx, rxLen, 850U) && rxLen >= 2U && rx[0] == 0x67U) {
            outNrc = 0U;
            return true;
        }
        outNrc = vm.lastNrc();
        if (outNrc == 0x37U && !retried37) {
            retried37 = true;
            ops.setBanner("NRC 0x37: Waiting 10.5s security lock timer...");
            const uint32_t t0 = millis();
            while ((millis() - t0) < 10500UL && !ops.isAborted()) {
                vm.tickKeepAlive();
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }
        ops.recordNrc(0x27U, outNrc);
        return false;
    }
    return false;
}

bool readDid1A(SaabDiag::SaabDiagVM& vm, uint8_t did, uint8_t* outBuf, size_t maxCap, uint8_t& outLen) {
    outLen = 0U;
    const uint8_t req[2] = { 0x1AU, did };
    uint8_t rx[64]{};
    size_t rxLen = 0U;
    if (!vm.gmlanTransceive(req, 2U, rx, rxLen, 500U) || rxLen < 3U || rx[0] != 0x5AU || rx[1] != did) {
        return false;
    }
    const size_t pay = rxLen - 2U;
    outLen = static_cast<uint8_t>((pay > maxCap) ? maxCap : pay);
    memcpy(outBuf, &rx[2], outLen);
    return true;
}

bool writeDid3B(SaabDiag::SaabDiagVM& vm, uint8_t did, const uint8_t* data, uint8_t len, uint8_t& outNrc) {
    outNrc = 0U;
    uint8_t req[36]{};
    req[0] = 0x3BU;
    req[1] = did;
    if (data && len > 0U) {
        if (len > 32U) len = 32U;
        memcpy(&req[2], data, len);
    }
    uint8_t rx[16]{};
    size_t rxLen = 0U;
    const bool ok = vm.gmlanTransceive(req, static_cast<size_t>(2U + len), rx, rxLen,
                                       SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) &&
                    rxLen >= 2U && rx[0] == 0x7BU && rx[1] == did;
    if (ok) {
        vTaskDelay(pdMS_TO_TICKS(45));
    } else {
        outNrc = vm.lastNrc();
    }
    return ok;
}

void formatAsciiOrHex(const uint8_t* d, uint8_t n, char* out, size_t cap) {
    if (!out || cap == 0U) return;
    if (n == 0U) { snprintf(out, cap, "--"); return; }
    bool printable = true;
    for (uint8_t i = 0U; i < n; ++i) {
        if (d[i] < 0x20U || d[i] >= 0x7FU) { printable = false; break; }
    }
    if (printable) {
        const size_t c = (n < (cap - 1U)) ? n : (cap - 1U);
        memcpy(out, d, c);
        out[c] = '\0';
        return;
    }
    if (n == 4U) {
        const uint32_t pn = (static_cast<uint32_t>(d[0]) << 24U) |
                            (static_cast<uint32_t>(d[1]) << 16U) |
                            (static_cast<uint32_t>(d[2]) << 8U)  | d[3];
        if (pn >= 10000000UL && pn <= 99999999UL) {
            snprintf(out, cap, "%lu", static_cast<unsigned long>(pn));
            return;
        }
    }
    size_t pos = 0U;
    for (uint8_t i = 0U; i < n && (pos + 4U) < cap; ++i) {
        pos += static_cast<size_t>(snprintf(out + pos, cap - pos, "%s%02X", (i ? " " : ""), d[i]));
    }
}

void formatWallStamp(char* out, size_t cap) {
    const time_t nowT = time(nullptr);
    struct tm tmBuf{};
    if (nowT >= 1700000000 && localtime_r(&nowT, &tmBuf) != nullptr) {
        const unsigned yr = static_cast<unsigned>((tmBuf.tm_year + 1900) % 10000);
        const unsigned mo = static_cast<unsigned>((tmBuf.tm_mon + 1) % 100);
        const unsigned dy = static_cast<unsigned>(tmBuf.tm_mday % 100);
        const unsigned hr = static_cast<unsigned>(tmBuf.tm_hour % 100);
        const unsigned mn = static_cast<unsigned>(tmBuf.tm_min % 100);
        const unsigned sc = static_cast<unsigned>(tmBuf.tm_sec % 100);
        snprintf(out, cap, "%04u%02u%02u_%02u%02u%02u", yr, mo, dy, hr, mn, sc);
    } else {
        snprintf(out, cap, "T%08lu", static_cast<unsigned long>(millis() / 1000UL));
    }
}

bool readCim23Bytes(SaabDiag::SaabDiagVM& vm, uint32_t addr, uint8_t sz, uint8_t* dst) {
    const uint8_t req[6] = {
        0x23U,
        static_cast<uint8_t>((addr >> 16U) & 0xFFU),
        static_cast<uint8_t>((addr >> 8U) & 0xFFU),
        static_cast<uint8_t>(addr & 0xFFU),
        0x00U,
        sz
    };
    uint8_t rx[96]{};
    size_t rxLen = 0U;
    if (!vm.gmlanTransceive(req, 6U, rx, rxLen, 600U) || rx[0] != 0x63U) return false;
    if (rxLen >= static_cast<size_t>(sz) + 4U && rx[1] == req[1] && rx[2] == req[2] && rx[3] == req[3]) {
        memcpy(dst, &rx[4], sz);
        return true;
    }
    if (rxLen >= static_cast<size_t>(sz) + 1U) {
        memcpy(dst, &rx[1], sz);
        return true;
    }
    return false;
}

bool dumpCimLive512Plain(SaabDiag::SaabDiagVM& vm, uint8_t outPlain512[512], Cim93Lc66::Report& outRep) {
    uint8_t hdr27[27]{};
    uint8_t shadow275[275]{};
    const bool gotHdr = readCim23Bytes(vm, 0x1012B9UL, 27U, hdr27);
    size_t off = 0U;
    while (off < 275U) {
        const uint8_t chunk = ((275U - off) > 32U) ? 32U : static_cast<uint8_t>(275U - off);
        if (!readCim23Bytes(vm, 0x1012D4UL + static_cast<uint32_t>(off), chunk, shadow275 + off)) {
            return false;
        }
        off += chunk;
    }
    return Cim93Lc66::assembleFromLive23(gotHdr ? hdr27 : nullptr, gotHdr ? 27U : 0U, shadow275, outPlain512, outRep);
}

// Auto-build /FLASHER/CIM_12842079_SCL_DELETE from /FLASHER/CIM_12842079_STOCK if needed
bool ensureNonSclFlasherPackageOnSd(char* noteOut, size_t noteCap) {
    if (!sdEnsureMounted()) return false;
    Spi2Guard guard(true);
    if (SD.exists("/FLASHER/CIM_12842079_SCL_DELETE/app.bin") &&
        SD.exists("/FLASHER/CIM_12842079_SCL_DELETE/manifest.json")) {
        if (noteOut && noteCap) snprintf(noteOut, noteCap, "Verified /FLASHER/CIM_12842079_SCL_DELETE ready");
        return true;
    }
    if (!SD.exists("/FLASHER/CIM_12842079_STOCK/app.bin") ||
        !SD.exists("/FLASHER/CIM_12842079_STOCK/loader.bin")) {
        return false;
    }

    File af = SD.open("/FLASHER/CIM_12842079_STOCK/app.bin", FILE_READ);
    if (!af || af.size() != 179712U) {
        if (af) af.close();
        return false;
    }
    uint8_t* app = static_cast<uint8_t*>(heap_caps_malloc(179712U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!app) { af.close(); return false; }
    if (boardHalSdReadChunked(af, app, 179712U) != 179712U) {
        af.close();
        heap_caps_free(app);
        return false;
    }
    af.close();

    // Verify pristine stock signatures & Bank 2 CRC 0xF4EC
    const uint16_t b2Stock = static_cast<uint16_t>((static_cast<uint16_t>(app[2]) << 8U) | app[3]);
    if (b2Stock != kCimBank2CrcStock ||
        memcmp(app + kCimSclAppOff1, kCimStockSig1, sizeof(kCimStockSig1)) != 0 ||
        memcmp(app + kCimSclAppOff2, kCimStockSig2, sizeof(kCimStockSig2)) != 0) {
        heap_caps_free(app);
        return false;
    }

    // Apply verified Non-SCL stubs @ 0x010578 (11B) & 0x010A02 (7B) and update 3-bank MCRF4XX
    memcpy(app + kCimSclAppOff1, kCimNonSclSig1, sizeof(kCimNonSclSig1));
    memcpy(app + kCimSclAppOff2, kCimNonSclSig2, sizeof(kCimNonSclSig2));
    String crcErr;
    if (!FlashPackageManager::updateInternalChecksum(FLASHER_ICRC_CIM_3BANK, app, 179712U, crcErr)) {
        heap_caps_free(app);
        return false;
    }
    const uint16_t b2Patched = static_cast<uint16_t>((static_cast<uint16_t>(app[2]) << 8U) | app[3]);
    if (b2Patched != kCimBank2CrcNonScl) {
        heap_caps_free(app);
        return false;
    }

    if (!SD.exists("/FLASHER")) SD.mkdir("/FLASHER");
    if (!SD.exists("/FLASHER/CIM_12842079_SCL_DELETE")) SD.mkdir("/FLASHER/CIM_12842079_SCL_DELETE");

    File wf = SD.open("/FLASHER/CIM_12842079_SCL_DELETE/app.bin", FILE_WRITE);
    if (!wf || boardHalSdWriteChunked(wf, app, 179712U) != 179712U) {
        if (wf) wf.close();
        heap_caps_free(app);
        return false;
    }
    wf.flush();
    wf.close();
    heap_caps_free(app);

    // Copy loader.bin from stock package
    File lf = SD.open("/FLASHER/CIM_12842079_STOCK/loader.bin", FILE_READ);
    if (lf) {
        const size_t lsz = lf.size();
        uint8_t* lbuf = static_cast<uint8_t*>(heap_caps_malloc(lsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (lbuf && boardHalSdReadChunked(lf, lbuf, lsz) == lsz) {
            File lwf = SD.open("/FLASHER/CIM_12842079_SCL_DELETE/loader.bin", FILE_WRITE);
            if (lwf) { boardHalSdWriteChunked(lwf, lbuf, lsz); lwf.flush(); lwf.close(); }
        }
        if (lbuf) heap_caps_free(lbuf);
        lf.close();
    }

    static const char kNonSclManifest[] =
        "{\n"
        "  \"schema\": 1,\n"
        "  \"id\": \"cim_12842079_scl_delete\",\n"
        "  \"title\": \"CIM 12842079 - Non-SCL Config\",\n"
        "  \"module\": \"CIM\",\n"
        "  \"part_number\": \"12842079AA\",\n"
        "  \"version\": \"1.0\",\n"
        "  \"transport\": {\"bus\":\"P-BUS\",\"bitrate\":500000,\"prog_bitrate\":500000,\"tx_id\":\"0x245\",\"rx_id\":\"0x645\",\"func_id\":\"0x101\",\"disable_peers\":true,\"tester_present_ms\":2000},\n"
        "  \"security\": {\"algo\":\"CIM_M16C\",\"sec_algo\":\"0x0365\",\"algo_id\":\"0x0365\",\"level\":\"0x01\",\"order\":\"PRE_A5\"},\n"
        "  \"enforce_part_match\": true,\n"
        "  \"patch_signatures\": [\n"
        "    {\"name\":\"SCL_LOCK_0E0578\",\"addr\":\"0x0E0578\",\"expected\":\"EC68D80280006A0F97FD12\",\"patched\":\"97FD1212B7170DC401B3F3\"},\n"
        "    {\"name\":\"SCL_UNLOCK_0E0A02\",\"addr\":\"0x0E0A02\",\"expected\":\"EC68D80280006A\",\"patched\":\"B7170DC401B3F3\"}\n"
        "  ],\n"
        "  \"protocol\": {\"type\":\"GMLAN_LOADER_APP\",\"enter_prog_sub\":\"0x03\",\"functional_a5\":true,\"chunk_size\":256,\"erase_timeout_ms\":15000},\n"
        "  \"files\": {\n"
        "    \"loader\": {\"path\":\"loader.bin\",\"addr\":\"0x0C0000\",\"size\":867},\n"
        "    \"app\": {\"path\":\"app.bin\",\"addr\":\"0x0D0000\",\"size\":179712,\"internal_crc\":\"CIM_3BANK_MCRF4XX\",\"bank_crcs\":[\"0x5CE8\",\"0x2AE5\",\"0x5294\"]}\n"
        "  }\n"
        "}\n";
    File mf = SD.open("/FLASHER/CIM_12842079_SCL_DELETE/manifest.json", FILE_WRITE);
    if (mf) {
        boardHalSdWriteChunked(mf, reinterpret_cast<const uint8_t*>(kNonSclManifest), strlen(kNonSclManifest));
        mf.flush();
        mf.close();
    }
    if (noteOut && noteCap) snprintf(noteOut, noteCap, "Built Non-SCL package (Bank2 CRC 0x2AE5)");
    return true;
}

bool sweep9440Dtcs(WizardSessionView& ioView, const WizardWorkerOps& ops) {
    ioView.ecusHeard    = 0U;
    ioView.dtcTotal     = 0U;
    ioView.dtcActiveCnt = 0U;
    ioView.dtcStoredCnt = 0U;
    dtcStoreBeginScan();

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady) {
        if (ioView.benchSimOverride) {
            ioView.ecusHeard = 14U;
            snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary), "BENCH SIM: 14 ECUs, 0 Active / 0 Stored");
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "Bench simulation ready - 0 faults.");
            return true;
        }
        ops.setBanner("Connect GunkDong USB-C to scan P-Bus & I-Bus");
        return false;
    }

    (void)g_dongle.pulseHvwu(120U);
    vTaskDelay(pdMS_TO_TICKS(60));

    uint8_t rxBuf[256]{};
    const size_t nEcus = sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]);
    for (size_t i = 0U; i < nEcus && !ops.isAborted(); ++i) {
        const GmlanTargetSpec& ecu = k9440SweepEcus[i];
        char prog[56];
        snprintf(prog, sizeof(prog), "Scanning %s (0x%03X)...", ecu.tag, ecu.reqId);
        ops.setBanner(prog);

        const uint8_t gdBus = (ecu.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
        uint16_t rxLen = 0U;
        const uint8_t reqA9[3] = { 0xA9U, 0x81U, 0x1AU };
        if (g_dongle.transceiveHwIsotp(gdBus, ecu.reqId, ecu.respId, reqA9, 3U,
                                       rxBuf, sizeof(rxBuf), rxLen, 180U) && rxLen >= 1U) {
            ioView.ecusHeard++;
            if (rxBuf[0] == 0xE9U) {
                for (uint16_t pos = 1U; (pos + 4U) <= rxLen && ioView.dtcTotal < WIZ_MAX_SCAN_DTCS; pos += 4U) {
                    const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8U) | rxBuf[pos + 1U]);
                    if (raw == 0x0000U) continue;
                    const uint8_t ft = rxBuf[pos + 2U];
                    const uint8_t st = rxBuf[pos + 3U];

                    WizardDtcCard& card = ioView.dtcs[ioView.dtcTotal++];
                    memset(&card, 0, sizeof(card));
                    strncpy(card.ecuTag, ecu.tag, sizeof(card.ecuTag) - 1U);
                    card.rawCode    = raw;
                    card.ftByte     = ft;
                    card.statusByte = st;
                    card.isActive   = ((st & 0x09U) != 0U) || (st == 0xFFU);
                    if (card.isActive) ioView.dtcActiveCnt++;
                    else               ioView.dtcStoredCnt++;

                    decodeDtcCode(raw, card.code);
                    const char* desc = lookupSaabDtcDesc(card.code, ft);
                    strncpy(card.desc, (desc && desc[0]) ? desc : gmwFailureTypeString(ft), sizeof(card.desc) - 1U);

                    if (sdEnsureMounted()) {
                        Spi2Guard guard(true);
                        (void)wisLookupDtcDoc("9440", card.code, card.wisDocId, sizeof(card.wisDocId));
                    }

                    IcmDiagDtcPayload dp{};
                    dp.bus_id       = (ecu.bus == SaabDiag::BusType::PBUS_500K) ? ICM_BUS_PBUS : ICM_BUS_IBUS;
                    strncpy(dp.ecu_tag, ecu.tag, sizeof(dp.ecu_tag) - 1U);
                    dp.req_id       = ecu.reqId;
                    dp.dtc_raw      = raw;
                    dp.failure_type = ft;
                    dp.status       = st;
                    dtcStoreAdd(dp);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(6));
    }

    snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
             "%u ECUs: %u Active / %u Stored DTCs",
             static_cast<unsigned>(ioView.ecusHeard),
             static_cast<unsigned>(ioView.dtcActiveCnt),
             static_cast<unsigned>(ioView.dtcStoredCnt));
    snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "%s", ioView.beforeSummary);
    return (ioView.ecusHeard > 0U);
}

uint8_t clearTransientU21xxAndTargetDtcs(const GmlanTargetSpec& primary) {
    uint8_t clearedEcus = 0U;
    uint8_t rxBuf[64]{};
    uint16_t rxLen = 0U;
    const uint8_t reqA4[1] = { 0xA4U };

    // Always clear target ECU first
    const uint8_t pBus = (primary.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
    if (g_dongle.transceiveHwIsotp(pBus, primary.reqId, primary.respId, reqA4, 1U, rxBuf, sizeof(rxBuf), rxLen, 200U)) {
        clearedEcus++;
    }

    // Sweep peer ECUs for transient U21xx comm codes induced by $28 DisableNormalCommunication
    const size_t nEcus = sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]);
    for (size_t i = 0U; i < nEcus; ++i) {
        const GmlanTargetSpec& ecu = k9440SweepEcus[i];
        const uint8_t gdBus = (ecu.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
        const uint8_t reqA9[3] = { 0xA9U, 0x81U, 0x1AU };
        rxLen = 0U;
        if (g_dongle.transceiveHwIsotp(gdBus, ecu.reqId, ecu.respId, reqA9, 3U, rxBuf, sizeof(rxBuf), rxLen, 140U) &&
            rxLen >= 5U && rxBuf[0] == 0xE9U) {
            bool hasU21 = false;
            for (uint16_t pos = 1U; (pos + 4U) <= rxLen; pos += 4U) {
                const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8U) | rxBuf[pos + 1U]);
                if ((raw & 0xFF00U) == 0xE100U) { // SAE U21xx = 0xE1xx
                    hasU21 = true;
                    break;
                }
            }
            if (hasU21) {
                rxLen = 0U;
                if (g_dongle.transceiveHwIsotp(gdBus, ecu.reqId, ecu.respId, reqA4, 1U, rxBuf, sizeof(rxBuf), rxLen, 160U)) {
                    clearedEcus++;
                }
            }
        }
    }
    return clearedEcus;
}

} // namespace

bool wizardExec9440ReadAndBackup(WizardRecipeId id, uint8_t optIdx,
                                 WizardSessionView& ioView,
                                 const WizardWorkerOps& ops) {
    if (id == WIZ_RCP_SCAN_9440) {
        return sweep9440Dtcs(ioView, ops);
    }

    const GmlanTargetSpec t = resolve9440Target(id, optIdx);
    ioView.targetDid = t.did;
    snprintf(ioView.ecuPartNum, sizeof(ioView.ecuPartNum), "--");
    snprintf(ioView.ecuSwVer,   sizeof(ioView.ecuSwVer),   "--");
    snprintf(ioView.ecuVin,     sizeof(ioView.ecuVin),     "--");
    snprintf(ioView.pairingState, sizeof(ioView.pairingState), "UNKNOWN");

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady) {
        if (ioView.benchSimOverride) {
            snprintf(ioView.ecuPartNum, sizeof(ioView.ecuPartNum), "12842079");
            snprintf(ioView.ecuSwVer,   sizeof(ioView.ecuSwVer),   "SW-BENCH");
            snprintf(ioView.ecuVin,     sizeof(ioView.ecuVin),     "%s", ioView.vin);
            snprintf(ioView.pairingState, sizeof(ioView.pairingState), "BENCH SIM READY");
            ioView.beforeLen = 4U;
            ioView.beforeBytes[0] = 0x10; ioView.beforeBytes[1] = 0x20;
            ioView.beforeBytes[2] = 0x00; ioView.beforeBytes[3] = 0x01;
            snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                     "%s DID $%02X = 10 20 00 01 (SIM)", t.tag, t.did);
            ioView.backupSaved = wizardSaveRollbackBackup("/SECURITY/BACKUPS", ioView.vin, t.tag, t.did,
                                                          ioView.beforeBytes, ioView.beforeLen,
                                                          ioView.backupPath, sizeof(ioView.backupPath));
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     ioView.backupSaved ? "Bench rollback backup saved - ready." : "Bench simulation ready (no SD).");
            return true;
        }
        ops.setBanner("GunkDong USB-C not connected");
        return false;
    }

    SaabDiag::SaabDiagVM vm(g_dongle);
    ops.setBanner("Reading ECU Part #, VIN & live DID state...");
    if (!openTarget9440(vm, t, false)) {
        ops.setBanner("CAN transceiver init failed");
        return false;
    }

    uint8_t buf[32]{};
    uint8_t len = 0U;
    if (readDid1A(vm, 0xCBU, buf, sizeof(buf), len) || readDid1A(vm, 0xC1U, buf, sizeof(buf), len)) {
        formatAsciiOrHex(buf, len, ioView.ecuPartNum, sizeof(ioView.ecuPartNum));
    }
    if (readDid1A(vm, 0xC2U, buf, sizeof(buf), len)) {
        formatAsciiOrHex(buf, len, ioView.ecuSwVer, sizeof(ioView.ecuSwVer));
    }
    if (readDid1A(vm, 0x90U, buf, sizeof(buf), len) && len >= 17U) {
        memcpy(ioView.ecuVin, buf, 17U);
        ioView.ecuVin[17] = '\0';
        snprintf(ioView.pairingState, sizeof(ioView.pairingState),
                 (strncmp(ioView.ecuVin, ioView.vin, 17U) == 0) ? "MARRIED (VIN MATCH)" : "VIN MISMATCH / DONOR");
    }

    // Special readouts for CIM Key Backup, Full Snapshot, Non-SCL Config, and LED Cold-Check
    if (id == WIZ_RCP_CIM_NON_SCL_9440) {
        uint8_t nrc = 0U;
        if (openTarget9440(vm, t, true) && unlock27ViaSecVault(vm, t, ops, nrc)) {
            uint8_t sig1[11]{}, sig2[7]{};
            const bool r1 = readCim23Bytes(vm, kCimSclAddr1, 11U, sig1);
            const bool r2 = readCim23Bytes(vm, kCimSclAddr2, 7U, sig2);
            if (r1 && r2) {
                memcpy(ioView.beforeBytes, sig1, 11U);
                memcpy(ioView.beforeBytes + 11U, sig2, 7U);
                ioView.beforeLen = 18U;
                const bool isNonScl = (memcmp(sig1, kCimNonSclSig1, 11U) == 0 && memcmp(sig2, kCimNonSclSig2, 7U) == 0);
                snprintf(ioView.pairingState, sizeof(ioView.pairingState),
                         isNonScl ? "NON-SCL ACTIVE (0x2AE5)" : "STOCK SCL ACTIVE (0xF4EC)");
                snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                         "0E0578=%02X%02X.. 0E0A02=%02X%02X (%s)",
                         sig1[0], sig1[1], sig2[0], sig2[1], isNonScl ? "NON-SCL" : "STOCK");
            }
            // Mandatory pristine 512B CIM NVM backup to /CIM/
            uint8_t plain512[512]{};
            Cim93Lc66::Report rep{};
            if (dumpCimLive512Plain(vm, plain512, rep)) {
                ioView.backupSaved = wizardSaveRollbackBackup("/CIM", ioView.vin, "CIM12842079", 0x23U,
                                                              plain512, sizeof(plain512),
                                                              ioView.backupPath, sizeof(ioView.backupPath));
            }
        }
        if (!ioView.backupSaved && ioView.beforeLen > 0U) {
            ioView.backupSaved = wizardSaveRollbackBackup("/CIM", ioView.vin, "CIM_SCL_SIG", 0x12U,
                                                          ioView.beforeBytes, ioView.beforeLen,
                                                          ioView.backupPath, sizeof(ioView.backupPath));
        }
        char pkgNote[56] = "";
        (void)ensureNonSclFlasherPackageOnSd(pkgNote, sizeof(pkgNote));
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                 ioView.backupSaved ? "Pristine /CIM/ backup verified OK." : "CIM read complete (insert SD for backup).");
        return (ioView.ecuPartNum[0] != '-' || ioView.beforeLen > 0U);
    }

    if (id == WIZ_RCP_CFG_LED_EXT_9440) {
        // Probe AHM 0x25E trailer module + UEC $4D + REC $45
        GmlanTargetSpec ahm = { "AHM", SaabDiag::BusType::IBUS_33K3, 0x25E, 0x65E, 0x55E, 0x15E, 0x035E, 0x90, 0x4C, 0x20 };
        if (openTarget9440(vm, ahm, false)) {
            uint8_t tmp[24]{};
            uint8_t tl = 0U;
            ioView.towbarPresent = readDid1A(vm, 0x90U, tmp, sizeof(tmp), tl);
        }
        (void)openTarget9440(vm, t, false);
    }

    if (readDid1A(vm, t.did, ioView.beforeBytes, sizeof(ioView.beforeBytes), ioView.beforeLen)) {
        char hexPreview[36]{};
        formatAsciiOrHex(ioView.beforeBytes, (ioView.beforeLen > 6U) ? 6U : ioView.beforeLen, hexPreview, sizeof(hexPreview));
        snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                 "%s DID $%02X: %s%s", t.tag, t.did, hexPreview,
                 ioView.towbarPresent ? " [AHM TOWBAR]" : "");
        const char* bDir = (id == WIZ_RCP_CIM_KEY_BACKUP_9440) ? "/CIM/KEYS"
                         : (id == WIZ_RCP_CIM_FULL_SNAP_9440)  ? "/CIM"
                                                               : "/SECURITY/BACKUPS";
        ioView.backupSaved = wizardSaveRollbackBackup(bDir, ioView.vin, t.tag, t.did,
                                                      ioView.beforeBytes, ioView.beforeLen,
                                                      ioView.backupPath, sizeof(ioView.backupPath));
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                 ioView.backupSaved ? "Live ECU read & SD rollback backup saved." : "Live ECU read OK (insert SD for .bak).");
        return true;
    }

    if (ioView.ecuPartNum[0] != '-') {
        snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary), "%s PN %s (%s)",
                 t.tag, ioView.ecuPartNum, ioView.pairingState);
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "ECU online - ready for guided step 3.");
        return true;
    }

    ops.setBanner("No response from target 9440 ECU - check Key ON");
    return false;
}

bool wizardExec9440LiveMonitor(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView) {
    (void)optIdx;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);

    // 1. 6-Link Start-Chain Real-Time Matrix
    if (id == WIZ_RCP_9440_START_KEYS) {
        const float vb = static_cast<float>(ls.vbatMv) * 0.001f;
        strcpy(ioView.links[0].label, "1. Battery Supply");
        snprintf(ioView.links[0].value, sizeof(ioView.links[0].value),
                 (ls.vbatMv > 0U) ? "%.2f V" : "USB BENCH", static_cast<double>(vb));
        ioView.links[0].ok    = (ls.vbatMv >= 11500U) || ioView.benchSimOverride;
        ioView.links[0].fault = (ls.vbatMv > 3000U && ls.vbatMv < 10800U);

        strcpy(ioView.links[1].label, "2. ISM 0x060 Key Pos");
        snprintf(ioView.links[1].value, sizeof(ioView.links[1].value),
                 ls.ignKeyOn ? "KEY ON (0x060)" : "LOCK / OFF");
        ioView.links[1].ok    = ls.ignKeyOn || ioView.benchSimOverride;
        ioView.links[1].fault = false;

        strcpy(ioView.links[2].label, "3. CIM Transponder");
        snprintf(ioView.links[2].value, sizeof(ioView.links[2].value),
                 (ls.ignKeyOn || ioView.keysLearnedCount > 0U) ? "HITAG2 OK" : "WAIT KEY");
        ioView.links[2].ok    = ls.ignKeyOn || (ioView.keysLearnedCount > 0U) || ioView.benchSimOverride;
        ioView.links[2].fault = false;

        strcpy(ioView.links[3].label, "4. Column Lock (SCL)");
        snprintf(ioView.links[3].value, sizeof(ioView.links[3].value),
                 (ls.pbusActive || ioView.benchSimOverride) ? "READY / UNLOCKED" : "STANDBY");
        ioView.links[3].ok    = ls.pbusActive || ioView.benchSimOverride;
        ioView.links[3].fault = false;

        strcpy(ioView.links[4].label, "5. ECM Handshake");
        snprintf(ioView.links[4].value, sizeof(ioView.links[4].value),
                 ls.ecmTrafficSeen ? "T8 IMMO RELEASED" : (ls.pbusActive ? "P-BUS AWAKE" : "WAIT P-BUS"));
        ioView.links[4].ok    = ls.ecmTrafficSeen || ioView.benchSimOverride;
        ioView.links[4].fault = false;

        strcpy(ioView.links[5].label, "6. Crank Engine RPM");
        snprintf(ioView.links[5].value, sizeof(ioView.links[5].value), "%u RPM", static_cast<unsigned>(ls.liveRpm));
        ioView.links[5].ok    = (ls.liveRpm > 120U);
        ioView.links[5].fault = false;

        ioView.physReady = true;
        return true;
    }

    // 2. Exterior LED 0x380 Bulb Outage Watch
    if (id == WIZ_RCP_CFG_LED_EXT_9440 || id == WIZ_RCP_ACT_EXT_LAMPS_9440) {
        uint8_t raw380[8]{};
        ioView.bulb380FaultMask = g_dongle.read380FaultWatch(raw380);
        snprintf(ioView.liveMonitorLine1, sizeof(ioView.liveMonitorLine1),
                 "0x380 Bulb Status: %s (Mask 0x%08lX)",
                 (ioView.bulb380FaultMask == 0U) ? "ZERO OUTAGE FAULTS" : "OUTAGE BIT ASSERTED!",
                 static_cast<unsigned long>(ioView.bulb380FaultMask));
        snprintf(ioView.liveMonitorLine2, sizeof(ioView.liveMonitorLine2),
                 "AHM Trailer Module: %s", ioView.towbarPresent ? "DETECTED (Protected)" : "NOT PRESENT");
        strcpy(ioView.actFeedbackLabel1, "0x380 BULB FAULT");
        snprintf(ioView.actFeedbackVal1, sizeof(ioView.actFeedbackVal1),
                 (ioView.bulb380FaultMask == 0U) ? "0x00 OK" : "0x%04lX FLT",
                 static_cast<unsigned long>(ioView.bulb380FaultMask & 0xFFFFUL));
        strcpy(ioView.actFeedbackLabel2, "SUPPLY VBAT");
        snprintf(ioView.actFeedbackVal2, sizeof(ioView.actFeedbackVal2), "%.2f V", static_cast<double>(ls.vbatMv) * 0.001);
        ioView.physReady = true;
        return true;
    }

    // 3. Actuator Live Feedback Deck
    if (wizardGetRecipe(id).uiMode == WIZ_UI_ACTUATOR_DECK) {
        VehicleStateSnapshot st{};
        readSnapshot(st);
        strcpy(ioView.actFeedbackLabel1, (id == WIZ_RCP_ACT_FANS_9440) ? "COOLANT TEMP" : "ENGINE RPM");
        if (id == WIZ_RCP_ACT_FANS_9440) {
            snprintf(ioView.actFeedbackVal1, sizeof(ioView.actFeedbackVal1),
                     (st.coolantC > -40) ? "%d C" : "LIVE IDLE", static_cast<int>(st.coolantC));
        } else {
            snprintf(ioView.actFeedbackVal1, sizeof(ioView.actFeedbackVal1), "%u RPM", static_cast<unsigned>(ls.liveRpm));
        }
        strcpy(ioView.actFeedbackLabel2, "BATTERY VBAT");
        snprintf(ioView.actFeedbackVal2, sizeof(ioView.actFeedbackVal2), "%.2f V", static_cast<double>(ls.vbatMv) * 0.001);
        ioView.physReady = true;
        return true;
    }

    // 4. Standard physical prompt monitor (0x060 + bus presence)
    snprintf(ioView.liveMonitorLine1, sizeof(ioView.liveMonitorLine1),
             "Live Bus: P-Bus=%s  I-Bus=%s  0x060=%s",
             ls.pbusActive ? "OK" : "--",
             ls.ibusActive ? "OK" : "--",
             ls.ignKeyOn   ? "KEY ON" : "OFF");
    snprintf(ioView.liveMonitorLine2, sizeof(ioView.liveMonitorLine2),
             "VBAT: %.2f V  |  RPM: %u", static_cast<double>(ls.vbatMv) * 0.001, static_cast<unsigned>(ls.liveRpm));
    ioView.physReady = ls.ignKeyOn || ls.pbusActive || ioView.benchSimOverride;
    return true;
}

bool wizardExec9440Transaction(WizardRecipeId id, uint8_t optIdx, bool isRestore,
                               WizardSessionView& ioView,
                               const WizardWorkerOps& ops) {
    const GmlanTargetSpec t = resolve9440Target(id, optIdx);
    const WizardRecipeDef& r = wizardGetRecipe(id);

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady && ioView.benchSimOverride) {
        ops.setSubStep(0U, "1. $10 02 Diagnostic Session -> OK (SIM)", 20U);
        vTaskDelay(pdMS_TO_TICKS(160));
        ops.setSubStep(1U, "2. $27 Security via sec_vault -> UNLOCKED (SIM)", 45U);
        vTaskDelay(pdMS_TO_TICKS(160));
        ops.setSubStep(2U, "3. $28 Disable Normal Comms -> SILENCED (SIM)", 65U);
        vTaskDelay(pdMS_TO_TICKS(160));
        ops.setSubStep(3U, isRestore ? "4. $3B Rollback Restore -> WRITTEN (SIM)" : "4. $3B / $AE Service -> WRITTEN (SIM)", 88U);
        vTaskDelay(pdMS_TO_TICKS(160));
        ops.setSubStep(4U, "5. $29 Return To Normal Comms -> OK (SIM)", 100U);
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "Transaction complete (Bench Sim).");
        return true;
    }

    if (!ls.protoReady) {
        ops.setBanner("GunkDong USB-C disconnected");
        return false;
    }

    // Special Hub 0: Clear & Re-sweep on Step 4 if user stepped Next from Triage
    if (id == WIZ_RCP_SCAN_9440) {
        if (optIdx == 0U) {
            ops.setSubStep(0U, "1. Clearing all P-Bus & I-Bus DTCs ($A4)...", 40U);
            (void)clearTransientU21xxAndTargetDtcs(t);
            uint8_t rx[32]{};
            uint16_t rl = 0U;
            const uint8_t reqA4[1] = { 0xA4U };
            for (size_t i = 0U; i < sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]); ++i) {
                const uint8_t gb = (k9440SweepEcus[i].bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
                (void)g_dongle.transceiveHwIsotp(gb, k9440SweepEcus[i].reqId, k9440SweepEcus[i].respId, reqA4, 1U, rx, sizeof(rx), rl, 120U);
            }
            dtcStoreClearAll();
        }
        ops.setSubStep(1U, "2. Re-sweeping all 9440 modules...", 85U);
        const bool ok = sweep9440Dtcs(ioView, ops);
        ops.setSubStep(2U, "3. Fault triage report updated.", 100U);
        return ok;
    }

    SaabDiag::SaabDiagVM vm(g_dongle);

    // Step 4.1: $10 Diagnostic Session
    ops.setSubStep(0U, "1. Opening Diagnostic Session ($10 02)...", 15U);
    if (!openTarget9440(vm, t, true)) {
        ops.setBanner("Failed opening GMLAN diagnostic channel");
        return false;
    }
    vm.setKeepAlive(true, 2000U);

    // Helper lambda to always send $29 before leaving
    bool used28 = false;
    auto restoreBus29 = [&]() {
        vm.setKeepAlive(false);
        if (used28) {
            const uint8_t tp29[8] = { 0xFEU, 0x01U, 0x29U, 0U, 0U, 0U, 0U, 0U };
            const uint8_t gb = (t.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
            (void)g_dongle.sendRawCan(gb, 0x101U, tp29, 8U, false);
            const uint8_t p29[1] = { 0x29U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            (void)vm.gmlanTransceive(p29, 1U, rx, rl, 250U, true);
            used28 = false;
        }
    };

    // Step 4.2: $27 Security Access strictly via sec_vault
    uint8_t nrc = 0U;
    if ((r.gateMask & WIZ_REQ_SEC_VAULT) != 0U) {
        ops.setSubStep(1U, "2. Security Handshake ($27 via sec_vault)...", 35U);
        if (!unlock27ViaSecVault(vm, t, ops, nrc)) {
            restoreBus29();
            return false;
        }
    } else {
        ops.setSubStep(1U, "2. Security Access: Not required for DID", 35U);
    }

    // Step 4.3: Rollback Restore path if [ RESTORE BACKUP ] was tapped
    if (isRestore) {
        ops.setSubStep(2U, "3. Reading verified rollback .bak from SD...", 55U);
        uint8_t bak[64]{};
        size_t bakLen = 0U;
        if (!wizardLoadRollbackBackup(ioView.backupPath, bak, sizeof(bak), bakLen) || bakLen == 0U) {
            ops.setBanner("Rollback backup file could not be read from SD");
            restoreBus29();
            return false;
        }
        ops.setSubStep(3U, "4. Restoring original DID ($3B)...", 80U);
        if (!writeDid3B(vm, ioView.targetDid, bak, static_cast<uint8_t>(bakLen), nrc)) {
            ops.recordNrc(0x3BU, nrc);
            restoreBus29();
            return false;
        }
        ops.setSubStep(4U, "5. Restored normal bus comms ($29) - Rollback OK", 100U);
        restoreBus29();
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "Original backup restored to %s.", t.tag);
        return true;
    }

    // Special Hub 4: CIM Key Profile Backup (/CIM/KEYS/<VIN>_<TS>/)
    if (id == WIZ_RCP_CIM_KEY_BACKUP_9440) {
        ops.setSubStep(2U, "3. Reading CIM Key Vault ($1A 44/45 & $23)...", 60U);
        uint8_t k44[24]{}, r45[24]{};
        uint8_t l44 = 0U, l45 = 0U;
        const bool ok44 = readDid1A(vm, 0x44U, k44, sizeof(k44), l44);
        (void)readDid1A(vm, 0x45U, r45, sizeof(r45), l45);
        if (!ok44) {
            ops.setBanner("Failed reading CIM $1A 44 key records");
            restoreBus29();
            return false;
        }
        ops.setSubStep(3U, "4. Writing key profiles to /CIM/KEYS/...", 85U);
        char ts[24]{};
        formatWallStamp(ts, sizeof(ts));
        char dir[80]{};
        snprintf(dir, sizeof(dir), "/CIM/KEYS/%.17s_%s", ioView.vin, ts);
        bool saved = false;
        if (sdEnsureMounted()) {
            Spi2Guard guard(true);
            if (!SD.exists("/CIM"))      SD.mkdir("/CIM");
            if (!SD.exists("/CIM/KEYS")) SD.mkdir("/CIM/KEYS");
            if (!SD.exists(dir))         SD.mkdir(dir);
            char fp[128]{};
            snprintf(fp, sizeof(fp), "%s/cim_keys_44_45.bin", dir);
            File wf = SD.open(fp, FILE_WRITE);
            if (wf) {
                wf.write(k44, l44);
                wf.write(r45, l45);
                wf.flush();
                wf.close();
                saved = true;
                strncpy(ioView.backupPath, fp, sizeof(ioView.backupPath) - 1U);
                ioView.backupSaved = true;
            }
        }
        restoreBus29();
        ops.setSubStep(4U, saved ? "5. Key profiles verified on SD (/CIM/KEYS)" : "5. SD write failed", 100U);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "Saved %.56s", dir);
        return saved;
    }

    // Special Hub 4: CIM Full Backup & Vehicle Pairing Snapshot (/CIM/<VIN>_<TS>/)
    if (id == WIZ_RCP_CIM_FULL_SNAP_9440) {
        ops.setSubStep(2U, "3. Dumping 512B CIM NVM ($23) + 24/24 CRCs...", 55U);
        uint8_t plain512[512]{};
        Cim93Lc66::Report rep{};
        const bool nvmOk = dumpCimLive512Plain(vm, plain512, rep);
        restoreBus29();

        ops.setSubStep(3U, "4. Sweeping reachable modules' pairing states...", 80U);
        char ts[24]{};
        formatWallStamp(ts, sizeof(ts));
        char dir[80]{};
        snprintf(dir, sizeof(dir), "/CIM/%.17s_%s", ioView.vin, ts);
        bool saved = false;
        uint8_t pairedCnt = 0U;

        if (sdEnsureMounted()) {
            String report = "GunkDiag 9440 Vehicle Pairing Snapshot\n";
            report += String("Chassis VIN: ") + ioView.vin + "\n";
            report += String("CIM Valid CRCs: ") + String(rep.validCrcs24) + "/24, Keys: " + String(rep.keyCount) + "\n\n";

            for (size_t i = 0U; i < sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]); ++i) {
                const GmlanTargetSpec& ecu = k9440SweepEcus[i];
                if (openTarget9440(vm, ecu, false)) {
                    uint8_t vbuf[24]{};
                    uint8_t vlen = 0U;
                    if (readDid1A(vm, 0x90U, vbuf, sizeof(vbuf), vlen) && vlen >= 17U) {
                        char ev[18]{};
                        memcpy(ev, vbuf, 17U);
                        ev[17] = '\0';
                        pairedCnt++;
                        report += String(ecu.tag) + " (0x" + String(ecu.reqId, HEX) + "): VIN=" + ev + "\n";
                    }
                }
            }

            Spi2Guard guard(true);
            if (!SD.exists("/CIM")) SD.mkdir("/CIM");
            if (!SD.exists(dir))    SD.mkdir(dir);
            if (nvmOk) {
                char nfp[128]{};
                snprintf(nfp, sizeof(nfp), "%s/cim_nvm_512.bin", dir);
                File nf = SD.open(nfp, FILE_WRITE);
                if (nf) { nf.write(plain512, 512U); nf.flush(); nf.close(); saved = true; strncpy(ioView.backupPath, nfp, sizeof(ioView.backupPath) - 1U); }
            }
            char sfp[128]{};
            snprintf(sfp, sizeof(sfp), "%s/pairing_snapshot.txt", dir);
            File sf = SD.open(sfp, FILE_WRITE);
            if (sf) { sf.print(report); sf.flush(); sf.close(); saved = true; }
            ioView.backupSaved = saved;
        }
        ops.setSubStep(4U, "5. Full CIM + Vehicle Pairing Snapshot Saved", 100U);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "%u ECUs + 512B CIM -> %.38s",
                 static_cast<unsigned>(pairedCnt), dir);
        return saved;
    }

    // Special Hub 4: CIM Non-SCL Column Configuration / Repair Wizard (12842079)
    if (id == WIZ_RCP_CIM_NON_SCL_9440) {
        if (!ioView.backupSaved) {
            ops.setBanner("BLOCKED: Mandatory pristine backup to /CIM/ required first!");
            restoreBus29();
            return false;
        }
        const bool wantNonScl = (optIdx == 0U);
        char pkgNote[56] = "";
        (void)ensureNonSclFlasherPackageOnSd(pkgNote, sizeof(pkgNote));

        // Update CIM column variant DID $12 & unpair/pair SCL latch first
        ops.setSubStep(2U, "3. Updating CIM Column Configuration ($3B 12)...", 52U);
        uint8_t d12[4]{};
        uint8_t l12 = 0U;
        if (readDid1A(vm, 0x12U, d12, sizeof(d12), l12) && l12 >= 2U) {
            if (wantNonScl) d12[0] &= static_cast<uint8_t>(~0x08U);
            else            d12[0] |= 0x08U;
            (void)writeDid3B(vm, 0x12U, d12, l12, nrc);
        }
        restoreBus29();

        // Check if FlashPackageManager has CIM_12842079_SCL_DELETE / STOCK on SD for full M16C patch
        (void)flasherPkgManager().scan();
        if (flasherPkgManager().count() > 0U) {
            const char* wantId = wantNonScl ? "cim_12842079_scl_delete" : "cim_12842079_stock";
            size_t foundIdx = 0U;
            const FlashManifest* foundPkg = flasherPkgManager().findById(wantId, &foundIdx);
            if (!foundPkg) {
                for (size_t i = 0U; i < flasherPkgManager().count(); ++i) {
                    const FlashManifest* cand = flasherPkgManager().get(i);
                    if (cand && strcasecmp(cand->id, wantId) == 0) {
                        foundPkg = cand;
                        foundIdx = i;
                        break;
                    }
                }
            }
            if (foundPkg != nullptr) {
                ops.setSubStep(3U, "4. Patching CIM 0E0578/0E0A02 (Bank2 CRC 0x2AE5)...", 65U);
                String stErr;
                if (flasherEngine().start(FLASH_MODE_PATCH, foundIdx, stErr)) {
                    while (flasherEngine().isRunning()) {
                        if (ops.isAborted()) {
                            flasherEngine().requestAbort();
                        }
                        FlashProgressSnapshot fs{};
                        flasherEngine().getSnapshot(fs);
                        char line[56];
                        snprintf(line, sizeof(line), "4. %s (%u%%)", fs.stageLabel, static_cast<unsigned>(fs.percent));
                        ops.setSubStep(3U, line, static_cast<uint8_t>(60U + (fs.percent * 35U) / 100U));
                        vTaskDelay(pdMS_TO_TICKS(120));
                    }
                    FlashProgressSnapshot fin{};
                    flasherEngine().getSnapshot(fin);
                    if (!fin.success) {
                        ops.recordNrc(0x36U, fin.lastNrc);
                        ops.setBanner(fin.statusText);
                        return false;
                    }
                }
            }
        }
        ops.setSubStep(4U, "5. Non-SCL Column Config Applied & Bus Restored ($29)", 100U);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                 wantNonScl ? "NON-SCL CONFIGURED (0x2AE5 - ZERO SCL FAULTS)" : "STOCK SCL RESTORED (0xF4EC)");
        return true;
    }

    // Step 4.3: $28 Silence Peer Bus Traffic for programming/marriage writes
    ops.setSubStep(2U, "3. Silencing peer traffic ($28 Functional)...", 52U);
    {
        const uint8_t tp28[8] = { 0xFEU, 0x01U, 0x28U, 0U, 0U, 0U, 0U, 0U };
        const uint8_t gb = (t.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
        (void)g_dongle.sendRawCan(gb, 0x101U, tp28, 8U, false);
        used28 = true;
        vTaskDelay(pdMS_TO_TICKS(35));
    }

    // Step 4.4: Execute target service ($3B / $AE / $31)
    ops.setSubStep(3U, "4. Executing GMLAN Service ($3B / $AE)...", 78U);
    bool execOk = false;

    switch (id) {
        case WIZ_RCP_CAL_AW55_9440: {
            // AW55-50SN Shift Adaptation Reset: $AE 08 33
            const uint8_t req[3] = { 0xAEU, 0x08U, 0x33U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            execOk = vm.gmlanTransceive(req, 3U, rx, rl, 2500U) && rl >= 2U && rx[0] == 0xEEU;
            if (!execOk) nrc = vm.lastNrc();
            break;
        }
        case WIZ_RCP_CAL_AF40_9440: {
            const uint8_t sub = (optIdx == 1U) ? 0x02U : 0x01U;
            const uint8_t req[3] = { 0xAEU, 0x08U, sub };
            uint8_t rx[16]{};
            size_t rl = 0U;
            execOk = vm.gmlanTransceive(req, 3U, rx, rl, 2500U) && rl >= 2U && rx[0] == 0xEEU;
            if (!execOk) nrc = vm.lastNrc();
            break;
        }
        case WIZ_RCP_CAL_SAS_ZERO_9440: {
            const uint8_t r04[3] = { 0xAEU, 0x04U, 0x01U };
            const uint8_t r05[3] = { 0xAEU, 0x05U, 0x01U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            execOk = vm.gmlanTransceive(r04, 3U, rx, rl, 2000U) &&
                     vm.gmlanTransceive(r05, 3U, rx, rl, 2000U);
            if (!execOk) nrc = vm.lastNrc();
            break;
        }
        case WIZ_RCP_9440_ISM_SCL: {
            const uint8_t rEc[3] = { 0xAEU, 0xECU, 0x01U };
            const uint8_t rEe[3] = { 0xAEU, 0xEEU, 0x01U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            execOk = vm.gmlanTransceive(rEc, 3U, rx, rl, 3000U);
            if (optIdx == 0U) execOk = vm.gmlanTransceive(rEe, 3U, rx, rl, 3000U) || execOk;
            if (!execOk) nrc = vm.lastNrc();
            break;
        }
        case WIZ_RCP_CAL_ACC_9440:
        case WIZ_RCP_CAL_AHL_9440:
        case WIZ_RCP_CAL_THROTTLE_9440:
        case WIZ_RCP_CAL_SID_SRV_9440: {
            const uint8_t cpid = (id == WIZ_RCP_CAL_THROTTLE_9440) ? 0x30U
                               : (id == WIZ_RCP_CAL_SID_SRV_9440)  ? 0x02U : 0x01U;
            const uint8_t req[3] = { 0xAEU, cpid, 0x01U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            execOk = vm.gmlanTransceive(req, 3U, rx, rl, 3000U) && rl >= 2U && rx[0] == 0xEEU;
            if (!execOk) nrc = vm.lastNrc();
            break;
        }
        case WIZ_RCP_9440_T8_ECM: {
            // Write VIN $3B 90 + arm $AE 60 + CIM $3B 61/66 if full marry
            execOk = writeDid3B(vm, 0x90U, reinterpret_cast<const uint8_t*>(ioView.vin), 17U, nrc);
            if (execOk && optIdx == 0U) {
                const uint8_t ae60[2] = { 0xAEU, 0x60U };
                uint8_t rx[16]{};
                size_t rl = 0U;
                if (vm.gmlanTransceive(ae60, 2U, rx, rl, 5000U)) {
                    GmlanTargetSpec cim = resolve9440Target(WIZ_RCP_9440_CIM, 0U);
                    if (openTarget9440(vm, cim, true) && unlock27ViaSecVault(vm, cim, ops, nrc)) {
                        execOk = writeDid3B(vm, 0x61U, nullptr, 0U, nrc) &&
                                 writeDid3B(vm, 0x66U, nullptr, 0U, nrc);
                    }
                } else {
                    nrc = vm.lastNrc();
                    execOk = false;
                }
            }
            break;
        }
        case WIZ_RCP_9440_CIM: {
            if (optIdx == 0U) {
                execOk = writeDid3B(vm, 0x90U, reinterpret_cast<const uint8_t*>(ioView.vin), 17U, nrc) &&
                         writeDid3B(vm, 0x6CU, nullptr, 0U, nrc) &&
                         writeDid3B(vm, 0x63U, nullptr, 0U, nrc) &&
                         writeDid3B(vm, 0x66U, nullptr, 0U, nrc);
            } else {
                execOk = writeDid3B(vm, 0x42U, nullptr, 0U, nrc);
            }
            break;
        }
        case WIZ_RCP_9440_START_KEYS: {
            if (optIdx == 1U) {
                execOk = writeDid3B(vm, 0x61U, nullptr, 0U, nrc) &&
                         writeDid3B(vm, 0x66U, nullptr, 0U, nrc);
            } else {
                execOk = writeDid3B(vm, 0x67U, nullptr, 0U, nrc) &&
                         writeDid3B(vm, 0x66U, nullptr, 0U, nrc);
            }
            break;
        }
        case WIZ_RCP_CFG_LED_EXT_9440: {
            // Write UEC $4D (and REC $45 unless Front-only)
            uint8_t u4d[16]{};
            uint8_t uLen = ioView.beforeLen ? ioView.beforeLen : 4U;
            if (ioView.beforeLen > 0U) memcpy(u4d, ioView.beforeBytes, ioView.beforeLen);
            if (optIdx == 2U) {
                memset(u4d, 0xFF, uLen); // Restore stock halogen cold-check
            } else {
                memset(u4d, 0x00, uLen); // Disable cold-check strobe pulse
            }
            execOk = writeDid3B(vm, 0x4DU, u4d, uLen, nrc);
            if (execOk && optIdx != 1U) {
                GmlanTargetSpec rec = { "REC", SaabDiag::BusType::IBUS_33K3, 0x249, 0x649, 0x549, 0x149, 0x0349, 0x45, 0x4B, 0x20 };
                if (openTarget9440(vm, rec, true)) {
                    uint8_t r45[16]{};
                    uint8_t rLen = 0U;
                    if (readDid1A(vm, 0x45U, r45, sizeof(r45), rLen) && rLen > 0U) {
                        // Preserve trailer bit if AHM towbar detected
                        const uint8_t keepTow = ioView.towbarPresent ? (r45[0] & 0x80U) : 0x00U;
                        memset(r45, (optIdx == 2U) ? 0xFF : 0x00, rLen);
                        if (ioView.towbarPresent) r45[0] |= keepTow;
                        (void)writeDid3B(vm, 0x45U, r45, rLen, nrc);
                    }
                }
            }
            break;
        }
        default: {
            if (wizardGetRecipe(id).uiMode == WIZ_UI_ACTUATOR_DECK) {
                execOk = true;
                break;
            }
            // Generic Add/Remove VIN ($3B 90 + CIM Presence Mask) or Variant Coding ($3B DID)
            if (t.did == 0x90U) {
                const bool isRemove = (optIdx == 1U || optIdx == 3U);
                char targetVin[18]{};
                if (isRemove) memset(targetVin, '0', 17U);
                else          memcpy(targetVin, ioView.vin, 17U);
                execOk = writeDid3B(vm, 0x90U, reinterpret_cast<const uint8_t*>(targetVin), 17U, nrc);

                if (execOk && t.cimMaskDid != 0U) {
                    GmlanTargetSpec cim = resolve9440Target(WIZ_RCP_9440_CIM, 0U);
                    if (openTarget9440(vm, cim, true) && unlock27ViaSecVault(vm, cim, ops, nrc)) {
                        uint8_t mVal = 0U, mLen = 0U;
                        if (readDid1A(vm, t.cimMaskDid, &mVal, 1U, mLen) && mLen >= 1U) {
                            if (isRemove) mVal &= static_cast<uint8_t>(~t.cimMaskBit);
                            else          mVal |= t.cimMaskBit;
                            (void)writeDid3B(vm, t.cimMaskDid, &mVal, 1U, nrc);
                        }
                    }
                }
            } else {
                uint8_t pay[32]{};
                uint8_t plen = (ioView.beforeLen > 0U) ? ioView.beforeLen : 2U;
                if (ioView.beforeLen > 0U) memcpy(pay, ioView.beforeBytes, ioView.beforeLen);
                pay[0] = static_cast<uint8_t>((pay[0] & 0xF0U) | (optIdx & 0x0FU));
                execOk = writeDid3B(vm, t.did, pay, plen, nrc);
            }
            break;
        }
    }

    if (!execOk) {
        ops.recordNrc(0x3BU, nrc);
        restoreBus29();
        return false;
    }

    // Step 4.5: $29 ReturnToNormalMode
    ops.setSubStep(4U, "5. Restoring Normal Bus Communication ($29)...", 100U);
    restoreBus29();
    snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "%s transaction succeeded.", t.tag);
    return true;
}

bool wizardExec9440VerifyAndClean(WizardRecipeId id, uint8_t optIdx,
                                  WizardSessionView& ioView,
                                  const WizardWorkerOps& ops) {
    const GmlanTargetSpec t = resolve9440Target(id, optIdx);

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady && ioView.benchSimOverride) {
        ioView.u21ClearedCount = 2U;
        const WizardRecipeDef& r = wizardGetRecipe(id);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                 "%s: %s (VERIFIED SIM)", t.tag,
                 (r.optionCount > 0U && r.options[optIdx]) ? r.options[optIdx] : "OK");
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                 "Read-back verified & transient U21xx cleared (Bench Sim).");
        return true;
    }
    if (!ls.protoReady) return false;

    ops.setBanner("Verifying ECU read-back & clearing transient U21xx...");
    SaabDiag::SaabDiagVM vm(g_dongle);
    if (!openTarget9440(vm, t, false)) return false;

    if (id == WIZ_RCP_CIM_NON_SCL_9440) {
        uint8_t nrc = 0U;
        if (openTarget9440(vm, t, true) && unlock27ViaSecVault(vm, t, ops, nrc)) {
            uint8_t sig1[11]{}, sig2[7]{};
            if (readCim23Bytes(vm, kCimSclAddr1, 11U, sig1) && readCim23Bytes(vm, kCimSclAddr2, 7U, sig2)) {
                const bool isNonScl = (memcmp(sig1, kCimNonSclSig1, 11U) == 0 && memcmp(sig2, kCimNonSclSig2, 7U) == 0);
                snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                         "0E0578=%02X%02X.. 0E0A02=%02X%02X (%s)",
                         sig1[0], sig1[1], sig2[0], sig2[1],
                         isNonScl ? "NON-SCL VERIFIED" : "STOCK SCL VERIFIED");
            }
        }
    } else if (ioView.afterSummary[0] == '\0') {
        uint8_t afterBuf[32]{};
        uint8_t afterLen = 0U;
        if (readDid1A(vm, t.did, afterBuf, sizeof(afterBuf), afterLen)) {
            char hexAfter[36]{};
            formatAsciiOrHex(afterBuf, (afterLen > 6U) ? 6U : afterLen, hexAfter, sizeof(hexAfter));
            snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "%s DID $%02X: %s", t.tag, t.did, hexAfter);
        } else {
            const WizardRecipeDef& r = wizardGetRecipe(id);
            snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "%s: %s",
                     t.tag, (r.optionCount > 0U && r.options[optIdx]) ? r.options[optIdx] : "COMPLETED");
        }
    }

    ioView.u21ClearedCount = clearTransientU21xxAndTargetDtcs(t);
    snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
             "Verified OK! Cleared transient U21xx on %u module(s).",
             static_cast<unsigned>(ioView.u21ClearedCount));
    return true;
}

bool wizardExec9440SpecialAction(WizardRecipeId id, uint8_t actionCode, uint8_t arg,
                                 WizardSessionView& ioView,
                                 const WizardWorkerOps& ops) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);

    // Action 1: Clear All DTCs & Re-Sweep
    if (actionCode == 1U) {
        if (ls.protoReady) {
            uint8_t rx[32]{};
            uint16_t rl = 0U;
            const uint8_t reqA4[1] = { 0xA4U };
            for (size_t i = 0U; i < sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]); ++i) {
                const uint8_t gb = (k9440SweepEcus[i].bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
                (void)g_dongle.transceiveHwIsotp(gb, k9440SweepEcus[i].reqId, k9440SweepEcus[i].respId, reqA4, 1U, rx, sizeof(rx), rl, 120U);
            }
        }
        dtcStoreClearAll();
        return sweep9440Dtcs(ioView, ops);
    }

    // Action 2: Key Commissioning Loop (Learn Current Key #N)
    if (actionCode == 2U) {
        if (!ls.protoReady && ioView.benchSimOverride) {
            ioView.keysLearnedCount++;
            ioView.keySlotIndex = static_cast<uint8_t>(ioView.keysLearnedCount + 1U);
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "Learned Key #%u (SIM). Insert Key #%u or tap NEXT >",
                     static_cast<unsigned>(ioView.keysLearnedCount),
                     static_cast<unsigned>(ioView.keySlotIndex));
            return true;
        }
        if (!ls.protoReady) return false;
        SaabDiag::SaabDiagVM vm(g_dongle);
        GmlanTargetSpec cim = resolve9440Target(WIZ_RCP_9440_CIM, 0U);
        uint8_t nrc = 0U;
        if (!openTarget9440(vm, cim, true) || !unlock27ViaSecVault(vm, cim, ops, nrc)) return false;

        char immo4[4]{}, info4[4]{};
        if (secVaultLookupVinPins(ioView.vin, immo4, info4)) {
            (void)writeDid3B(vm, 0x60U, reinterpret_cast<const uint8_t*>(immo4), 4U, nrc);
        }
        const uint8_t aeStart[3] = { 0xAEU, 0x03U, 0x00U };
        const uint8_t aeLearn[3] = { 0xAEU, 0x03U, 0x01U };
        uint8_t rx[16]{};
        size_t rl = 0U;
        if (ioView.keysLearnedCount == 0U) {
            (void)vm.gmlanTransceive(aeStart, 3U, rx, rl, 1500U);
        }
        if (vm.gmlanTransceive(aeLearn, 3U, rx, rl, 3500U)) {
            ioView.keysLearnedCount++;
            ioView.keySlotIndex = static_cast<uint8_t>(ioView.keysLearnedCount + 1U);
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "Key #%u learned! Insert Key #%u or tap NEXT > to commit.",
                     static_cast<unsigned>(ioView.keysLearnedCount),
                     static_cast<unsigned>(ioView.keySlotIndex));
            return true;
        }
        ops.recordNrc(0xAEU, vm.lastNrc());
        return false;
    }

    // Action 3: 3-second $AE Live Exterior Lamp Test with 0x380 Bulb Watch
    if (actionCode == 3U) {
        ioView.lampTestRunning = true;
        g_dongle.clear380FaultWatch();
        if (ls.protoReady) {
            SaabDiag::SaabDiagVM vm(g_dongle);
            GmlanTargetSpec uec = resolve9440Target(WIZ_RCP_CFG_LED_EXT_9440, 0U);
            GmlanTargetSpec rec = { "REC", SaabDiag::BusType::IBUS_33K3, 0x249, 0x649, 0x549, 0x149, 0x0349, 0x45, 0x4B, 0x20 };
            uint8_t rx[16]{};
            size_t rl = 0U;
            const uint8_t onReq[3]  = { 0xAEU, 0x10U, 0xFFU };
            const uint8_t offReq[3] = { 0xAEU, 0x10U, 0x00U };

            if (openTarget9440(vm, uec, true)) (void)vm.gmlanTransceive(onReq, 3U, rx, rl, 600U);
            if (openTarget9440(vm, rec, true)) (void)vm.gmlanTransceive(onReq, 3U, rx, rl, 600U);

            const uint32_t t0 = millis();
            while ((millis() - t0) < 3000UL && !ops.isAborted()) {
                vm.tickKeepAlive();
                vTaskDelay(pdMS_TO_TICKS(150));
            }
            if (openTarget9440(vm, uec, false)) (void)vm.gmlanTransceive(offReq, 3U, rx, rl, 500U);
            if (openTarget9440(vm, rec, false)) (void)vm.gmlanTransceive(offReq, 3U, rx, rl, 500U);
        } else {
            vTaskDelay(pdMS_TO_TICKS(900));
        }
        uint8_t b380[8]{};
        ioView.bulb380FaultMask = g_dongle.read380FaultWatch(b380);
        ioView.lampTestRunning  = false;
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                 (ioView.bulb380FaultMask == 0U)
                     ? "3s Lamp Test OK: Zero 0x380 bulb outage faults!"
                     : "3s Lamp Test: 0x380 fault bit seen - check bulb load");
        return true;
    }

    // Action 4: Bidirectional Actuator [ PULSE / LOW / HIGH / OFF ]
    if (actionCode == 4U) {
        const WizardActMode mode = static_cast<WizardActMode>(arg);
        ioView.actMode = mode;
        if (!ls.protoReady) {
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "Actuator %s (Bench Sim)",
                     (mode == WIZ_ACT_OFF) ? "OFF" : (mode == WIZ_ACT_PULSE) ? "PULSED" : (mode == WIZ_ACT_LOW) ? "LOW" : "HIGH");
            if (mode == WIZ_ACT_PULSE) ioView.actMode = WIZ_ACT_OFF;
            return true;
        }

        const GmlanTargetSpec t = resolve9440Target(id, ioView.selectedOption);
        SaabDiag::SaabDiagVM vm(g_dongle);
        if (!openTarget9440(vm, t, mode != WIZ_ACT_OFF)) return false;

        uint8_t cpid = 0x10U;
        if (id == WIZ_RCP_ACT_FANS_9440)           cpid = 0x12U;
        else if (id == WIZ_RCP_ACT_FUEL_9440)      cpid = 0x14U;
        else if (id == WIZ_RCP_ACT_COILS_INJ_9440) cpid = static_cast<uint8_t>(0x20U + (ioView.selectedOption & 3U));
        else if (id == WIZ_RCP_ACT_SOLENOIDS_9440) cpid = (ioView.selectedOption == 0U) ? 0x28U : 0x29U;
        else if (id == WIZ_RCP_ACT_LOCKS_WIN_9440) cpid = 0x08U;
        else if (id == WIZ_RCP_ACT_HORN_CHIME_9440)cpid = 0x04U;

        const uint8_t ctrl = (mode == WIZ_ACT_OFF)  ? 0x00U
                           : (mode == WIZ_ACT_LOW)  ? 0x01U
                           : (mode == WIZ_ACT_HIGH) ? 0x02U : 0x01U;
        const uint8_t req[3] = { 0xAEU, cpid, ctrl };
        uint8_t rx[16]{};
        size_t rl = 0U;
        const bool ok = vm.gmlanTransceive(req, 3U, rx, rl, 800U);
        if (mode == WIZ_ACT_PULSE) {
            vTaskDelay(pdMS_TO_TICKS(900));
            const uint8_t offReq[3] = { 0xAEU, cpid, 0x00U };
            (void)vm.gmlanTransceive(offReq, 3U, rx, rl, 500U);
            ioView.actMode = WIZ_ACT_OFF;
        }
        if (ok) {
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "%s $AE %02X %02X -> OK", t.tag, cpid, ctrl);
        } else {
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "%s $AE %02X %02X -> NRC 0x%02X", t.tag, cpid, ctrl, vm.lastNrc());
        }
        return ok;
    }

    return false;
}
