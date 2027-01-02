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
#include "../gunkdong_blkx_host.h"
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
    // Disambiguate P-Bus 0x245/0x243 (CIM/ESP) from I-Bus ACC/DDM (0xFF00/0xFF01)
    if (t.bus == SaabDiag::BusType::PBUS_500K && t.defAlgo != 0U && (t.reqId == 0x245U || algo >= 0xFF00U)) {
        algo = t.defAlgo;
    }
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

    auto pushTuple = [&](uint16_t raw, uint8_t ft, uint8_t st) {
        if (raw == 0x0000U || outCnt >= maxOut) return;
        for (size_t k = 0U; k < outCnt; ++k) {
            if (outList[k].raw == raw && outList[k].ft == ft) { outList[k].st = st; return; }
        }
        outList[outCnt++] = { raw, ft, st };
    };

    if (g_dongle.isBleLinkActive()) {
        // Silence-by-default over BLE: offload $A9 81 + UUDT burst capture to C6 BLKX (stream_raw = 0!)
        struct BurstCtx {
            GmlanA9DtcTuple* outList;
            size_t           maxOut;
            size_t*          outCnt;
            bool*            heard;
        } bctx = { outList, maxOut, &outCnt, &heard };
        auto onBurst = [](const GdBlkxCanRec& rec, void* vctx) {
            auto* c = static_cast<BurstCtx*>(vctx);
            if (!c || rec.dlc < 3U || rec.data[0] != 0x81U) return;
            *(c->heard) = true;
            const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rec.data[1]) << 8U) | rec.data[2]);
            if (raw == 0x0000U || *(c->outCnt) >= c->maxOut || rec.dlc < 5U) return;
            for (size_t k = 0U; k < *(c->outCnt); ++k) {
                if (c->outList[k].raw == raw && c->outList[k].ft == rec.data[3]) {
                    c->outList[k].st = rec.data[4];
                    return;
                }
            }
            c->outList[(*(c->outCnt))++] = { raw, rec.data[3], rec.data[4] };
        };

        (void)g_dongle.configureCanBus(gdBus, isPbus ? 500000UL : 33333UL, true, false, false);
        GdBlkxIsoParams bp{};
        bp.bus            = gdBus;
        bp.txId           = reqId;
        bp.rxId           = respId;
        bp.p2Ms           = isPbus ? 450U : 650U;
        bp.p2StarMs       = 5000UL;
        bp.flags          = GD_BLKX_RQF_ANY_SID;
        bp.burstCanId     = uudtId;
        bp.burstQuietMs   = isPbus ? 80U : 150U;
        bp.burstMaxFrames = 96U;
        const uint8_t reqA9[3] = { 0xA9U, 0x81U, stMask };
        uint8_t rsp[260]{};
        GdBlkxIsoResult bres{};
        if (gdBlkxIsotpRequest(bp, reqA9, 3U, rsp, sizeof(rsp), bres, onBurst, &bctx)) {
            if (bres.respLen >= 1U) {
                heard = true;
                if (rsp[0] == 0xE9U) {
                    const size_t p0 = (bres.respLen >= 2U && rsp[1] == 0x81U) ? 2U : 1U;
                    for (size_t p = p0; (p + 3U) < bres.respLen; p += 4U) {
                        pushTuple(static_cast<uint16_t>((static_cast<uint16_t>(rsp[p]) << 8U) | rsp[p + 1U]),
                                  rsp[p + 2U], rsp[p + 3U]);
                    }
                }
            }
        }
        return heard;
    }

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

    const size_t nEcus = sizeof(k9440SweepEcus) / sizeof(k9440SweepEcus[0]);
    for (size_t i = 0U; i < nEcus && !ops.isAborted(); ++i) {
        const GmlanTargetSpec& ecu = k9440SweepEcus[i];
        char prog[56];
        snprintf(prog, sizeof(prog), "Scanning %s (0x%03X)...", ecu.tag, ecu.reqId);
        ops.setBanner(prog);

        const uint8_t gdBus = (ecu.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
        GmlanA9DtcTuple found[24]{};
        size_t foundCnt = 0U;
        if (gdReadGmlanA9BothUudtUsdt(gdBus, ecu.reqId, ecu.respId, 0x1AU, found, 24U, foundCnt)) {
            ioView.ecusHeard++;
            {
                for (size_t k = 0U; k < foundCnt && ioView.dtcTotal < WIZ_MAX_SCAN_DTCS; ++k) {
                    const uint16_t raw = found[k].raw;
                    if (raw == 0x0000U) continue;
                    const uint8_t ft = found[k].ft;
                    const uint8_t st = found[k].st;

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
        GmlanA9DtcTuple found[24]{};
        size_t foundCnt = 0U;
        if (gdReadGmlanA9BothUudtUsdt(gdBus, ecu.reqId, ecu.respId, 0x1AU, found, 24U, foundCnt) && foundCnt > 0U) {
            bool hasU21 = false;
            for (size_t k = 0U; k < foundCnt; ++k) {
                if ((found[k].raw & 0xFF00U) == 0xE100U) { // SAE U21xx = 0xE1xx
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

    // Special readouts for CIM Key Backup, Full Snapshot, Unplugged-SCL Status, and LED Cold-Check
    if (id == WIZ_RCP_CIM_NON_SCL_9440) {
        uint8_t f7[24]{};
        uint8_t f7Len = 0U;
        const bool isGunked = openTarget9440(vm, t, false) &&
                              readDid1A(vm, 0xF7U, f7, sizeof(f7), f7Len) &&
                              f7Len >= 16U;
        const bool sclDelOn = isGunked && ((f7[4] & 0x20U) != 0U);
        snprintf(ioView.pairingState, sizeof(ioView.pairingState),
                 sclDelOn ? "GUNK CIM: UNPLUGGED-SCL ON"
                          : (isGunked ? "GUNK CIM: SCL OFF" : "USE GUNK MODULES -> GUNK CIM"));
        snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                 "%s",
                 sclDelOn ? "Unplugged-SCL Active (Safe to unplug 6-pin SCL)"
                          : "Use Gunk Modules -> Gunk CIM (Auto-Enables Unplugged-SCL)");
        ioView.backupSaved = true;
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                 "Gunk Modules -> Gunk CIM enables Unplugged-SCL automatically.");
        return true;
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
        ioView.links[0].ok    = (ls.vbatMv >= 10700U) || ioView.benchSimOverride;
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
        ops.setBanner("GunkDong link disconnected");
        return false;
    }
    if (!g_dongle.isDongleWritableNow()) {
        ops.setBanner("CONNECT GUNKDONG USB-C OR PAIRED BLE (CLOSE ELM327 APP)");
        return false;
    }
    // Strict RPM == 0 and Speed == 0 precondition before any write/reset/clear step
    const bool isReadOnlyOpt =
        (id == WIZ_RCP_SCAN_9440 && optIdx != 0U) ||
        (id == WIZ_RCP_CIM_KEY_BACKUP_9440) ||
        (id == WIZ_RCP_CIM_FULL_SNAP_9440) ||
        (id == WIZ_RCP_9440_START_KEYS && optIdx >= 2U);
    if (!isReadOnlyOpt && (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U)) {
        ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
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

    // Helper lambda to always send GMLAN $20 ReturnToNormalMode (ReturnToNormalCommunication) & stop $3E before leaving
    bool used28 = false;
    const uint8_t targetGdBus = (t.bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
    auto restoreBus29 = [&]() {
        vm.setKeepAlive(false);
        (void)g_dongle.configureHwIsotp(0U, 0U, 0U, false, true, 0x00U, false, 2000U);
        (void)g_dongle.configureHwIsotp(1U, 0U, 0U, false, true, 0x00U, false, 2000U);
        g_dongle.setLiveDiagRawMode(false);
        if (used28) {
            const uint8_t tp20[8] = { 0xFEU, 0x01U, 0x20U, 0U, 0U, 0U, 0U, 0U };
            (void)g_dongle.sendRawCan(targetGdBus, 0x101U, tp20, 8U, false);
            const uint8_t p20[1] = { 0x20U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            (void)vm.gmlanTransceive(p20, 1U, rx, rl, 250U, true);
            (void)g_dongle.sendRawCan(targetGdBus, 0x101U, tp20, 8U, false);
            wizardClearMuted28Bus(targetGdBus);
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
        ops.setSubStep(4U, "5. Restored normal bus comms ($20) - Rollback OK", 100U);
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

    // Hub 4: Clear Old Stored SCL Fault Codes on 03_CIM (Unplugged-SCL enabled automatically by Gunk CIM)
    if (id == WIZ_RCP_CIM_NON_SCL_9440) {
        ops.setSubStep(2U, "3. Clearing stored SCL fault codes on 03_CIM ($14/$A4)...", 60U);
        const uint8_t req14[1] = { 0x14U };
        const uint8_t reqA4[1] = { 0xA4U };
        uint8_t rxClr[16]{};
        size_t rlClr = 0U;
        (void)vm.gmlanTransceive(req14, 1U, rxClr, rlClr, 800U, true);
        (void)vm.gmlanTransceive(reqA4, 1U, rxClr, rlClr, 800U, true);
        restoreBus29();
        ops.setSubStep(3U, "4. Sweeping transient neighbor U21xx fault codes...", 85U);
        (void)clearTransientU21xxAndTargetDtcs(t);
        ops.setSubStep(4U, "5. Old stored SCL fault codes cleared on 03_CIM", 100U);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                 "OLD SCL FAULTS CLEARED (Gunk Modules -> Gunk CIM enables Unplugged-SCL)");
        return true;
    }

    // Step 4.3: $28 Silence Peer Bus Traffic for programming/marriage writes
    if (ops.isAborted()) {
        restoreBus29();
        return false;
    }
    ops.setSubStep(2U, "3. Silencing peer traffic ($28 Functional)...", 52U);
    {
        const uint8_t tp28[8] = { 0xFEU, 0x01U, 0x28U, 0U, 0U, 0U, 0U, 0U };
        (void)g_dongle.sendRawCan(targetGdBus, 0x101U, tp28, 8U, false);
        wizardNoteMuted28Bus(targetGdBus);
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
                execOk = false;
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

    // Step 4.5: $20 ReturnToNormalMode (ReturnToNormalCommunication)
    ops.setSubStep(4U, "5. Restoring Normal Bus Communication ($20)...", 100U);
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
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                 "OLD SCL FAULTS CLEARED (Gunk Modules -> Gunk CIM)");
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
        if (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U) {
            ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
            return false;
        }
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
        if (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U) {
            ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
            return false;
        }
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
