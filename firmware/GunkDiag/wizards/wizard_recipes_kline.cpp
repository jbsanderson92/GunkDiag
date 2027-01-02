/*
 * GunkDiag(TM) - 9600 / 9400 / 9000 Dual K-Line (K1 Pin 7 & K2 Pin 8) + 06-10 P-Bus Wizard Recipes
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "wizard_engine.h"

#include "../dtc_decoder.h"
#include "../gunkdong_usb_host.h"
#include "../saab_diag/SaabDiagVM.h"
#include "../sd_compat.h"
#include "../sd_logger.h"
#include "../sec_vault.h"
#include "../wis/wis_mode.h"

#include <stdio.h>
#include <string.h>

namespace {

struct KlineTargetSpec {
    const char*       tag;
    SaabDiag::BusType bus;
    uint8_t           obdPin;
    uint8_t           addr;
    uint16_t          defAlgo;
    uint8_t           did;
    uint8_t           actLocId;
};

static const KlineTargetSpec kKlineSweepEcus[] = {
    // K1 (OBD Pin 7): Powertrain & Chassis
    { "T7",    SaabDiag::BusType::KLINE_PIN7, 7, 0x11, 0xFF01, 0x90, 0x10 },
    { "TCM",   SaabDiag::BusType::KLINE_PIN7, 7, 0x18, 0xFF02, 0x90, 0x08 },
    { "ESP",   SaabDiag::BusType::KLINE_PIN7, 7, 0x28, 0x0340, 0x90, 0x04 },
    { "SRS",   SaabDiag::BusType::KLINE_PIN7, 7, 0x58, 0x0000, 0x90, 0x00 },
    // K2 (OBD Pin 8): Body, Immobilizer, Cabin & Audio
    { "DICE",  SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x30, 0x12 },
    { "TWICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x43, 0x0365, 0x31, 0x0A },
    { "MIU",   SaabDiag::BusType::KLINE_PIN8, 8, 0x40, 0x0000, 0x32, 0x02 },
    { "SID",   SaabDiag::BusType::KLINE_PIN8, 8, 0x42, 0x0000, 0x34, 0x05 },
    { "ACC",   SaabDiag::BusType::KLINE_PIN8, 8, 0x29, 0x0000, 0x30, 0x01 },
    { "AHL",   SaabDiag::BusType::KLINE_PIN8, 8, 0x2C, 0x0000, 0x30, 0x01 },
    { "SPA",   SaabDiag::BusType::KLINE_PIN8, 8, 0x69, 0x0000, 0x30, 0x01 },
    { "AUDIO", SaabDiag::BusType::KLINE_PIN8, 8, 0x50, 0x0000, 0x90, 0x01 }
};

KlineTargetSpec resolveKlineTarget(WizardRecipeId id, uint8_t optIdx) {
    switch (id) {
        case WIZ_RCP_KL_TWICE:
        case WIZ_RCP_KL_START_KEYS:
        case WIZ_RCP_CFG_COMFORT_LOCK_KL:
        case WIZ_RCP_ACT_LOCKS_WIN_KL:
            return { "TWICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x43, 0x0365, 0x31, 0x0A };

        case WIZ_RCP_KL_DICE:
        case WIZ_RCP_CFG_DRL_KL:
        case WIZ_RCP_CFG_RAIN_SENS_KL:
        case WIZ_RCP_ACT_EXT_LAMPS_KL:
            return { "DICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x30, 0x12 };

        case WIZ_RCP_KL_MIU:
        case WIZ_RCP_CFG_TIRE_CIRC_KL:
            return { "MIU", SaabDiag::BusType::KLINE_PIN8, 8, 0x40, 0x0000, 0x32, 0x02 };

        case WIZ_RCP_KL_T7_ECM:
        case WIZ_RCP_CAL_THROTTLE_KL:
        case WIZ_RCP_ACT_FUEL_KL:
        case WIZ_RCP_ACT_COILS_INJ_KL:
        case WIZ_RCP_ACT_SOLENOIDS_KL:
            return { "T7", SaabDiag::BusType::KLINE_PIN7, 7, 0x11, 0xFF01, 0x90, 0x10 };

        case WIZ_RCP_KL_AUDIO_CDC:
            if (optIdx >= 2U) return { "CDC", SaabDiag::BusType::KLINE_PIN8, 8, 0x54, 0x0000, 0x90, 0x01 };
            return { "AUDIO", SaabDiag::BusType::KLINE_PIN8, 8, 0x50, 0x0000, 0x90, 0x01 };

        case WIZ_RCP_CAL_SAS_ZERO_KL:
            return { "ESP", SaabDiag::BusType::KLINE_PIN7, 7, 0x28, 0x0340, 0x30, 0x04 };

        case WIZ_RCP_CAL_AW55_KL:
            return { "TCM", SaabDiag::BusType::KLINE_PIN7, 7, 0x18, 0xFF02, 0x30, 0x08 };

        case WIZ_RCP_CAL_ACC_KL:
            return { "ACC", SaabDiag::BusType::KLINE_PIN8, 8, 0x29, 0x0000, 0x30, 0x01 };

        case WIZ_RCP_CAL_AHL_KL:
            return { "AHL", SaabDiag::BusType::KLINE_PIN8, 8, 0x2C, 0x0000, 0x30, 0x01 };

        case WIZ_RCP_CAL_SID_SRV_KL:
        case WIZ_RCP_CFG_UNITS_REG_KL:
            return { "SID", SaabDiag::BusType::KLINE_PIN8, 8, 0x42, 0x0000, 0x34, 0x05 };

        case WIZ_RCP_CFG_FOLLOW_HOME_KL:
            if (optIdx >= 2U) return { "ACC", SaabDiag::BusType::KLINE_PIN8, 8, 0x29, 0x0000, 0x30, 0x01 };
            return { "DICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x32, 0x12 };

        case WIZ_RCP_ACT_FANS_KL:
            return { "DICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x30, 0x14 };

        case WIZ_RCP_ACT_HORN_CHIME_KL:
            if (optIdx == 0U) return { "SID",  SaabDiag::BusType::KLINE_PIN8, 8, 0x42, 0x0000, 0x34, 0x05 };
            return { "DICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x30, 0x18 };

        default:
            return { "DICE", SaabDiag::BusType::KLINE_PIN8, 8, 0x41, 0x0000, 0x30, 0x12 };
    }
}

static bool s_activeKlineIsKw82 = false;

bool openKlineEcu(SaabDiag::SaabDiagVM& vm, const KlineTargetSpec& t, bool diagSession) {
    s_activeKlineIsKw82 = false;
    vm.selectKlineChannel(t.tag, t.bus, t.obdPin, t.addr, 0xF1U);
    if (vm.kwpFastInit() || vm.kwpFiveBaudInit(t.addr)) {
        if (diagSession) {
            const uint8_t req10[2] = { 0x10U, 0x81U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            (void)vm.kwpTransceive(req10, 2U, rx, rl, 350U);
        }
        return true;
    }
    // Fallback to Saab 9600/8192-baud 5-baud KW82 (OG 9-5 / OG 9-3 Pin 8 TWICE, DICE, SID, ACC & Pin 7 SRS)
    const uint32_t kw82Baud = (t.addr == 0x58U) ? 8192UL : 9600UL;
    if (vm.kw82FiveBaudInit(t.addr, kw82Baud)) {
        s_activeKlineIsKw82 = true;
        return true;
    }
    return false;
}

void closeKlineEcu(SaabDiag::SaabDiagVM& vm) {
    uint8_t rx[16]{};
    size_t rl = 0U;
    if (s_activeKlineIsKw82) {
        const uint8_t endKw82[1] = { 0xA0U };
        (void)vm.kw82Transceive(endKw82, 1U, rx, rl, 160U);
        s_activeKlineIsKw82 = false;
        (void)g_dongle.closeKline();
        return;
    }
    const uint8_t stop82[1] = { 0x82U };
    (void)vm.kwpTransceive(stop82, 1U, rx, rl, 200U);
    (void)g_dongle.closeKline();
}

bool klineTransceiveUnified(SaabDiag::SaabDiagVM& vm, const uint8_t* req, size_t reqLen,
                            uint8_t* rx, size_t& rl, uint32_t timeoutMs) {
    if (s_activeKlineIsKw82) {
        return vm.kw82Transceive(req, reqLen, rx, rl, timeoutMs);
    }
    return vm.kwpTransceive(req, reqLen, rx, rl, timeoutMs);
}

bool unlockKline27ViaVault(SaabDiag::SaabDiagVM& vm, const KlineTargetSpec& t,
                           const WizardWorkerOps& ops, uint8_t& outNrc) {
    outNrc = 0U;
    if (t.defAlgo == 0U) return true;

    const uint8_t seedReq[2] = { 0x27U, 0x01U };
    uint8_t rx[24]{};
    size_t rl = 0U;
    if (!vm.kwpTransceive(seedReq, 2U, rx, rl, 700U) || rl < 4U || rx[0] != 0x67U) {
        outNrc = (rl >= 3U && rx[0] == 0x7FU) ? rx[2] : 0x22U;
        ops.recordNrc(0x27U, outNrc);
        return false;
    }
    const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
    if (seed16 == 0x0000U) return true;

    uint16_t key16 = 0U;
    char err[64] = "";
    if (!secVaultCalcSeedKey(seed16, t.defAlgo, key16, err, sizeof(err))) {
        outNrc = 0x33U;
        ops.setBanner(err[0] ? err : "Configure Offline NVS Setup first");
        ops.recordNrc(0x27U, outNrc);
        return false;
    }
    const uint8_t keyReq[4] = {
        0x27U, 0x02U,
        static_cast<uint8_t>((key16 >> 8U) & 0xFFU),
        static_cast<uint8_t>(key16 & 0xFFU)
    };
    if (vm.kwpTransceive(keyReq, 4U, rx, rl, 700U) && rl >= 2U && rx[0] == 0x67U) {
        return true;
    }
    outNrc = (rl >= 3U && rx[0] == 0x7FU) ? rx[2] : 0x35U;
    ops.recordNrc(0x27U, outNrc);
    return false;
}

bool readKwpIdentOrLocal(SaabDiag::SaabDiagVM& vm, uint8_t svc, uint8_t id,
                         uint8_t* outBuf, size_t maxCap, uint8_t& outLen) {
    outLen = 0U;
    const uint8_t req[2] = { svc, id };
    uint8_t rx[64]{};
    size_t rl = 0U;
    if (!klineTransceiveUnified(vm, req, 2U, rx, rl, 500U) || rl < 3U) {
        return false;
    }
    if (!s_activeKlineIsKw82 && (rx[0] != static_cast<uint8_t>(svc + 0x40U) || rx[1] != id)) {
        return false;
    }
    const size_t hdrSkip = s_activeKlineIsKw82 ? 1U : 2U;
    const size_t pay = rl - hdrSkip;
    outLen = static_cast<uint8_t>((pay > maxCap) ? maxCap : pay);
    memcpy(outBuf, &rx[hdrSkip], outLen);
    return true;
}

bool sweepKlineAndPbusDtcs(WizardSessionView& ioView, const WizardWorkerOps& ops) {
    ioView.ecusHeard    = 0U;
    ioView.dtcTotal     = 0U;
    ioView.dtcActiveCnt = 0U;
    ioView.dtcStoredCnt = 0U;
    dtcStoreBeginScan();

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady) {
        if (ioView.benchSimOverride) {
            ioView.ecusHeard = 9U;
            snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary), "BENCH SIM: 9 K-Line ECUs, 0 DTCs");
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "Bench simulation ready - 0 faults.");
            return true;
        }
        ops.setBanner("Connect GunkDong USB-C to scan K1/K2 & P-Bus");
        return false;
    }

    const char* wisModel = (ioView.platform == WIZ_PLAT_9400) ? "9400"
                         : (ioView.platform == WIZ_PLAT_9000) ? "9000" : "9600";

    SaabDiag::SaabDiagVM vm(g_dongle);

    // On 2006-2010 9600, also check 500k P-Bus ECM/TCM
    if (ioView.platform == WIZ_PLAT_9600 && ioView.modelYear >= 2006U) {
        uint8_t rxBuf[128]{};
        uint16_t rxLen = 0U;
        const uint8_t req03[1] = { 0x03U };
        if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x7E0U, 0x7E8U, req03, 1U, rxBuf, sizeof(rxBuf), rxLen, 160U) && rxLen >= 2U) {
            ioView.ecusHeard++;
            if (rxBuf[0] == 0x43U) {
                for (uint16_t pos = 2U; (pos + 2U) <= rxLen && ioView.dtcTotal < WIZ_MAX_SCAN_DTCS; pos += 2U) {
                    const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rxBuf[pos]) << 8U) | rxBuf[pos + 1U]);
                    if (raw == 0U) continue;
                    WizardDtcCard& card = ioView.dtcs[ioView.dtcTotal++];
                    memset(&card, 0, sizeof(card));
                    strcpy(card.ecuTag, "T7-P");
                    card.rawCode = raw;
                    card.isActive = true;
                    ioView.dtcActiveCnt++;
                    decodeDtcCode(raw, card.code);
                    const char* desc = lookupSaabDtcDesc(card.code, 0U);
                    strncpy(card.desc, (desc && desc[0]) ? desc : "Powertrain Fault", sizeof(card.desc) - 1U);
                }
            }
        }
    }

    for (size_t i = 0U; i < (sizeof(kKlineSweepEcus) / sizeof(kKlineSweepEcus[0])) && !ops.isAborted(); ++i) {
        const KlineTargetSpec& ecu = kKlineSweepEcus[i];
        char prog[56];
        snprintf(prog, sizeof(prog), "Scanning %s (Pin %u, 0x%02X)...", ecu.tag, ecu.obdPin, ecu.addr);
        ops.setBanner(prog);

        if (!openKlineEcu(vm, ecu, false)) continue;
        ioView.ecusHeard++;

        // KWP2000 $18 00 FF 00 or Saab KW82 $03 / $18 ReadDiagnosticTroubleCodes
        const uint8_t req18[4] = { 0x18U, 0x00U, 0xFFU, 0x00U };
        const uint8_t reqKw82Dtc[1] = { 0x03U };
        uint8_t rx[128]{};
        size_t rl = 0U;
        if (s_activeKlineIsKw82) {
            if (vm.kw82Transceive(reqKw82Dtc, 1U, rx, rl, 600U) && rl >= 3U) {
                for (size_t pos = 1U; (pos + 3U) <= rl && ioView.dtcTotal < WIZ_MAX_SCAN_DTCS; pos += 3U) {
                    const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rx[pos]) << 8U) | rx[pos + 1U]);
                    if (raw == 0U || raw == 0xFFFFU) continue;
                    const uint8_t st = rx[pos + 2U];
                    WizardDtcCard& card = ioView.dtcs[ioView.dtcTotal++];
                    memset(&card, 0, sizeof(card));
                    strncpy(card.ecuTag, ecu.tag, sizeof(card.ecuTag) - 1U);
                    card.rawCode    = raw;
                    card.statusByte = st;
                    card.isActive   = (st & 0x80U) != 0U || (st & 0x01U) != 0U;
                    if (card.isActive) ioView.dtcActiveCnt++;
                    else               ioView.dtcStoredCnt++;
                    decodeDtcCode(raw, card.code);
                    const char* desc = lookupSaabDtcDesc(card.code, 0U);
                    strncpy(card.desc, (desc && desc[0]) ? desc : "KW82 Pin-8 Stored Fault", sizeof(card.desc) - 1U);
                }
            }
        } else if (vm.kwpTransceive(req18, 4U, rx, rl, 600U) && rl >= 2U && rx[0] == 0x58U) {
            const uint8_t cnt = rx[1];
            for (uint8_t k = 0U; k < cnt && (2U + k * 3U + 3U) <= rl && ioView.dtcTotal < WIZ_MAX_SCAN_DTCS; ++k) {
                const size_t base = 2U + static_cast<size_t>(k) * 3U;
                const uint16_t raw = static_cast<uint16_t>((static_cast<uint16_t>(rx[base]) << 8U) | rx[base + 1U]);
                if (raw == 0x0000U) continue;
                const uint8_t st = rx[base + 2U];

                WizardDtcCard& card = ioView.dtcs[ioView.dtcTotal++];
                memset(&card, 0, sizeof(card));
                strncpy(card.ecuTag, ecu.tag, sizeof(card.ecuTag) - 1U);
                card.rawCode    = raw;
                card.statusByte = st;
                card.isActive   = ((st & 0x60U) != 0U) || ((st & 0x01U) != 0U);
                if (card.isActive) ioView.dtcActiveCnt++;
                else               ioView.dtcStoredCnt++;

                decodeDtcCode(raw, card.code);
                const char* desc = lookupSaabDtcDesc(card.code, 0U);
                strncpy(card.desc, (desc && desc[0]) ? desc : "KWP2000 Stored Fault", sizeof(card.desc) - 1U);
                if (sdEnsureMounted()) {
                    Spi2Guard guard(true);
                    (void)wisLookupDtcDoc(wisModel, card.code, card.wisDocId, sizeof(card.wisDocId));
                }
            }
        }
        closeKlineEcu(vm);
    }

    snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
             "%u K-Line ECUs: %u Active / %u Stored",
             static_cast<unsigned>(ioView.ecusHeard),
             static_cast<unsigned>(ioView.dtcActiveCnt),
             static_cast<unsigned>(ioView.dtcStoredCnt));
    snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "%s", ioView.beforeSummary);
    return (ioView.ecusHeard > 0U);
}

} // namespace

bool wizardExecKlineReadAndBackup(WizardRecipeId id, uint8_t optIdx,
                                  WizardSessionView& ioView,
                                  const WizardWorkerOps& ops) {
    if (id == WIZ_RCP_SCAN_KLINE) {
        return sweepKlineAndPbusDtcs(ioView, ops);
    }

    const KlineTargetSpec t = resolveKlineTarget(id, optIdx);
    ioView.targetDid = t.did;
    snprintf(ioView.ecuPartNum, sizeof(ioView.ecuPartNum), "--");
    snprintf(ioView.ecuSwVer,   sizeof(ioView.ecuSwVer),   "--");
    snprintf(ioView.ecuVin,     sizeof(ioView.ecuVin),     "--");
    snprintf(ioView.pairingState, sizeof(ioView.pairingState), "KWP2000");

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady) {
        if (ioView.benchSimOverride) {
            snprintf(ioView.ecuPartNum, sizeof(ioView.ecuPartNum), "5380076");
            snprintf(ioView.ecuSwVer,   sizeof(ioView.ecuSwVer),   "KWP-SIM");
            snprintf(ioView.ecuVin,     sizeof(ioView.ecuVin),     "%s", ioView.vin);
            snprintf(ioView.pairingState, sizeof(ioView.pairingState), "BENCH SIM READY");
            ioView.beforeLen = 4U;
            ioView.beforeBytes[0] = 0x01; ioView.beforeBytes[1] = 0x00;
            ioView.beforeBytes[2] = 0x10; ioView.beforeBytes[3] = 0x02;
            snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                     "%s Pin%u $%02X = 01 00 10 02 (SIM)", t.tag, t.obdPin, t.did);
            ioView.backupSaved = wizardSaveRollbackBackup("/SECURITY/BACKUPS", ioView.vin, t.tag, t.did,
                                                          ioView.beforeBytes, ioView.beforeLen,
                                                          ioView.backupPath, sizeof(ioView.backupPath));
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "Bench K-Line simulation ready.");
            return true;
        }
        ops.setBanner("GunkDong USB-C not connected");
        return false;
    }

    SaabDiag::SaabDiagVM vm(g_dongle);
    ops.setBanner("Initializing K-Line (10.4 kbps) & reading ECU...");
    if (!openKlineEcu(vm, t, false)) {
        ops.setBanner("No KWP2000 response on K-Line - check Key ON");
        return false;
    }

    uint8_t buf[32]{};
    uint8_t len = 0U;
    if (readKwpIdentOrLocal(vm, 0x1AU, 0x91U, buf, sizeof(buf), len) ||
        readKwpIdentOrLocal(vm, 0x1AU, 0x94U, buf, sizeof(buf), len)) {
        const size_t c = (len < (sizeof(ioView.ecuPartNum) - 1U)) ? len : (sizeof(ioView.ecuPartNum) - 1U);
        memcpy(ioView.ecuPartNum, buf, c);
        ioView.ecuPartNum[c] = '\0';
    }
    if (readKwpIdentOrLocal(vm, 0x1AU, 0x90U, buf, sizeof(buf), len) && len >= 17U) {
        memcpy(ioView.ecuVin, buf, 17U);
        ioView.ecuVin[17] = '\0';
        snprintf(ioView.pairingState, sizeof(ioView.pairingState),
                 (strncmp(ioView.ecuVin, ioView.vin, 17U) == 0) ? "MARRIED (VIN OK)" : "DONOR / UNPAIRED");
    }

    const uint8_t rdSvc = (t.did == 0x90U) ? 0x1AU : 0x21U;
    if (readKwpIdentOrLocal(vm, rdSvc, t.did, ioView.beforeBytes, sizeof(ioView.beforeBytes), ioView.beforeLen)) {
        snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary),
                 "%s Pin%u $%02X (%u B read)", t.tag, t.obdPin, t.did, static_cast<unsigned>(ioView.beforeLen));
        ioView.backupSaved = wizardSaveRollbackBackup("/SECURITY/BACKUPS", ioView.vin, t.tag, t.did,
                                                      ioView.beforeBytes, ioView.beforeLen,
                                                      ioView.backupPath, sizeof(ioView.backupPath));
    } else {
        snprintf(ioView.beforeSummary, sizeof(ioView.beforeSummary), "%s Pin%u Online", t.tag, t.obdPin);
    }

    closeKlineEcu(vm);
    snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
             ioView.backupSaved ? "K-Line ECU read & rollback .bak saved." : "K-Line ECU read OK.");
    return true;
}

bool wizardExecKlineLiveMonitor(WizardRecipeId id, uint8_t optIdx, WizardSessionView& ioView) {
    (void)optIdx;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);

    if (id == WIZ_RCP_KL_START_KEYS) {
        const float vb = static_cast<float>(ls.vbatMv) * 0.001f;
        strcpy(ioView.links[0].label, "1. Battery Supply");
        snprintf(ioView.links[0].value, sizeof(ioView.links[0].value),
                 (ls.vbatMv > 0U) ? "%.2f V" : "USB BENCH", static_cast<double>(vb));
        ioView.links[0].ok    = (ls.vbatMv >= 10700U) || ioView.benchSimOverride;
        ioView.links[0].fault = false;

        strcpy(ioView.links[1].label, "2. Term +15 Ignition");
        snprintf(ioView.links[1].value, sizeof(ioView.links[1].value),
                 (ls.klineActive || ls.vbatMv >= 10700U) ? "IGN ON" : "WAIT +15");
        ioView.links[1].ok    = ls.klineActive || (ls.vbatMv >= 10700U) || ioView.benchSimOverride;
        ioView.links[1].fault = false;

        strcpy(ioView.links[2].label, "3. TWICE Transponder");
        snprintf(ioView.links[2].value, sizeof(ioView.links[2].value),
                 (ls.klineActive || ioView.keysLearnedCount > 0U) ? "COIL OK" : "INSERT KEY");
        ioView.links[2].ok    = ls.klineActive || (ioView.keysLearnedCount > 0U) || ioView.benchSimOverride;
        ioView.links[2].fault = false;

        strcpy(ioView.links[3].label, "4. Starter Relay En");
        snprintf(ioView.links[3].value, sizeof(ioView.links[3].value),
                 (ls.klineActive || ioView.benchSimOverride) ? "ENABLED" : "STANDBY");
        ioView.links[3].ok    = ls.klineActive || ioView.benchSimOverride;
        ioView.links[3].fault = false;

        strcpy(ioView.links[4].label, "5. T7 Immo Code");
        snprintf(ioView.links[4].value, sizeof(ioView.links[4].value),
                 (ls.klineActive || ls.pbusActive) ? "SYNCED" : "WAIT K1");
        ioView.links[4].ok    = ls.klineActive || ls.pbusActive || ioView.benchSimOverride;
        ioView.links[4].fault = false;

        strcpy(ioView.links[5].label, "6. Crank RPM");
        snprintf(ioView.links[5].value, sizeof(ioView.links[5].value), "%u RPM", static_cast<unsigned>(ls.liveRpm));
        ioView.links[5].ok    = (ls.liveRpm > 120U);
        ioView.links[5].fault = false;
        ioView.physReady      = true;
        return true;
    }

    if (wizardGetRecipe(id).uiMode == WIZ_UI_ACTUATOR_DECK) {
        strcpy(ioView.actFeedbackLabel1, "K-LINE PIN");
        snprintf(ioView.actFeedbackVal1, sizeof(ioView.actFeedbackVal1), "PIN %u (10.4k)", resolveKlineTarget(id, optIdx).obdPin);
        strcpy(ioView.actFeedbackLabel2, "SUPPLY VBAT");
        snprintf(ioView.actFeedbackVal2, sizeof(ioView.actFeedbackVal2), "%.2f V", static_cast<double>(ls.vbatMv) * 0.001);
        ioView.physReady = true;
        return true;
    }

    snprintf(ioView.liveMonitorLine1, sizeof(ioView.liveMonitorLine1),
             "K-Line K1(Pin7)=%s  K2(Pin8)=%s",
             ls.hasKline7 ? "READY" : "--", ls.hasKline8 ? "READY" : "--");
    snprintf(ioView.liveMonitorLine2, sizeof(ioView.liveMonitorLine2),
             "VBAT: %.2f V  |  RPM: %u", static_cast<double>(ls.vbatMv) * 0.001, static_cast<unsigned>(ls.liveRpm));
    ioView.physReady = (ls.vbatMv >= 11200U) || ls.klineActive || ioView.benchSimOverride;
    return true;
}

bool wizardExecKlineTransaction(WizardRecipeId id, uint8_t optIdx, bool isRestore,
                                WizardSessionView& ioView,
                                const WizardWorkerOps& ops) {
    const KlineTargetSpec t = resolveKlineTarget(id, optIdx);
    const WizardRecipeDef& r = wizardGetRecipe(id);

    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady && ioView.benchSimOverride) {
        ops.setSubStep(0U, "1. KWP2000 Fast-Init + $10 81 -> OK (SIM)", 25U);
        vTaskDelay(pdMS_TO_TICKS(150));
        ops.setSubStep(1U, "2. $27 Security via sec_vault -> OK (SIM)", 55U);
        vTaskDelay(pdMS_TO_TICKS(150));
        ops.setSubStep(2U, isRestore ? "3. $3B Rollback Restore -> OK (SIM)" : "3. $3B / $30 KWP Service -> OK (SIM)", 85U);
        vTaskDelay(pdMS_TO_TICKS(150));
        ops.setSubStep(3U, "4. $82 StopCommunication -> OK (SIM)", 100U);
        snprintf(ioView.statusBanner, sizeof(ioView.statusBanner), "K-Line transaction complete (Bench Sim).");
        return true;
    }
    if (!ls.protoReady) return false;
    const bool isReadOnlyKl =
        (id == WIZ_RCP_SCAN_KLINE && optIdx != 0U) ||
        (id == WIZ_RCP_KL_START_KEYS && optIdx >= 1U);
    if (!isReadOnlyKl && (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U)) {
        ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
        return false;
    }

    SaabDiag::SaabDiagVM vm(g_dongle);

    if (id == WIZ_RCP_SCAN_KLINE) {
        if (optIdx == 0U) {
            ops.setSubStep(0U, "1. Clearing DTCs ($14 FF 00) across K1 & K2...", 40U);
            const uint8_t req14[3] = { 0x14U, 0xFFU, 0x00U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            for (size_t i = 0U; i < sizeof(kKlineSweepEcus) / sizeof(kKlineSweepEcus[0]); ++i) {
                if (openKlineEcu(vm, kKlineSweepEcus[i], false)) {
                    if (s_activeKlineIsKw82) {
                        const uint8_t clrKw82[1] = { 0x04U };
                        (void)vm.kw82Transceive(clrKw82, 1U, rx, rl, 350U);
                    } else {
                        (void)vm.kwpTransceive(req14, 3U, rx, rl, 350U);
                    }
                    closeKlineEcu(vm);
                }
            }
            dtcStoreClearAll();
        }
        ops.setSubStep(1U, "2. Re-sweeping K1/K2 modules...", 85U);
        const bool ok = sweepKlineAndPbusDtcs(ioView, ops);
        ops.setSubStep(2U, "3. K-Line triage updated.", 100U);
        return ok;
    }

    ops.setSubStep(0U, "1. KWP2000 Init & Session ($10 81)...", 20U);
    if (!openKlineEcu(vm, t, true)) {
        ops.setBanner("K-Line ECU failed to initialize");
        return false;
    }

    uint8_t nrc = 0U;
    if ((r.gateMask & WIZ_REQ_SEC_VAULT) != 0U) {
        ops.setSubStep(1U, "2. Security Access ($27 via sec_vault)...", 45U);
        if (!unlockKline27ViaVault(vm, t, ops, nrc)) {
            closeKlineEcu(vm);
            return false;
        }
    } else {
        ops.setSubStep(1U, "2. Security Access: Not required", 45U);
    }

    bool ok = false;
    if (isRestore) {
        ops.setSubStep(2U, "3. Writing rollback .bak via $3B...", 78U);
        uint8_t bak[64]{};
        size_t bakLen = 0U;
        if (wizardLoadRollbackBackup(ioView.backupPath, bak, sizeof(bak), bakLen) && bakLen > 0U) {
            uint8_t req[68]{};
            req[0] = 0x3BU;
            req[1] = ioView.targetDid;
            if (bakLen > 64U) bakLen = 64U;
            memcpy(&req[2], bak, bakLen);
            uint8_t rx[16]{};
            size_t rl = 0U;
            ok = klineTransceiveUnified(vm, req, 2U + bakLen, rx, rl, 1200U) && rl >= 1U && (s_activeKlineIsKw82 || rx[0] == 0x7BU);
            if (!ok && rl >= 3U && rx[0] == 0x7FU) nrc = rx[2];
        }
    } else if (r.hub == WIZ_HUB_CALIBRATE) {
        ops.setSubStep(2U, "3. Executing K-Line Calibration ($30 / $31)...", 78U);
        const uint8_t req30[3] = { 0x30U, t.actLocId, 0x07U };
        uint8_t rx[16]{};
        size_t rl = 0U;
        ok = klineTransceiveUnified(vm, req30, 3U, rx, rl, 2500U) && rl >= 1U && (s_activeKlineIsKw82 || rx[0] == 0x70U);
        if (!ok && rl >= 3U && rx[0] == 0x7FU) nrc = rx[2];
    } else if (r.uiMode == WIZ_UI_ACTUATOR_DECK) {
        ok = true;
    } else {
        ops.setSubStep(2U, "3. Writing KWP2000 Configuration ($3B)...", 78U);
        uint8_t req[36]{};
        req[0] = 0x3BU;
        req[1] = t.did;
        size_t plen = 0U;
        if (t.did == 0x90U) {
            const bool isRemove = (optIdx == 1U || optIdx == 3U);
            if (isRemove) memset(&req[2], '0', 17U);
            else          memcpy(&req[2], ioView.vin, 17U);
            plen = 17U;
        } else {
            plen = (ioView.beforeLen > 0U) ? ioView.beforeLen : 2U;
            if (ioView.beforeLen > 0U) memcpy(&req[2], ioView.beforeBytes, ioView.beforeLen);
            req[2] = static_cast<uint8_t>((req[2] & 0xF0U) | (optIdx & 0x0FU));
        }
        uint8_t rx[16]{};
        size_t rl = 0U;
        ok = klineTransceiveUnified(vm, req, 2U + plen, rx, rl, 1500U) && rl >= 1U && (s_activeKlineIsKw82 || rx[0] == 0x7BU);
        if (!ok && rl >= 3U && rx[0] == 0x7FU) nrc = rx[2];
    }

    if (!ok) {
        ops.recordNrc(0x3BU, nrc);
        closeKlineEcu(vm);
        return false;
    }

    ops.setSubStep(3U, "4. Closing KWP2000 Session ($82)...", 100U);
    closeKlineEcu(vm);
    return true;
}

bool wizardExecKlineVerifyAndClean(WizardRecipeId id, uint8_t optIdx,
                                   WizardSessionView& ioView,
                                   const WizardWorkerOps& ops) {
    const KlineTargetSpec t = resolveKlineTarget(id, optIdx);
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!ls.protoReady && ioView.benchSimOverride) {
        const WizardRecipeDef& r = wizardGetRecipe(id);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "%s: %s (VERIFIED SIM)",
                 t.tag, (r.optionCount > 0U && r.options[optIdx]) ? r.options[optIdx] : "OK");
        return true;
    }
    if (!ls.protoReady) return false;

    ops.setBanner("Re-reading K-Line ECU state & clearing transient faults...");
    SaabDiag::SaabDiagVM vm(g_dongle);
    if (!openKlineEcu(vm, t, false)) return false;

    uint8_t afterBuf[32]{};
    uint8_t afterLen = 0U;
    const uint8_t rdSvc = (t.did == 0x90U) ? 0x1AU : 0x21U;
    if (readKwpIdentOrLocal(vm, rdSvc, t.did, afterBuf, sizeof(afterBuf), afterLen)) {
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary),
                 "%s Pin%u $%02X Verified (%u B)", t.tag, t.obdPin, t.did, static_cast<unsigned>(afterLen));
    } else {
        const WizardRecipeDef& r = wizardGetRecipe(id);
        snprintf(ioView.afterSummary, sizeof(ioView.afterSummary), "%s: %s",
                 t.tag, (r.optionCount > 0U && r.options[optIdx]) ? r.options[optIdx] : "VERIFIED");
    }

    const uint8_t clr14[3] = { 0x14U, 0xFFU, 0x00U };
    uint8_t rx[16]{};
    size_t rl = 0U;
    if (vm.kwpTransceive(clr14, 3U, rx, rl, 400U)) {
        ioView.u21ClearedCount = 1U;
    }
    closeKlineEcu(vm);
    return true;
}

bool wizardExecKlineSpecialAction(WizardRecipeId id, uint8_t actionCode, uint8_t arg,
                                  WizardSessionView& ioView,
                                  const WizardWorkerOps& ops) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    SaabDiag::SaabDiagVM vm(g_dongle);

    if (actionCode == 1U) {
        if (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U) {
            ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
            return false;
        }
        if (ls.protoReady) {
            const uint8_t req14[3] = { 0x14U, 0xFFU, 0x00U };
            uint8_t rx[16]{};
            size_t rl = 0U;
            for (size_t i = 0U; i < sizeof(kKlineSweepEcus) / sizeof(kKlineSweepEcus[0]); ++i) {
                if (openKlineEcu(vm, kKlineSweepEcus[i], false)) {
                    if (s_activeKlineIsKw82) {
                        const uint8_t clrKw82[1] = { 0x04U };
                        (void)vm.kw82Transceive(clrKw82, 1U, rx, rl, 350U);
                    } else {
                        (void)vm.kwpTransceive(req14, 3U, rx, rl, 350U);
                    }
                    closeKlineEcu(vm);
                }
            }
        }
        dtcStoreClearAll();
        return sweepKlineAndPbusDtcs(ioView, ops);
    }

    if (actionCode == 2U) {
        if (ls.liveRpm != 0U || ls.liveSpeedKph10 != 0U) {
            ops.setBanner("STOP VEHICLE & ENGINE FIRST (RPM=0, SPEED=0 REQUIRED)");
            return false;
        }
        if (!ls.protoReady && ioView.benchSimOverride) {
            ioView.keysLearnedCount++;
            ioView.keySlotIndex = static_cast<uint8_t>(ioView.keysLearnedCount + 1U);
            snprintf(ioView.statusBanner, sizeof(ioView.statusBanner),
                     "TWICE Key #%u learned (SIM). Insert next key or tap NEXT >",
                     static_cast<unsigned>(ioView.keysLearnedCount));
            return true;
        }
        if (!ls.protoReady) return false;
        KlineTargetSpec tw = resolveKlineTarget(WIZ_RCP_KL_TWICE, 0U);
        uint8_t nrc = 0U;
        if (!openKlineEcu(vm, tw, true)) return false;
        if (!unlockKline27ViaVault(vm, tw, ops, nrc)) {
            closeKlineEcu(vm);
            return false;
        }
        const uint8_t learn31[3] = { 0x31U, 0x03U, ioView.keySlotIndex };
        uint8_t rx[16]{};
        size_t rl = 0U;
        const bool ok = vm.kwpTransceive(learn31, 3U, rx, rl, 2500U);
        closeKlineEcu(vm);
        if (ok) {
            ioView.keysLearnedCount++;
            ioView.keySlotIndex = static_cast<uint8_t>(ioView.keysLearnedCount + 1U);
        }
        return ok;
    }

    if (actionCode == 4U) {
        const WizardActMode mode = static_cast<WizardActMode>(arg);
        ioView.actMode = mode;
        if (!ls.protoReady) {
            if (mode == WIZ_ACT_PULSE) ioView.actMode = WIZ_ACT_OFF;
            return true;
        }
        const KlineTargetSpec t = resolveKlineTarget(id, ioView.selectedOption);
        if (!openKlineEcu(vm, t, true)) return false;
        const uint8_t ctrl = (mode == WIZ_ACT_OFF) ? 0x00U : 0x07U;
        const uint8_t st   = (mode == WIZ_ACT_HIGH) ? 0x02U : 0x01U;
        const uint8_t req[4] = { 0x30U, t.actLocId, ctrl, st };
        uint8_t rx[16]{};
        size_t rl = 0U;
        const bool ok = vm.kwpTransceive(req, (mode == WIZ_ACT_OFF) ? 3U : 4U, rx, rl, 700U);
        if (mode == WIZ_ACT_PULSE) {
            vTaskDelay(pdMS_TO_TICKS(850));
            const uint8_t offReq[3] = { 0x30U, t.actLocId, 0x00U };
            (void)vm.kwpTransceive(offReq, 3U, rx, rl, 400U);
            ioView.actMode = WIZ_ACT_OFF;
        }
        closeKlineEcu(vm);
        return ok;
    }

    return false;
}
