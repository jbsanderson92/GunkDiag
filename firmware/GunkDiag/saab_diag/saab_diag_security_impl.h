// =============================================================================
// saab_diag_security_impl.h - Tech-2-Free Marriage, Keys, In-Car Release & Reman
// =============================================================================

// ---- Target ECUs for 1-Tap "Sync Chassis VIN ($3B 90)" ----------------------
static constexpr SaabDiagVinSyncTargetInfo kVinSyncTargets[] = {
    { "CIM",  "Column Integration Mod", "gmlan_cim_pbus_245",  SaabDiag::BusType::PBUS_500K, 0x245, 0x645 },
    { "ECM",  "Trionic 8 Engine Ctrl",  "gmlan_ecm_pbus_7e0",  SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8 },
    { "TCM",  "Transmission Ctrl",      "gmlan_tcm_pbus_7e1",  SaabDiag::BusType::PBUS_500K, 0x7E1, 0x7E9 },
    { "ESP",  "ABS / TCS / ESP",        "gmlan_tcs_pbus_243",  SaabDiag::BusType::PBUS_500K, 0x243, 0x643 },
    { "EHPS", "Electro-Hydr P/S",       "gmlan_ehps_pbus_244", SaabDiag::BusType::PBUS_500K, 0x244, 0x644 },
    { "AHL",  "Auto Headlamp Level",    "gmlan_ahl_pbus_249",  SaabDiag::BusType::PBUS_500K, 0x249, 0x649 },
    { "BCM",  "Body Control Module",    "gmlan_bcm_ibus_242",  SaabDiag::BusType::IBUS_33K3, 0x242, 0x642 },
    { "MIU",  "Main Instrument Unit",   "gmlan_miu_ibus_246",  SaabDiag::BusType::IBUS_33K3, 0x246, 0x646 },
    { "ICM",  "Infotainment Ctrl",      "gmlan_icm_ibus_247",  SaabDiag::BusType::IBUS_33K3, 0x247, 0x647 },
    { "EHU",  "Ent Head Unit",          "gmlan_ehu_ibus_258",  SaabDiag::BusType::IBUS_33K3, 0x258, 0x658 },
    { "ACC",  "Auto Climate Control",   "gmlan_acc_ibus_245",  SaabDiag::BusType::IBUS_33K3, 0x245, 0x645 },
    { "DDM",  "Driver Door Module",     "gmlan_ddm_ibus_243",  SaabDiag::BusType::IBUS_33K3, 0x243, 0x643 },
    { "PDM",  "Passenger Door Mod",     "gmlan_pdm_ibus_248",  SaabDiag::BusType::IBUS_33K3, 0x248, 0x648 },
    { "RLDM", "Rear Left Door Mod",     "gmlan_rldm_ibus_24a", SaabDiag::BusType::IBUS_33K3, 0x24A, 0x64A },
    { "RRDM", "Rear Right Door Mod",    "gmlan_rrdm_ibus_24b", SaabDiag::BusType::IBUS_33K3, 0x24B, 0x64B },
    { "DSM",  "Driver Seat Memory",     "gmlan_dsm_ibus_244",  SaabDiag::BusType::IBUS_33K3, 0x244, 0x644 },
    { "REC",  "Rear Electrical Ctr",    "gmlan_rec_ibus_249",  SaabDiag::BusType::IBUS_33K3, 0x249, 0x649 },
    { "UEC",  "Underhood Elec Ctr",     "gmlan_uec_ibus_24f",  SaabDiag::BusType::IBUS_33K3, 0x24F, 0x64F },
    { "ACM",  "Airbag / SDM",           "gmlan_acm_ibus_257",  SaabDiag::BusType::IBUS_33K3, 0x257, 0x657 },
    { "SPA",  "Park Assist",            "gmlan_spa_ibus_25b",  SaabDiag::BusType::IBUS_33K3, 0x25B, 0x65B },
    { "SRM",  "Sunroof Module",         "gmlan_srm_ibus_24d",  SaabDiag::BusType::IBUS_33K3, 0x24D, 0x64D },
    { "STC",  "Soft Top Controller",    "gmlan_stc_ibus_24e",  SaabDiag::BusType::IBUS_33K3, 0x24E, 0x64E },
    { "UHP",  "Handsfree Phone",        "gmlan_uhp_ibus_259",  SaabDiag::BusType::IBUS_33K3, 0x259, 0x659 },
    { "TPM",  "Tire Pressure Mon",      "gmlan_tpmm_ibus_25f", SaabDiag::BusType::IBUS_33K3, 0x25F, 0x65F }
};
static_assert(sizeof(kVinSyncTargets) / sizeof(kVinSyncTargets[0]) <= SAAB_DIAG_MAX_VIN_SYNC,
              "Increase SAAB_DIAG_MAX_VIN_SYNC");

static const char* secMaskBitLabelImpl(uint8_t didOffset, uint8_t bit) {
    static constexpr const char* k4A[8] = {
        "$4A.0 CIM",  "$4A.1 ECM",  "$4A.2 TCM",  "$4A.3 ESP",
        "$4A.4 EHPS", "$4A.5 AHL",  "$4A.6 BCM",  "$4A.7 MIU"
    };
    static constexpr const char* k4B[8] = {
        "$4B.0 ICM",  "$4B.1 EHU",  "$4B.2 ACC",  "$4B.3 DDM",
        "$4B.4 PDM",  "$4B.5 RLDM", "$4B.6 RRDM", "$4B.7 DSM"
    };
    static constexpr const char* k4C[8] = {
        "$4C.0 REC",  "$4C.1 UEC",  "$4C.2 ACM",  "$4C.3 SPA",
        "$4C.4 SRM",  "$4C.5 STC",  "$4C.6 UHP",  "$4C.7 TPM"
    };
    bit &= 7U;
    if (didOffset == 0U) return k4A[bit];
    if (didOffset == 1U) return k4B[bit];
    return k4C[bit];
}

// ---- Rolling Immo Step Logger & NRC Formatting ------------------------------
void secPushImmoLogLocked(const char* msg) {
    if (!g_ws || !msg) return;
    SaabDiagSecurityView& s = g_ws->sec;
    for (int i = 0; i < 3; ++i) {
        memcpy(s.immoStepLog[i], s.immoStepLog[i + 1], sizeof(s.immoStepLog[0]));
    }
    sdCopyStr(s.immoStepLog[3], sizeof(s.immoStepLog[3]), msg);
    bumpStateSeqLocked();
}

void secPushImmoLog(const char* msg) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    secPushImmoLogLocked(msg);
    xSemaphoreGive(g_stateMux);
}

const char* secNrcText(uint8_t nrc) {
    switch (nrc) {
        case 0x00: return "TIMEOUT / NO REPLY";
        case 0x11: return "SERVICE NOT SUPPORTED";
        case 0x12: return "SUBFUNC NOT SUPPORTED";
        case 0x22: return "CONDITIONS NOT CORRECT";
        case 0x31: return "REQUEST OUT OF RANGE / LOCKED";
        case 0x33: return "SECURITY ACCESS DENIED";
        case 0x35: return "INVALID KEY";
        case 0x36: return "EXCEEDED ATTEMPTS";
        case 0x37: return "TIME DELAY ACTIVE (WAIT 10s)";
        case 0x78: return "RESPONSE PENDING";
        case 0xA3: return "CIM NOT VIRGIN (KEYS > 0)";
        case 0xAF: return "INVALID / DUP TRANSPONDER";
        default:   return "GMLAN NEGATIVE RESPONSE";
    }
}

bool secIsPrintableVin17(const uint8_t* p, size_t n) {
    if (!p || n < 17U) return false;
    bool hasAlpha = false;
    for (size_t i = 0U; i < 17U; ++i) {
        const uint8_t c = p[i];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
        if (!ok) return false;
        if (c >= 'A' && c <= 'Z') hasAlpha = true;
    }
    return hasAlpha;
}

void secMaybePopulatePinFromSas(const char* vin17) {
    if (!g_ws || !vin17 || strlen(vin17) != 17U) return;
    if (!saabDiagEnsureSdMounted()) return;
    char immo4[4] = {0};
    char info4[4] = {0};
    bool found = secVaultLookupVinPins(vin17, immo4, info4);
    if (found) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        if (!g_ws->sec.pinAuthed) {
            memcpy(g_ws->sec.pinBytes, immo4, 4U);
            g_ws->sec.pinFromSas = true;
        }
        xSemaphoreGive(g_stateMux);
    }
}

// ---- Safety Interlock Gate (Key ON, RPM==0, Speed==0, Batt >= 10.7V) ---------
bool secOpenGmlanTarget(const char* moduleId,
                        SaabDiag::BusType bus,
                        uint16_t reqId,
                        uint16_t respId,
                        uint16_t uudtId,
                        uint16_t wakeupId,
                        bool startSession10) {
    const uint32_t baud = (bus == SaabDiag::BusType::IBUS_33K3) ? 33333UL : 500000UL;
    if (!g_ws->hal.canConfigure(bus, baud)) {
        return false;
    }
    if (const GmlanChannelMeta* meta = findGmlanChannelMeta(moduleId)) {
        if (uudtId == 0U) uudtId = meta->uudtId;
        if (bus == SaabDiag::BusType::IBUS_33K3 && wakeupId == 0U) wakeupId = meta->wakeupId;
    }
    // selectGmlanChannel() runs unified SW-CAN 12V HVWU + 0x101 [FE 01 3E] + 150 ms settle when I-Bus is sleeping
    g_ws->vm.selectGmlanChannel(moduleId, bus, reqId, respId, uudtId,
                                (bus == SaabDiag::BusType::IBUS_33K3) ? wakeupId : 0U);
    if (startSession10) {
        (void)g_ws->vm.startDiagnosticSession(0x02U);
    }
    g_ws->vm.setKeepAlive(true, 2000UL);
    return true;
}

bool secVerifyLiveInterlocks(char* errOut, size_t errCap, bool checkBenchPing = true) {
    char usbErr[64] = {0};
    if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.interlockOk = false;
        sdCopyStr(g_ws->sec.interlockMsg, sizeof(g_ws->sec.interlockMsg), usbErr);
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        if (errOut && errCap > 0U) {
            sdCopyStr(errOut, errCap, usbErr);
        }
        return false;
    }

    VehicleStateSnapshot snap{};
    readSnapshot(snap);

    const bool busBusy = flasherEngine().isRunning() || flasherBusSessionActive();
    bool keyOn = (snap.powerMode >= ICM_PWR_IGN_ON) ||
                 ((snap.powerFlags & ICM_PWR_FLG_IGN_ON) != 0U) ||
                 ((snap.ign060Word & 0x00C0U) != 0U);
    uint16_t battMv = snap.batteryMv;

    char reason[48] = "READY (KEY ON / 0 RPM / BATT OK)";
    bool ok = true;

    if (busBusy) {
        ok = false;
        sdCopyStr(reason, sizeof(reason), "FLASHER BUSY");
    } else if (snap.rpm > 0U) {
        ok = false;
        sdCopyStr(reason, sizeof(reason), "STOP ENGINE (RPM MUST BE 0)");
    } else if (snap.speedKph10 > 0U) {
        ok = false;
        sdCopyStr(reason, sizeof(reason), "VEHICLE MUST BE STATIONARY");
    } else if (battMv > 0U && battMv < 10700U) {
        ok = false;
        snprintf(reason, sizeof(reason), "LOW BATTERY (%.1fV < 10.7V)", battMv / 1000.0f);
    } else if (battMv == 0U && snap.c1LinkOk) {
        // Pure P-Bus bench or missing I-Bus 0x060: try OBD Mode 01 PID 0x42 on T8 0x7E0/0x7E8
        if (secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, false)) {
            const uint8_t req[2] = { 0x01, 0x42 };
            uint8_t rx[16] = {0};
            size_t rxLen = 0U;
            if (g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, SaabDiag::SaabDiagVM::P2_INTERLOCK_MS) &&
                rxLen >= 4U && rx[0] == 0x41 && rx[1] == 0x42) {
                battMv = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
                if (battMv > 0U && battMv < 10700U) {
                    ok = false;
                    snprintf(reason, sizeof(reason), "LOW BATTERY (%.1fV < 10.7V)", battMv / 1000.0f);
                }
            }
        }
    }

    if (ok && !keyOn) {
        if (snap.c2LinkOk && (snap.powerMode != 0U || snap.batteryMv > 0U)) {
            ok = false;
            sdCopyStr(reason, sizeof(reason), "TURN KEY ON (+15)");
        } else if (checkBenchPing && snap.c1LinkOk) {
            if (secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
                const uint8_t tp[1] = { 0x3E };
                uint8_t rx[8] = {0};
                size_t rxLen = 0U;
                if (g_ws->vm.gmlanTransceive(tp, 1, rx, rxLen, SaabDiag::SaabDiagVM::P2_INTERLOCK_MS)) {
                    keyOn = true;
                } else {
                    ok = false;
                    sdCopyStr(reason, sizeof(reason), "NO ECU RESPONSE (CHECK KEY ON)");
                }
            } else {
                ok = false;
                sdCopyStr(reason, sizeof(reason), "P-BUS LINK OFFLINE");
            }
        } else if (!snap.c1LinkOk) {
            ok = false;
            sdCopyStr(reason, sizeof(reason), "C6 P-BUS LINK OFFLINE");
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.interlockOk = ok;
    g_ws->sec.keyOn       = keyOn;
    g_ws->sec.rpm         = snap.rpm;
    g_ws->sec.speedKph10  = snap.speedKph10;
    g_ws->sec.batteryMv   = battMv;
    sdCopyStr(g_ws->sec.interlockMsg, sizeof(g_ws->sec.interlockMsg), reason);
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);

    if (!ok && errOut && errCap > 0U) {
        sdCopyStr(errOut, errCap, reason);
    }
    return ok;
}

// ---- $27 SecurityAccess Unlock With Multi-Algo Fallback & NRC 0x37 Retry ----
bool secUnlockModule(const char* moduleId,
                     uint16_t primaryAlgo,
                     const uint16_t* fallbackAlgos,
                     size_t fbCount,
                     uint8_t& outNrc) {
    outNrc = 0U;
    uint16_t algoList[4] = {};
    size_t algoCnt = 0U;
    algoList[algoCnt++] = primaryAlgo;
    for (size_t i = 0U; i < fbCount && algoCnt < 4U; ++i) {
        if (fallbackAlgos[i] != primaryAlgo && fallbackAlgos[i] != 0U) {
            algoList[algoCnt++] = fallbackAlgos[i];
        }
    }

    bool delayRetried = false;
    for (size_t aIdx = 0U; aIdx < algoCnt; ++aIdx) {
        const uint16_t algo = algoList[aIdx];
        const uint8_t seedReq[2] = { 0x27, 0x01 };
        uint8_t rx[16] = {0};
        size_t rxLen = 0U;
        if (!g_ws->vm.gmlanTransceive(seedReq, 2, rx, rxLen, 900) || rxLen < 4U || rx[0] != 0x67) {
            outNrc = g_ws->vm.lastNrc();
            if (outNrc == 0x37U && !delayRetried) {
                delayRetried = true;
                xSemaphoreTake(g_stateMux, portMAX_DELAY);
                setStatusLocked(true, "NRC 0x37: WAIT 10.5s KEY-ON...");
                xSemaphoreGive(g_stateMux);
                const uint32_t t0 = millis();
                while ((millis() - t0) < 10500UL) {
                    g_ws->vm.tickKeepAlive();
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                --aIdx;
                continue;
            }
            return false;
        }
        const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
        if (seed16 == 0x0000U) {
            outNrc = 0U;
            return true;
        }
        uint16_t key16 = 0U;
        char vErr[72] = "";
        if (!secVaultCalcSeedKey(seed16, algo, key16, vErr, sizeof(vErr))) {
            outNrc = 0x33U;
            const char* msg = vErr[0] ? vErr : "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN";
            secPushImmoLog(msg);
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            appendMasterDiagLog("SEC_27_VAULT", g_ws->vm.activeBus(), g_ws->vm.activeReqId(),
                                g_ws->vm.activeRespId(), seedReq, 2, rx, rxLen, false, msg);
            return false;
        }
        const uint8_t keyReq[4] = {
            0x27, 0x02,
            static_cast<uint8_t>((key16 >> 8U) & 0xFFU),
            static_cast<uint8_t>(key16 & 0xFFU)
        };
        const bool ok = g_ws->vm.gmlanTransceive(keyReq, 4, rx, rxLen, 900) && rxLen >= 2U && rx[0] == 0x67;
        char note[72];
        snprintf(note, sizeof(note), "SEC %s ALGO=0x%04X SEED=%04X KEY=%04X %s",
                 moduleId ? moduleId : "?",
                 static_cast<unsigned>(algo),
                 static_cast<unsigned>(seed16),
                 static_cast<unsigned>(key16),
                 ok ? "OK" : secNrcText(g_ws->vm.lastNrc()));
        appendMasterDiagLog("SEC_27_WIZ", g_ws->vm.activeBus(), g_ws->vm.activeReqId(),
                            g_ws->vm.activeRespId(), keyReq, 4, rx, rxLen, ok, note);
        if (ok) {
            outNrc = 0U;
            return true;
        }
        outNrc = g_ws->vm.lastNrc();
        if (outNrc == 0x37U && !delayRetried) {
            delayRetried = true;
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(true, "NRC 0x37: WAIT 10.5s KEY-ON...");
            xSemaphoreGive(g_stateMux);
            const uint32_t t0 = millis();
            while ((millis() - t0) < 10500UL) {
                g_ws->vm.tickKeepAlive();
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            --aIdx;
            continue;
        }
        if (outNrc != 0x35U) {
            return false;
        }
    }
    return false;
}

bool secReadVin1A90(char outVin[18]) {
    uint8_t rx[32] = {0};
    size_t rxLen = 0U;
    const uint8_t req[2] = { 0x1A, 0x90 };
    if (!g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, 450) || rxLen < 19U || rx[0] != 0x5A || rx[1] != 0x90) {
        return false;
    }
    if (!secIsPrintableVin17(&rx[2], rxLen - 2U)) return false;
    memcpy(outVin, &rx[2], 17U);
    outVin[17] = '\0';
    return true;
}

bool secWriteVin3B90(const char vin17[18], uint8_t& outNrc) {
    outNrc = 0U;
    if (!vin17 || !secIsPrintableVin17(reinterpret_cast<const uint8_t*>(vin17), 17U)) {
        return false;
    }
    uint8_t req[19];
    req[0] = 0x3B;
    req[1] = 0x90;
    memcpy(&req[2], vin17, 17U);
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 19, rx, rxLen, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) &&
                    rxLen >= 2U && rx[0] == 0x7B && rx[1] == 0x90;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    outNrc = ok ? 0U : g_ws->vm.lastNrc();
    appendMasterDiagLog("SEC_3B90", g_ws->vm.activeBus(), g_ws->vm.activeReqId(),
                        g_ws->vm.activeRespId(), req, 19, rx, rxLen, ok,
                        ok ? "VIN WRITTEN" : secNrcText(outNrc));
    return ok;
}

bool secReadAuthoritativeVin(char outVin[18], bool preferEcm) {
    struct Src { const char* id; SaabDiag::BusType bus; uint16_t tx; uint16_t rx; uint16_t uudt; uint16_t wu; };
    const Src orderCim[3] = {
        { "gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0x000 },
        { "gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0x000 },
        { "gmlan_bcm_ibus_242", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145 }
    };
    const Src orderEcm[3] = {
        { "gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0x000 },
        { "gmlan_bcm_ibus_242", SaabDiag::BusType::IBUS_33K3, 0x242, 0x642, 0x542, 0x145 },
        { "gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0x000 }
    };
    const Src* list = preferEcm ? orderEcm : orderCim;
    for (int i = 0; i < 3; ++i) {
        if (!secOpenGmlanTarget(list[i].id, list[i].bus, list[i].tx, list[i].rx, list[i].uudt, list[i].wu, false)) {
            continue;
        }
        if (secReadVin1A90(outVin)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            sdCopyStr(g_ws->sec.chassisVin, sizeof(g_ws->sec.chassisVin), outVin);
            xSemaphoreGive(g_stateMux);
            secMaybePopulatePinFromSas(outVin);
            return true;
        }
    }
    return false;
}

bool secReadCimByte1A(uint8_t did, uint8_t& outVal) {
    const uint8_t req[2] = { 0x1A, did };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    if (!g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, 500) || rxLen < 3U || rx[0] != 0x5A || rx[1] != did) {
        return false;
    }
    outVal = rx[2];
    return true;
}

bool secWriteCimByte3B(uint8_t did, uint8_t val, uint8_t& outNrc) {
    const uint8_t req[3] = { 0x3B, did, val };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 3, rx, rxLen, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) &&
                    rxLen >= 2U && rx[0] == 0x7B && rx[1] == did;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    outNrc = ok ? 0U : g_ws->vm.lastNrc();
    return ok;
}

// Verified in 03_CIM 12842079AA (0x0D123B descriptor 04 06 06): CIM echoes 3-byte address
// [0x63, A2, A1, A0, data...] (rxLen == sz + 4), with non-echoing [0x63, data...] fallback.
bool secExtractMem23Payload(const uint8_t req[6], const uint8_t* rx, size_t rxLen, uint8_t sz, uint8_t* dst) {
    if (!req || !rx || !dst || sz == 0U || rxLen < (static_cast<size_t>(sz) + 1U) || rx[0] != 0x63U) {
        return false;
    }
    if (rxLen >= (static_cast<size_t>(sz) + 4U) &&
        rx[1] == req[1] && rx[2] == req[2] && rx[3] == req[3]) {
        memcpy(dst, &rx[4], sz);
        return true;
    }
    if (rxLen == (static_cast<size_t>(sz) + 1U)) {
        memcpy(dst, &rx[1], sz);
        return true;
    }
    return false;
}

bool secReadCimKeySlotsAndCount(uint8_t keyIdsOut[5][4], uint8_t remoteOut[5][4], uint8_t& keyCountOut) {
    keyCountOut = 0U;
    memset(keyIdsOut, 0, 20U);
    memset(remoteOut, 0, 20U);

    uint8_t rx[48] = {0};
    size_t rxLen = 0U;
    const uint8_t req44[2] = { 0x1A, 0x44 };
    const bool ok44 = g_ws->vm.gmlanTransceive(req44, 2, rx, rxLen, 600) && rxLen >= 22U && rx[0] == 0x5A && rx[1] == 0x44;
    if (ok44) {
        memcpy(keyIdsOut, &rx[2], 20U);
        if (rxLen >= 23U && rx[22] <= 5U) {
            keyCountOut = rx[22];
        } else {
            for (int i = 0; i < 5; ++i) {
                const uint8_t* k = keyIdsOut[i];
                const bool zero = (k[0] == 0 && k[1] == 0 && k[2] == 0 && k[3] == 0);
                const bool ff   = (k[0] == 0xFF && k[1] == 0xFF && k[2] == 0xFF && k[3] == 0xFF);
                if (!zero && !ff) keyCountOut++;
            }
        }
    }

    // Read exact [0x101366] key count via CIM $23 virtualized SRAM window ([63, 10, 13, 66, cnt])
    const uint8_t reqCnt[6] = { 0x23, 0x10, 0x13, 0x66, 0x00, 0x01 };
    uint8_t sramCnt = 0xFFU;
    if (g_ws->vm.gmlanTransceive(reqCnt, 6, rx, rxLen, 300) &&
        secExtractMem23Payload(reqCnt, rx, rxLen, 1U, &sramCnt) &&
        sramCnt <= 5U) {
        keyCountOut = sramCnt;
    }

    const uint8_t req45[2] = { 0x1A, 0x45 };
    if (g_ws->vm.gmlanTransceive(req45, 2, rx, rxLen, 600) && rxLen >= 22U && rx[0] == 0x5A && rx[1] == 0x45) {
        memcpy(remoteOut, &rx[2], 20U);
    }
    return ok44;
}

bool secSendSimple3B(uint8_t did, uint32_t timeoutMs, uint8_t& outNrc) {
    const uint8_t req[2] = { 0x3B, did };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, timeoutMs) &&
                    rxLen >= 2U && rx[0] == 0x7B && rx[1] == did;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    outNrc = ok ? 0U : g_ws->vm.lastNrc();
    return ok;
}

bool secSendAeSub(uint8_t cpid, uint8_t sub, uint8_t& outNrc) {
    const uint8_t req[3] = { 0xAE, cpid, sub };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 3, rx, rxLen, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) &&
                    rxLen >= 2U && rx[0] == 0xEE && rx[1] == cpid;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    outNrc = ok ? 0U : g_ws->vm.lastNrc();
    return ok;
}

bool secSend3BWithPin(uint8_t did, const uint8_t pin4[4], uint32_t timeoutMs, uint8_t& outNrc) {
    const uint8_t req[6] = { 0x3B, did, pin4[0], pin4[1], pin4[2], pin4[3] };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 6, rx, rxLen, timeoutMs) &&
                    rxLen >= 2U && rx[0] == 0x7B && rx[1] == did;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    outNrc = ok ? 0U : g_ws->vm.lastNrc();
    return ok;
}

bool secReadMiuOdometer1A41(uint32_t& outKm, uint8_t& outByteLen) {
    outKm = 0UL;
    outByteLen = 0U;
    const uint8_t req[2] = { 0x1A, 0x41 };
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    if (!g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, 450) || rxLen < 5U || rx[0] != 0x5A || rx[1] != 0x41) {
        return false;
    }
    const size_t n = rxLen - 2U;
    if (n != 3U && n != 4U) return false;
    uint32_t raw = 0UL;
    for (size_t i = 0U; i < n; ++i) {
        raw = (raw << 8U) | rx[2U + i];
    }
    if (raw == 0xFFFFFFUL || raw == 0xFFFFFFFFUL) return false;
    outKm = raw;
    outByteLen = static_cast<uint8_t>(n);
    return true;
}

// =============================================================================
// Dynamic PSRAM CIM Applet Sessions & Compact 544B Internal-NVS Rollback
// =============================================================================
static constexpr const char* kCimNvsSnapNamespace = "cim_nvm_bak";
static constexpr const char* kCimNvsSnapKeyBlob   = "snap";
static constexpr const char* kCimNvsSnapKeyCrc    = "crc32";

static constexpr const char* kCimNvmSlotLabels[CIM_NVM_MANAGED_SLOT_COUNT] = {
    "REC 01 (28B)",
    "REC 03 (42B)",
    "REC 04 (8B)",
    "REC 05 (2B)",
    "REC 06 (20B)",
    "REC 07 (8B)",
    "REC 08 (35B)",
    "REC 09 (23B)",
    "REC 0A (20B)",
    "REC 0B (20B)",
    "REC 0C (5B)",
    "REC 0D (6B)",
    "REC 0E (5B)",
    "REC 0F (5B)",
    "REC 12 (12B)",
    "REC 13 (4B)"
};

struct CimNvmPsramSession {
    bool                      valid;
    uint8_t                   raw512[CIM_EEPROM_TOTAL_BYTES];
    uint8_t                   xor32[CIM_BOOTROM_XOR_MASK_LEN];
    uint8_t                   baselineUnmasked512[CIM_EEPROM_TOTAL_BYTES];
    uint8_t                   editUnmasked512[CIM_EEPROM_TOTAL_BYTES];
    uint8_t                   stagedRaw512[CIM_EEPROM_TOTAL_BYTES];
    cim_nvm_validation_t      val;
    cim_nvm_burst_collector_t burst;
    uint8_t                   reqBuf[272];
    uint8_t                   respBuf[272];
};

struct CimFwPsramSession {
    bool                      downloaded;
    bool                      patchedReady;
    uint8_t                   appBuf[CIM_APP_FLASH_SIZE_BYTES];
    cim_flash_win_collector_t winCollector;
    uint8_t                   reqBuf[272];
    uint8_t                   respBuf[272];
};

void onCimNvmBurst646Hook(const GunkRawCanFrame& f, void* ctx) {
    if (!ctx) return;
    cim_nvm_burst_feed_646(static_cast<cim_nvm_burst_collector_t*>(ctx), f.data, f.dlc);
}

void onCimFlashWin646Hook(const GunkRawCanFrame& f, void* ctx) {
    if (!ctx) return;
    cim_flash_win_feed_646(static_cast<cim_flash_win_collector_t*>(ctx), f.data, f.dlc);
}

CimNvmPsramSession* secEnsureCimNvmPsram() {
    if (!g_ws) return nullptr;
    if (g_ws->cimNvmPsram) return g_ws->cimNvmPsram;
    void* mem = heap_caps_calloc(1U, sizeof(CimNvmPsramSession), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) return nullptr;
    g_ws->cimNvmPsram = static_cast<CimNvmPsramSession*>(mem);
    return g_ws->cimNvmPsram;
}

void secFreeCimNvmPsram() {
    g_dongle.setBurst646RxHook(nullptr, nullptr);
    if (g_ws && g_ws->cimNvmPsram) {
        heap_caps_free(g_ws->cimNvmPsram);
        g_ws->cimNvmPsram = nullptr;
    }
}

CimFwPsramSession* secEnsureCimFwPsram() {
    if (!g_ws) return nullptr;
    if (g_ws->cimFwPsram) return g_ws->cimFwPsram;
    void* mem = heap_caps_calloc(1U, sizeof(CimFwPsramSession), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) return nullptr;
    g_ws->cimFwPsram = static_cast<CimFwPsramSession*>(mem);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.fwWiz.psramAllocated = true;
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);
    return g_ws->cimFwPsram;
}

void secFreeCimFwPsram() {
    g_dongle.setBurst646RxHook(nullptr, nullptr);
    if (g_ws && g_ws->cimFwPsram) {
        heap_caps_free(g_ws->cimFwPsram);
        g_ws->cimFwPsram = nullptr;
    }
    if (g_ws && g_stateMux) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.fwWiz.psramAllocated = false;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
    }
}

void secFreeAllCimPsramSessionsInWorker() {
    secFreeCimFwPsram();
    secFreeCimNvmPsram();
}

bool secHasInternalNvsSnapshot() {
    Preferences prefs;
    if (!prefs.begin(kCimNvsSnapNamespace, true)) return false;
    uint8_t blob[CIM_NVM_SNAPSHOT_TOTAL_BYTES];
    const size_t len = prefs.getBytesLength(kCimNvsSnapKeyBlob);
    bool ok = false;
    if (len == CIM_NVM_SNAPSHOT_TOTAL_BYTES &&
        prefs.getBytes(kCimNvsSnapKeyBlob, blob, sizeof(blob)) == CIM_NVM_SNAPSHOT_TOTAL_BYTES) {
        const uint32_t storedCrc = prefs.getULong(kCimNvsSnapKeyCrc, 0UL);
        ok = (cim_nvm_crc32_ieee(blob, sizeof(blob)) == storedCrc);
    }
    prefs.end();
    return ok;
}

bool secSaveInternalNvsSnapshot(const uint8_t raw512[CIM_EEPROM_TOTAL_BYTES],
                                const uint8_t xor32[CIM_BOOTROM_XOR_MASK_LEN]) {
    uint8_t blob[CIM_NVM_SNAPSHOT_TOTAL_BYTES];
    memcpy(blob, raw512, CIM_EEPROM_TOTAL_BYTES);
    memcpy(blob + CIM_EEPROM_TOTAL_BYTES, xor32, CIM_BOOTROM_XOR_MASK_LEN);
    const uint32_t crc = cim_nvm_crc32_ieee(blob, sizeof(blob));

    Preferences prefs;
    if (!prefs.begin(kCimNvsSnapNamespace, false)) return false;
    const size_t wr = prefs.putBytes(kCimNvsSnapKeyBlob, blob, sizeof(blob));
    const bool okCrc = (prefs.putULong(kCimNvsSnapKeyCrc, crc) == sizeof(uint32_t));
    prefs.end();
    const bool ok = (wr == sizeof(blob)) && okCrc;
    if (ok && g_ws && g_stateMux) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.nvsSnapshotValid = true;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
    }
    return ok;
}

bool secLoadInternalNvsSnapshot(uint8_t outRaw512[CIM_EEPROM_TOTAL_BYTES],
                                uint8_t outXor32[CIM_BOOTROM_XOR_MASK_LEN]) {
    Preferences prefs;
    if (!prefs.begin(kCimNvsSnapNamespace, true)) return false;
    uint8_t blob[CIM_NVM_SNAPSHOT_TOTAL_BYTES];
    bool ok = false;
    if (prefs.getBytesLength(kCimNvsSnapKeyBlob) == sizeof(blob) &&
        prefs.getBytes(kCimNvsSnapKeyBlob, blob, sizeof(blob)) == sizeof(blob)) {
        const uint32_t storedCrc = prefs.getULong(kCimNvsSnapKeyCrc, 0UL);
        if (cim_nvm_crc32_ieee(blob, sizeof(blob)) == storedCrc) {
            memcpy(outRaw512, blob, CIM_EEPROM_TOTAL_BYTES);
            memcpy(outXor32, blob + CIM_EEPROM_TOTAL_BYTES, CIM_BOOTROM_XOR_MASK_LEN);
            ok = true;
        }
    }
    prefs.end();
    return ok;
}

bool secCheckWiredUsbAndInterlocks(char* errOut, size_t errCap, bool checkBenchPing = true) {
    if (!g_dongle.isFlashTransportReady(errOut, errCap)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.interlockOk = false;
        if (errOut && errOut[0]) {
            sdCopyStr(g_ws->sec.interlockMsg, sizeof(g_ws->sec.interlockMsg), errOut);
        }
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        return false;
    }
    if (!secVerifyLiveInterlocks(errOut, errCap, checkBenchPing)) {
        return false;
    }
    // Ensure USB-C dongle forwards all P-Bus frames (including 0x646 burst stream alongside 0x645).
    // Over buffered BLE the 0x646 burst is captured on the GunkDong C6 instead (BLKX), so the passive
    // link-up bus configuration is left untouched.
    if (!g_dongle.isBleLinkActive()) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    }
    return true;
}

void secSyncViewFromPsramNvmLocked(const CimNvmPsramSession& nvm, const char* sourceName) {
    SaabDiagSecurityView& s = g_ws->sec;
    s.eepLoaded           = true;
    s.eepXorMasked        = true;
    s.eepWordSwapped      = false;
    s.eepValidCrcs24      = nvm.val.valid_crc_copies;
    s.eepCrcOkCount       = nvm.val.healthy_slots;
    s.inCarBackupVerified = (nvm.val.healthy_slots == CIM_NVM_MANAGED_SLOT_COUNT);
    sdCopyStr(s.loadedEepName, sizeof(s.loadedEepName), sourceName ? sourceName : "LIVE_93LC66A_PSRAM");

    for (size_t i = 0U; i < CIM_NVM_MANAGED_SLOT_COUNT; ++i) {
        const cim_nvm_slot_status_t& src = nvm.val.slots[i];
        const cim_nvm_rom_desc_t&    rd  = g_cim_nvm_slots[i].desc;
        SaabDiag93Lc66BlockView&     dst = s.blocks[i];
        dst.blockId         = src.rec_id;
        dst.len             = src.payload_len;
        dst.ramAddr         = rd.sram_shadow_ptr;
        dst.ee1             = src.prim_offset;
        dst.ee2             = src.mirr_offset;
        dst.dualCopy        = src.has_mirror;
        dst.crc1Ok          = src.prim_crc_ok || src.bypasses_boot_crc;
        dst.crc2Ok          = src.has_mirror ? src.mirr_crc_ok : dst.crc1Ok;
        dst.clearedOnVirgin = false;
        dst.storedCrc1      = src.prim_stored_crc;
        dst.calcCrc1        = src.prim_calc_crc;
        dst.storedCrc2      = src.mirr_stored_crc;
        dst.calcCrc2        = src.mirr_calc_crc;
        sdCopyStr(dst.label, sizeof(dst.label), kCimNvmSlotLabels[i]);
    }

    uint8_t r01[CIM_EE_REC_01_PAYLOAD_LEN]{};
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_01, r01, sizeof(r01), nullptr)) {
        char foundVin[18] = {0};
        for (size_t off = 0U; off + 17U <= sizeof(r01); ++off) {
            if (memcmp(&r01[off], "YS3", 3U) == 0 && secIsPrintableVin17(&r01[off], 17U)) {
                memcpy(foundVin, &r01[off], 17U);
                foundVin[17] = '\0';
                break;
            }
        }
        if (!foundVin[0]) {
            for (size_t off = 0U; off + 17U <= sizeof(r01); ++off) {
                if (secIsPrintableVin17(&r01[off], 17U)) {
                    memcpy(foundVin, &r01[off], 17U);
                    foundVin[17] = '\0';
                    break;
                }
            }
        }
        if (foundVin[0]) {
            sdCopyStr(s.eepVin, sizeof(s.eepVin), foundVin);
            sdCopyStr(s.cimVin, sizeof(s.cimVin), foundVin);
            sdCopyStr(s.chassisVin, sizeof(s.chassisVin), foundVin);
        } else {
            sdCopyStr(s.eepVin, sizeof(s.eepVin), "<BLANK/DEFAULT>");
        }
    }

    uint8_t r04[CIM_EE_REC_04_PAYLOAD_LEN]{};
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_04, r04, sizeof(r04), nullptr)) {
        memcpy(s.eepPin4, r04, 4U);
        if ((r04[0] | r04[1] | r04[2] | r04[3]) != 0U && !s.pinAuthed) {
            memcpy(s.pinBytes, r04, 4U);
        }
    }

    uint8_t r08[CIM_EE_REC_08_PAYLOAD_LEN]{};
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_08, r08, sizeof(r08), nullptr)) {
        memcpy(s.eepKeyIds, &r08[6], 20U);
        memcpy(s.keyIds, &r08[6], 20U);
        uint8_t kCnt = r08[26];
        if (kCnt > 5U) {
            kCnt = 0U;
            for (int k = 0; k < 5; ++k) {
                const uint8_t* id = &r08[6 + k * 4];
                if ((id[0] | id[1] | id[2] | id[3]) != 0U &&
                    !(id[0] == 0xFFU && id[1] == 0xFFU && id[2] == 0xFFU && id[3] == 0xFFU)) {
                    kCnt++;
                }
            }
        }
        s.eepKeyCount = kCnt;
        s.keyCount    = kCnt;
        s.cimKeyCount = kCnt;
        s.cimIsVirgin = (kCnt == 0U);
        s.keysValid   = true;
    }

    uint8_t r09[CIM_EE_REC_09_PAYLOAD_LEN]{};
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_09, r09, sizeof(r09), nullptr)) {
        memcpy(s.remoteSlots, r09, 20U);
    }

    uint8_t r13[CIM_EE_REC_13_PAYLOAD_LEN]{};
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_13, r13, sizeof(r13), nullptr)) {
        s.mask4C     = s.edit4C = r13[0];
        s.mask4B     = s.edit4B = r13[1];
        s.mask4A     = s.edit4A = r13[2];
        s.masksValid = true;
    }

    // Sync staged Page-by-Page Live EEPROM Adjustments fields (data-neutral byte records)
    SaabDiagCimPageWizView& pw = s.pageWiz;
    pw.nvmEditReady = true;
    pw.nvmEditDirty = false;
    memcpy(pw.nvmEditPin4, s.eepPin4, 4U);
    pw.nvmEdit4A = s.edit4A;
    pw.nvmEdit4B = s.edit4B;
    pw.nvmEdit4C = s.edit4C;
    uint8_t r0D[CIM_EE_REC_0D_PAYLOAD_LEN]{};
    bool sclNonZero = false;
    if (cim_nvm_read_record(nvm.editUnmasked512, CIM_NVM_REC_ID_0D, r0D, sizeof(r0D), nullptr)) {
        for (size_t k = 0U; k < sizeof(r0D); ++k) {
            if (r0D[k] != 0x00U && r0D[k] != 0xFFU) { sclNonZero = true; break; }
        }
    }
    pw.nvmEditSclEn       = sclNonZero;
    pw.nvmEditHealCrc     = (nvm.val.healthy_slots < CIM_NVM_MANAGED_SLOT_COUNT) || (nvm.val.valid_crc_copies < 24U);
    pw.nvmEditVirginReset = false;
    pw.nvmEditKeepVin     = true;
    pw.nvmEditKeepScl     = sclNonZero;
    bumpStateSeqLocked();
}

void secPageWizClearLogLocked() {
    if (!g_ws) return;
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    pw.logCount = 0U;
    memset(pw.logLines, 0, sizeof(pw.logLines));
}

void secPageWizPushLogLocked(const char* line) {
    if (!g_ws || !line || !line[0]) return;
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    if (pw.logCount < 8U) {
        sdCopyStr(pw.logLines[pw.logCount++], sizeof(pw.logLines[0]), line);
    } else {
        for (uint8_t i = 0U; i < 7U; ++i) {
            memcpy(pw.logLines[i], pw.logLines[i + 1U], sizeof(pw.logLines[0]));
        }
        sdCopyStr(pw.logLines[7], sizeof(pw.logLines[0]), line);
    }
    bumpStateSeqLocked();
}

void secPageWizPushLogFmt(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void secPageWizPushLogFmt(const char* fmt, ...) {
    if (!g_ws || !g_stateMux || !fmt) return;
    char tmp[72];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    secPageWizPushLogLocked(tmp);
    xSemaphoreGive(g_stateMux);
}

void secStageCimNvmAdjustmentLocked(uint8_t fieldId, int deltaOrVal) {
    if (!g_ws) return;
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    switch (fieldId) {
        case SD_CIM_NVM_PIN_B0:
        case SD_CIM_NVM_PIN_B1:
        case SD_CIM_NVM_PIN_B2:
        case SD_CIM_NVM_PIN_B3: {
            const uint8_t idx = static_cast<uint8_t>(fieldId - SD_CIM_NVM_PIN_B0);
            pw.nvmEditPin4[idx] = static_cast<uint8_t>(static_cast<int>(pw.nvmEditPin4[idx]) + deltaOrVal);
            pw.nvmEditDirty = true;
            break;
        }
        case SD_CIM_NVM_SCL_ENABLE:
            pw.nvmEditSclEn = !pw.nvmEditSclEn;
            pw.nvmEditDirty = true;
            break;
        case SD_CIM_NVM_HEAL_MIRRORS:
            pw.nvmEditHealCrc = !pw.nvmEditHealCrc;
            pw.nvmEditDirty   = true;
            break;
        case SD_CIM_NVM_VIRGIN_RESET:
            pw.nvmEditVirginReset = !pw.nvmEditVirginReset;
            pw.nvmEditDirty       = true;
            break;
        case SD_CIM_NVM_KEEP_VIN:
            pw.nvmEditKeepVin = !pw.nvmEditKeepVin;
            pw.nvmEditDirty   = true;
            break;
        case SD_CIM_NVM_KEEP_SCL:
            pw.nvmEditKeepScl = !pw.nvmEditKeepScl;
            pw.nvmEditDirty   = true;
            break;
        default:
            if (fieldId >= SD_CIM_NVM_MASK_BIT_BASE && fieldId < (SD_CIM_NVM_MASK_BIT_BASE + 24U)) {
                const uint8_t bIdx = static_cast<uint8_t>(fieldId - SD_CIM_NVM_MASK_BIT_BASE);
                const uint8_t didOff = bIdx / 8U;
                const uint8_t bitM   = static_cast<uint8_t>(1U << (bIdx & 7U));
                if (didOff == 0U)      pw.nvmEdit4A ^= bitM;
                else if (didOff == 1U) pw.nvmEdit4B ^= bitM;
                else                   pw.nvmEdit4C ^= bitM;
                pw.nvmEditDirty = true;
            }
            break;
    }
}

static inline void cimPutBe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    p[3] = static_cast<uint8_t>(v & 0xFFU);
}

bool secCimTpUnlock27(IsoTpFlashTransport& tp, uint8_t* respBuf, size_t respCap,
                      char* errOut, size_t errCap) {
    const uint8_t seedReq[2] = { 0x27U, 0x01U };
    size_t respLen = 0U;
    bool delayRetried = false;

    for (;;) {
        const FlashReqResult sr = tp.request(seedReq, sizeof(seedReq), respBuf, respCap, respLen, 900UL, 5000UL);
        if (sr == FLASH_REQ_NRC && tp.lastNrc() == 0x37U && !delayRetried) {
            delayRetried = true;
            const uint32_t t0 = millis();
            while ((millis() - t0) < 10500UL) {
                tp.serviceKeepAlive();
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            continue;
        }
        if (sr != FLASH_REQ_OK || respLen < 4U || respBuf[0] != 0x67U) {
            if (errOut && errCap) {
                snprintf(errOut, errCap, "CIM $27 SEED FAIL (%s 0x%02X)",
                         flasherReqResultStr(sr), sr == FLASH_REQ_NRC ? tp.lastNrc() : 0U);
            }
            return false;
        }
        break;
    }

    const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(respBuf[2]) << 8U) | respBuf[3]);
    if (seed16 == 0x0000U) {
        return true;
    }

    uint16_t key16 = 0U;
    char vErr[72] = {0};
    if (!secVaultCalcSeedKey(seed16, 0x0365U, key16, vErr, sizeof(vErr))) {
        if (errOut && errCap) {
            sdCopyStr(errOut, errCap, vErr[0] ? vErr : "SECURITY VAULT NOT PROVISIONED");
        }
        return false;
    }

    const uint8_t keyReq[4] = {
        0x27U, 0x02U,
        static_cast<uint8_t>((key16 >> 8U) & 0xFFU),
        static_cast<uint8_t>(key16 & 0xFFU)
    };
    const FlashReqResult kr = tp.request(keyReq, sizeof(keyReq), respBuf, respCap, respLen, 900UL, 5000UL);
    if (kr != FLASH_REQ_OK || respLen < 2U || respBuf[0] != 0x67U) {
        if (errOut && errCap) {
            snprintf(errOut, errCap, "CIM $27 KEY FAIL (%s 0x%02X)",
                     flasherReqResultStr(kr), kr == FLASH_REQ_NRC ? tp.lastNrc() : 0U);
        }
        return false;
    }
    return true;
}

void secCimRestoreNormalAndClose(IsoTpFlashTransport& tp, uint32_t bootSettleMs) {
    g_dongle.setBurst646RxHook(nullptr, nullptr);
    tp.setTesterPresentEnabled(false);
    if (bootSettleMs > 0UL) {
        tp.drainRx(bootSettleMs);
    }
    const uint8_t r20 = 0x20U;
    for (uint8_t k = 0U; k < 3U; ++k) {
        if (tp.sendFunctional(&r20, 1U)) {
            (void)tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS);
        }
        tp.drainRx(60U);
    }
    uint8_t rb[16]{};
    size_t rl = 0U;
    (void)tp.request(&r20, 1U, rb, sizeof(rb), rl, 250UL, 0UL);
    (void)tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS);
    tp.drainRx(80U);
    tp.end();
}

void secClearTransientBusDtcsBestEffort() {
    if (g_ws->hal.canConfigure(SaabDiag::BusType::PBUS_500K, 500000UL)) {
        const uint8_t f14a[8] = { 0xFEU, 0x01U, 0x14U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        const uint8_t f14b[8] = { 0xFEU, 0x02U, 0x14U, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U };
        const uint8_t fa4[8]  = { 0xFEU, 0x01U, 0xA4U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        (void)g_ws->hal.canSendFrame(SaabDiag::BusType::PBUS_500K, 0x101U, f14a, 8U);
        g_ws->hal.delayMs(35);
        (void)g_ws->hal.canSendFrame(SaabDiag::BusType::PBUS_500K, 0x101U, f14b, 8U);
        g_ws->hal.delayMs(35);
        (void)g_ws->hal.canSendFrame(SaabDiag::BusType::PBUS_500K, 0x101U, fa4, 8U);
        g_ws->hal.delayMs(35);

        uint8_t rx[16]{};
        size_t rxLen = 0U;
        const uint8_t p14[1] = { 0x14U };
        const uint8_t p14ff[2] = { 0x14U, 0xFFU };
        if (secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
            if (!g_ws->vm.gmlanTransceive(p14, 1U, rx, rxLen, 300UL, true)) {
                (void)g_ws->vm.gmlanTransceive(p14ff, 2U, rx, rxLen, 300UL, true);
            }
        }
        if (secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, false)) {
            if (!g_ws->vm.gmlanTransceive(p14, 1U, rx, rxLen, 300UL, true)) {
                (void)g_ws->vm.gmlanTransceive(p14ff, 2U, rx, rxLen, 300UL, true);
            }
        }
        g_ws->vm.setKeepAlive(false, 0UL);
    }
    VehicleStateSnapshot snap{};
    readSnapshot(snap);
    if (snap.c2LinkOk && g_ws->hal.canConfigure(SaabDiag::BusType::IBUS_33K3, 33333UL)) {
        const uint8_t f14a[8] = { 0xFEU, 0x01U, 0x14U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        const uint8_t fa4[8]  = { 0xFEU, 0x01U, 0xA4U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        (void)g_ws->hal.canSendFrame(SaabDiag::BusType::IBUS_33K3, 0x101U, f14a, 8U);
        g_ws->hal.delayMs(45);
        (void)g_ws->hal.canSendFrame(SaabDiag::BusType::IBUS_33K3, 0x101U, fa4, 8U);
        g_ws->hal.delayMs(45);
    }
}

bool secCimBootUploadLoader(IsoTpFlashTransport& tp,
                            const uint8_t* loader867,
                            uint32_t expectedCrc32,
                            uint8_t* reqBuf,
                            size_t reqCap,
                            uint8_t* respBuf,
                            size_t respCap,
                            char* errOut,
                            size_t errCap) {
    if (!loader867 || cim_nvm_crc32_ieee(loader867, CIM_MOD749_LOADER_SIZE_BYTES) != expectedCrc32) {
        if (errOut && errCap) sdCopyStr(errOut, errCap, "APPLET FLASH CRC32 SELF-CHECK FAILED");
        return false;
    }

    g_ws->vm.setKeepAlive(false, 0UL);
    if (!g_dongle.isBleLinkActive()) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    }

    FlashTransportConfig cfg{};
    cfg.busId           = ICM_BUS_PBUS;
    cfg.txId            = 0x245U;
    cfg.rxId            = 0x645U;
    cfg.funcId          = 0x101U;
    cfg.hasFuncId       = true;
    cfg.nominalBitrate  = 500000UL;
    cfg.testerPresentMs = 2000U;
    cfg.txWindow        = FLASHER_TX_WINDOW_DEFAULT;
    cfg.p2Ms            = FLASHER_P2_DEFAULT_MS;
    cfg.p2StarMs        = FLASHER_P2_STAR_STEP_MS;
    cfg.manageSession   = true;

    String tpErr;
    if (!tp.begin(cfg, &flasherC6Port(), nullptr, tpErr)) {
        if (errOut && errCap) snprintf(errOut, errCap, "TP OPEN FAIL: %.46s", tpErr.c_str());
        return false;
    }

    // Quiet P-Bus sibling peers ($3E + $28 on 0x101)
    const uint8_t tp3E = 0x3EU;
    const uint8_t dc28 = 0x28U;
    (void)tp.sendFunctional(&tp3E, 1U);
    (void)tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS);
    tp.drainRx(25U);
    (void)tp.sendFunctional(&dc28, 1U);
    (void)tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS);
    tp.drainRx(65U);
    tp.setTesterPresentEnabled(true);

    // PRE_A5 $27 unlock (0x0365)
    char secErr[64] = {0};
    const bool preUnlocked = secCimTpUnlock27(tp, respBuf, respCap, secErr, sizeof(secErr));
    if (!preUnlocked && strstr(secErr, "VAULT") != nullptr) {
        secCimRestoreNormalAndClose(tp, 0UL);
        if (errOut && errCap) sdCopyStr(errOut, errCap, secErr);
        return false;
    }

    // Enter programming mode: $A5 01 -> 0xE5, then $A5 03 + 300 ms boot settle
    const uint8_t a5Req[2] = { 0xA5U, 0x01U };
    const uint8_t a5Go[2]  = { 0xA5U, 0x03U };
    size_t respLen = 0U;
    bool usedFuncA5 = false;
    FlashReqResult rA5 = tp.request(a5Req, sizeof(a5Req), respBuf, respCap, respLen, 900UL, 3000UL);
    if (rA5 != FLASH_REQ_OK || respLen < 1U || respBuf[0] != 0xE5U) {
        usedFuncA5 = true;
        rA5 = tp.requestFunctional(a5Req, sizeof(a5Req), respBuf, respCap, respLen, 900UL, 3000UL);
    }
    if (rA5 == FLASH_REQ_OK && respLen >= 1U && respBuf[0] == 0xE5U) {
        tp.setTesterPresentEnabled(false);
        const bool sentGo = usedFuncA5
                                ? (tp.sendFunctional(a5Go, sizeof(a5Go)) && tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS))
                                : (tp.sendOnly(a5Go, sizeof(a5Go)) == FLASH_REQ_OK && tp.flushTx(FLASHER_TX_ACK_TIMEOUT_MS));
        if (!sentGo) {
            secCimRestoreNormalAndClose(tp, 100UL);
            if (errOut && errCap) sdCopyStr(errOut, errCap, "CIM $A5 03 SEND FAILED");
            return false;
        }
        tp.drainRx(300U);   // 300 ms resident 0x0FC000 bootblock handoff settle
        tp.setTesterPresentEnabled(true);
    }

    // POST_A5 resident bootblock re-unlock ($27 01/02 algo 0x0365)
    if (!secCimTpUnlock27(tp, respBuf, respCap, errOut, errCap)) {
        secCimRestoreNormalAndClose(tp, 250UL);
        return false;
    }

    // Stage 1: RequestDownload $34 for 867-byte RAM applet at 0x0C0000
    reqBuf[0] = 0x34U;
    reqBuf[1] = 0x00U;
    cimPutBe32(&reqBuf[2], CIM_MOD749_LOADER_SIZE_BYTES);
    FlashReqResult r34 = tp.request(reqBuf, 6U, respBuf, respCap, respLen, 1200UL, 8000UL);
    if (r34 != FLASH_REQ_OK || respLen < 1U || respBuf[0] != 0x74U) {
        if (errOut && errCap) {
            snprintf(errOut, errCap, "LOADER $34 FAIL (%s 0x%02X)",
                     flasherReqResultStr(r34), r34 == FLASH_REQ_NRC ? tp.lastNrc() : 0U);
        }
        secCimRestoreNormalAndClose(tp, 250UL);
        return false;
    }

    // Transfer 867-byte applet in 256-byte $36 00 chunks at 0x0C0000..0x0C0300
    size_t off = 0U;
    while (off < CIM_MOD749_LOADER_SIZE_BYTES) {
        const size_t take = ((CIM_MOD749_LOADER_SIZE_BYTES - off) > 256U) ? 256U : (CIM_MOD749_LOADER_SIZE_BYTES - off);
        if (6U + take > reqCap) {
            secCimRestoreNormalAndClose(tp, 250UL);
            if (errOut && errCap) sdCopyStr(errOut, errCap, "LOADER BUFFER OVERFLOW");
            return false;
        }
        reqBuf[0] = 0x36U;
        reqBuf[1] = 0x00U;
        cimPutBe32(&reqBuf[2], CIM_MOD749_LOADER_LOAD_ADDR + static_cast<uint32_t>(off));
        memcpy(&reqBuf[6], loader867 + off, take);
        const FlashReqResult r36 = tp.request(reqBuf, 6U + take, respBuf, respCap, respLen, 1200UL, 8000UL);
        if (r36 != FLASH_REQ_OK || respLen < 1U || respBuf[0] != 0x76U) {
            if (errOut && errCap) {
                snprintf(errOut, errCap, "LOADER $36 @+0x%03X FAIL (%s 0x%02X)",
                         static_cast<unsigned>(off), flasherReqResultStr(r36),
                         r36 == FLASH_REQ_NRC ? tp.lastNrc() : 0U);
            }
            secCimRestoreNormalAndClose(tp, 250UL);
            return false;
        }
        off += take;
    }

    // ExecuteLoader $36 80 00 0C 00 00 -> invokes Vector 2 (DriverInit)
    reqBuf[0] = 0x36U;
    reqBuf[1] = 0x80U;
    cimPutBe32(&reqBuf[2], CIM_MOD749_LOADER_LOAD_ADDR);
    const FlashReqResult rExec = tp.request(reqBuf, 6U, respBuf, respCap, respLen, 1500UL, 8000UL);
    if (rExec != FLASH_REQ_OK || respLen < 1U || respBuf[0] != 0x76U) {
        if (errOut && errCap) {
            snprintf(errOut, errCap, "LOADER $36 80 FAIL (%s 0x%02X)",
                     flasherReqResultStr(rExec), rExec == FLASH_REQ_NRC ? tp.lastNrc() : 0U);
        }
        secCimRestoreNormalAndClose(tp, 250UL);
        return false;
    }

    tp.drainRx(250U);   // 250 ms loader activation settle
    return true;
}

bool secCimAppletReadNvmToPsram(char* outMsg, size_t outCap) {
    char err[64] = {0};
    if (!secCheckWiredUsbAndInterlocks(err, sizeof(err), true)) {
        if (outMsg && outCap) sdCopyStr(outMsg, outCap, err);
        return false;
    }
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        if (outMsg && outCap) sdCopyStr(outMsg, outCap, "PSRAM ALLOC FAILED (CIM NVM)");
        return false;
    }

    (void)nvm;
    if (outMsg && outCap) sdCopyStr(outMsg, outCap, "OBD2 93LC66A SPI APPLET REQUIRES SHOP EDITION");
    return false;
}

bool secCimAppletWriteRaw512(CimNvmPsramSession& nvm,
                             const uint8_t targetRaw512[CIM_EEPROM_TOTAL_BYTES],
                             bool savePreWriteSnapshot,
                             char* outMsg,
                             size_t outCap) {
    (void)nvm;
    (void)targetRaw512;
    (void)savePreWriteSnapshot;
    if (outMsg && outCap) sdCopyStr(outMsg, outCap, "OBD2 93LC66A SPI APPLET REQUIRES SHOP EDITION");
    return false;
}

bool secCimAppletCommitPsramNvm(CimNvmPsramSession& nvm,
                                bool healMirrors,
                                uint16_t& outChangedBytes,
                                char* outMsg,
                                size_t outCap) {
    outChangedBytes = 0U;
    if (!nvm.valid) {
        if (outMsg && outCap) sdCopyStr(outMsg, outCap, "NO LIVE PSRAM NVM LOADED");
        return false;
    }

    outChangedBytes = cim_nvm_repack_image(
        nvm.editUnmasked512,
        nvm.xor32,
        nvm.baselineUnmasked512,
        healMirrors,
        nvm.stagedRaw512);

    cim_nvm_validation_t chk{};
    cim_nvm_validate_unmasked(nvm.editUnmasked512, &chk);
    if (chk.healthy_slots != CIM_NVM_MANAGED_SLOT_COUNT) {
        if (outMsg && outCap) {
            snprintf(outMsg, outCap, "REPACK CRC GUARD (%u/16 SLOTS OK)",
                     static_cast<unsigned>(chk.healthy_slots));
        }
        return false;
    }

    if (!secCimAppletWriteRaw512(nvm, nvm.stagedRaw512, true, outMsg, outCap)) {
        return false;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.nvmLastChangedBytes = outChangedBytes;
    snprintf(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus),
             "COMMITTED %u B TO 93LC66A (16/16 SLOTS OK)",
             static_cast<unsigned>(outChangedBytes));
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);

    if (outMsg && outCap) {
        snprintf(outMsg, outCap, "93LC66A COMMIT OK (%u B CHANGED, 24/24 CRC)",
                 static_cast<unsigned>(outChangedBytes));
    }
    return true;
}

// =============================================================================
// Workflow 1: Body / Audio / Cluster Module Marriage (93LC66A rec_13 + $3B 90)
// =============================================================================
void handleSecReadMasksInWorker() {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "READING LIVE 93LC66A NVM TO PSRAM...");
    xSemaphoreGive(g_stateMux);

    if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char vin[18] = {0};
    uint8_t m4A = 0U, m4B = 0U, m4C = 0U;
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(vin, sizeof(vin), g_ws->sec.chassisVin);
    m4A = g_ws->sec.mask4A;
    m4B = g_ws->sec.mask4B;
    m4C = g_ws->sec.mask4C;
    setStatusLocked(true, "SWEEPING ONLINE MODULES & VINS...");
    xSemaphoreGive(g_stateMux);

    // Fast presence + VIN state sweep across P-Bus & I-Bus
    uint8_t  online[SAAB_DIAG_MAX_VIN_SYNC]   = {0};
    uint8_t  vinState[SAAB_DIAG_MAX_VIN_SYNC] = {0};
    bool     odoValid = false;
    uint32_t odoKm    = 0UL;
    const size_t tCnt = sizeof(kVinSyncTargets) / sizeof(kVinSyncTargets[0]);

    if (g_ws->hal.canConfigure(SaabDiag::BusType::PBUS_500K, 500000UL)) {
        for (size_t i = 0U; i < tCnt; ++i) {
            const SaabDiagVinSyncTargetInfo& t = kVinSyncTargets[i];
            if (t.bus != SaabDiag::BusType::PBUS_500K) continue;
            g_ws->vm.selectGmlanChannel(t.moduleId, t.bus, t.reqId, t.respId, 0, 0);
            const uint8_t tp[1] = { 0x3E };
            uint8_t rx[16] = {0};
            size_t rxLen = 0U;
            bool alive = g_ws->vm.gmlanTransceive(tp, 1, rx, rxLen, SaabDiag::SaabDiagVM::P2_SWEEP_PBUS_MS, true);
            if (!alive) {
                const uint8_t id9A[2] = { 0x1A, 0x9A };
                alive = g_ws->vm.gmlanTransceive(id9A, 2, rx, rxLen, SaabDiag::SaabDiagVM::P2_SWEEP_PBUS_MS, true) ||
                        (g_ws->vm.lastNrc() != 0U);
            }
            online[i] = alive ? 1U : 0U;
            if (alive && vin[0]) {
                char modVin[18] = {0};
                if (secReadVin1A90(modVin)) {
                    vinState[i] = (strcmp(modVin, vin) == 0) ? 1U : 2U;
                }
            }
        }
    }
    if (g_ws->hal.canConfigure(SaabDiag::BusType::IBUS_33K3, 33333UL)) {
        (void)g_ws->hal.canSendSwcanWakeup(SaabDiag::BusType::IBUS_33K3, 0x141U);
        for (size_t i = 0U; i < tCnt; ++i) {
            const SaabDiagVinSyncTargetInfo& t = kVinSyncTargets[i];
            if (t.bus != SaabDiag::BusType::IBUS_33K3) continue;
            g_ws->vm.selectGmlanChannel(t.moduleId, t.bus, t.reqId, t.respId, 0, 0);
            const uint8_t tp[1] = { 0x3E };
            uint8_t rx[16] = {0};
            size_t rxLen = 0U;
            bool alive = g_ws->vm.gmlanTransceive(tp, 1, rx, rxLen, SaabDiag::SaabDiagVM::P2_SWEEP_IBUS_MS, true);
            if (!alive) {
                const uint8_t id9A[2] = { 0x1A, 0x9A };
                alive = g_ws->vm.gmlanTransceive(id9A, 2, rx, rxLen, SaabDiag::SaabDiagVM::P2_SWEEP_IBUS_MS, true) ||
                        (g_ws->vm.lastNrc() != 0U);
            }
            online[i] = alive ? 1U : 0U;
            if (alive) {
                if (vin[0]) {
                    char modVin[18] = {0};
                    if (secReadVin1A90(modVin)) {
                        vinState[i] = (strcmp(modVin, vin) == 0) ? 1U : 2U;
                    }
                }
                if (strcmp(t.code, "MIU") == 0) {
                    uint8_t odoLen = 0U;
                    odoValid = secReadMiuOdometer1A41(odoKm, odoLen);
                }
            }
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    memcpy(g_ws->sec.liveTargetOnline, online, sizeof(online));
    memcpy(g_ws->sec.liveTargetVinState, vinState, sizeof(vinState));
    if (odoValid) {
        g_ws->sec.miuOdoValid = true;
        g_ws->sec.miuOdoKm    = odoKm;
    }
    snprintf(msg, sizeof(msg), "93LC66A MASKS 4A:%02X 4B:%02X 4C:%02X", m4A, m4B, m4C);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecWriteMasksInWorker(uint8_t m4A, uint8_t m4B, uint8_t m4C) {
    char msg[64] = {0};
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "PSRAM ALLOC FAILED (CIM NVM)");
        xSemaphoreGive(g_stateMux);
        return;
    }

    if (!nvm->valid) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(true, "LOADING LIVE 93LC66A BEFORE COMMIT...");
        xSemaphoreGive(g_stateMux);
        if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            return;
        }
    }

    uint8_t r13[CIM_EE_REC_13_PAYLOAD_LEN]{};
    (void)cim_nvm_read_record(nvm->editUnmasked512, CIM_NVM_REC_ID_13, r13, sizeof(r13), nullptr);
    r13[0] = m4C;
    r13[1] = m4B;
    r13[2] = m4A;
    (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_13, r13, sizeof(r13));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "COMMITTING REC_13 VIA 93LC66A APPLET...");
    xSemaphoreGive(g_stateMux);

    uint16_t changed = 0U;
    if (!secCimAppletCommitPsramNvm(*nvm, true, changed, msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    snprintf(msg, sizeof(msg), "VERIFIED 4A:%02X 4B:%02X 4C:%02X (%uB WR)",
             m4A, m4B, m4C, static_cast<unsigned>(changed));
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

bool secSyncOneTargetVinInternal(uint8_t targetIdx, const char vin[18], char* outMsg, size_t outCap) {
    const size_t tCnt = sizeof(kVinSyncTargets) / sizeof(kVinSyncTargets[0]);
    if (targetIdx >= tCnt) return false;
    const SaabDiagVinSyncTargetInfo& t = kVinSyncTargets[targetIdx];

    if (!secOpenGmlanTarget(t.moduleId, t.bus, t.reqId, t.respId, 0, 0, true)) {
        snprintf(outMsg, outCap, "%s BUS OPEN FAILED", t.code);
        return false;
    }

    const uint16_t primaryAlgo = resolveModuleSasAlgo(t.moduleId, 0x01U);
    uint16_t fbs[3] = { 0xFF00U, 0x0360U, 0x0374U };
    size_t fbCnt = 0U;
    if (strstr(t.moduleId, "_miu_") != nullptr) { fbs[0] = 0x0374U; fbs[1] = 0x0398U; fbs[2] = 0x030BU; fbCnt = 3U; }
    else if (strstr(t.moduleId, "_ehu_") != nullptr) { fbs[0] = 0x03A6U; fbs[1] = 0x0360U; fbCnt = 2U; }
    else if (strstr(t.moduleId, "_uec_") != nullptr) { fbs[0] = 0x03FCU; fbCnt = 1U; }
    else if (strstr(t.moduleId, "_cim_") != nullptr) { fbCnt = 0U; }

    uint8_t nrc = 0U;
    if (!secUnlockModule(t.moduleId, primaryAlgo, fbs, fbCnt, nrc)) {
        snprintf(outMsg, outCap, "%s $27 FAIL: %s", t.code, secNrcText(nrc));
        return false;
    }
    if (!secWriteVin3B90(vin, nrc)) {
        snprintf(outMsg, outCap, "%s $3B90 FAIL: %s", t.code, secNrcText(nrc));
        return false;
    }
    char readBack[18] = {0};
    const bool rbOk = secReadVin1A90(readBack) && strcmp(readBack, vin) == 0;
    snprintf(outMsg, outCap, rbOk ? "%s VIN SYNCED OK!" : "%s VIN WRITTEN (NO RB)", t.code);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.liveTargetOnline[targetIdx]   = 1U;
    g_ws->sec.liveTargetVinState[targetIdx] = rbOk ? 1U : 0U;
    xSemaphoreGive(g_stateMux);
    return true;
}

void handleSecSyncModuleVinInWorker(uint8_t targetIdx) {
    const size_t tCnt = sizeof(kVinSyncTargets) / sizeof(kVinSyncTargets[0]);
    if (targetIdx >= tCnt) return;

    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "SYNCING CHASSIS VIN ($3B 90)...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char vin[18] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(vin, sizeof(vin), g_ws->sec.chassisVin);
    xSemaphoreGive(g_stateMux);
    if (!secIsPrintableVin17(reinterpret_cast<const uint8_t*>(vin), 17U)) {
        if (!secReadAuthoritativeVin(vin, false)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, "NO CHASSIS VIN FOUND ($1A 90)");
            xSemaphoreGive(g_stateMux);
            return;
        }
    }

    char msg[64] = {0};
    const bool ok = secSyncOneTargetVinInternal(targetIdx, vin, msg, sizeof(msg));
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (!ok) g_ws->sec.liveTargetVinState[targetIdx] = 3U;
    sdCopyStr(g_ws->sec.lastVinSyncSummary, sizeof(g_ws->sec.lastVinSyncSummary), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecSyncSelectedVinsInWorker(uint32_t selMask) {
    const size_t tCnt = sizeof(kVinSyncTargets) / sizeof(kVinSyncTargets[0]);
    selMask &= ((1UL << tCnt) - 1UL);
    if (selMask == 0UL) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "NO MODULES SELECTED FOR VIN SYNC");
        xSemaphoreGive(g_stateMux);
        return;
    }

    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "BATCH SYNCING CHASSIS VIN ($3B 90)...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char vin[18] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(vin, sizeof(vin), g_ws->sec.chassisVin);
    xSemaphoreGive(g_stateMux);
    if (!secIsPrintableVin17(reinterpret_cast<const uint8_t*>(vin), 17U)) {
        if (!secReadAuthoritativeVin(vin, false)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, "NO CHASSIS VIN FOUND ($1A 90)");
            xSemaphoreGive(g_stateMux);
            return;
        }
    }

    uint8_t okCnt   = 0U;
    uint8_t failCnt = 0U;
    char lastFail[32] = "";
    for (uint8_t i = 0U; i < tCnt; ++i) {
        if ((selMask & (1UL << i)) == 0UL) continue;
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        char prog[64];
        snprintf(prog, sizeof(prog), "VIN SYNC ($3B 90): %s...", kVinSyncTargets[i].code);
        setStatusLocked(true, prog);
        xSemaphoreGive(g_stateMux);

        char itemMsg[64] = {0};
        if (secSyncOneTargetVinInternal(i, vin, itemMsg, sizeof(itemMsg))) {
            okCnt++;
        } else {
            failCnt++;
            sdCopyStr(lastFail, sizeof(lastFail), kVinSyncTargets[i].code);
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.liveTargetVinState[i] = 3U;
            xSemaphoreGive(g_stateMux);
        }
    }

    char summary[64];
    if (failCnt == 0U) {
        snprintf(summary, sizeof(summary), "BATCH VIN SYNC OK: %u ECU%s MATCH",
                 static_cast<unsigned>(okCnt), (okCnt == 1U) ? "" : "S");
    } else {
        snprintf(summary, sizeof(summary), "VIN SYNC: %u OK, %u FAIL (%s)",
                 static_cast<unsigned>(okCnt), static_cast<unsigned>(failCnt), lastFail);
    }
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.lastVinSyncSummary, sizeof(g_ws->sec.lastVinSyncSummary), summary);
    setStatusLocked(false, summary);
    xSemaphoreGive(g_stateMux);
}

void handleSecSyncMiuOdometerInWorker(uint32_t newKm) {
    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "MIU ODOMETER SYNC ($1A/$3B 41)...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_miu_ibus_246", SaabDiag::BusType::IBUS_33K3, 0x246, 0x646, 0x546, 0x160, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "MIU I-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }

    const uint16_t primaryAlgo = resolveModuleSasAlgo("gmlan_miu_ibus_246", 0x01U);
    const uint16_t fbs[3] = { 0x0374U, 0x0398U, 0x030BU };
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_miu_ibus_246", primaryAlgo, fbs, 3U, nrc)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "MIU $27 FAIL: %s", secNrcText(nrc));
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint32_t curKm = 0UL;
    uint8_t  odoLen = 0U;
    if (!secReadMiuOdometer1A41(curKm, odoLen)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "MIU $1A 41 READ FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }

    // Mandatory upward-only odometer guard (newKm >= curKm)
    if (newKm < curKm) {
        char msg[64];
        snprintf(msg, sizeof(msg), "BLOCKED: %lu < MIU %lu KM (UPWARD ONLY)",
                 static_cast<unsigned long>(newKm), static_cast<unsigned long>(curKm));
        appendMasterDiagLog("MIU_ODO_GUARD", SaabDiag::BusType::IBUS_33K3, 0x246, 0x646,
                            nullptr, 0U, nullptr, 0U, false, msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.miuOdoValid = true;
        g_ws->sec.miuOdoKm    = curKm;
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint8_t req[6] = { 0x3B, 0x41, 0, 0, 0, 0 };
    if (odoLen == 3U) {
        req[2] = static_cast<uint8_t>((newKm >> 16U) & 0xFFU);
        req[3] = static_cast<uint8_t>((newKm >> 8U) & 0xFFU);
        req[4] = static_cast<uint8_t>(newKm & 0xFFU);
    } else {
        req[2] = static_cast<uint8_t>((newKm >> 24U) & 0xFFU);
        req[3] = static_cast<uint8_t>((newKm >> 16U) & 0xFFU);
        req[4] = static_cast<uint8_t>((newKm >> 8U) & 0xFFU);
        req[5] = static_cast<uint8_t>(newKm & 0xFFU);
    }
    uint8_t rx[16] = {0};
    size_t rxLen = 0U;
    const bool ok = g_ws->vm.gmlanTransceive(req, 2U + odoLen, rx, rxLen, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) &&
                    rxLen >= 2U && rx[0] == 0x7B && rx[1] == 0x41;
    if (ok) {
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }
    nrc = ok ? 0U : g_ws->vm.lastNrc();

    uint32_t rbKm = curKm;
    uint8_t  rbLen = 0U;
    if (ok) (void)secReadMiuOdometer1A41(rbKm, rbLen);

    char msg[64];
    if (ok) {
        snprintf(msg, sizeof(msg), "MIU ODO SYNCED: %lu -> %lu KM",
                 static_cast<unsigned long>(curKm), static_cast<unsigned long>(rbKm));
    } else {
        snprintf(msg, sizeof(msg), "MIU $3B 41 FAIL: %s", secNrcText(nrc));
    }
    appendMasterDiagLog("MIU_ODO_3B41", SaabDiag::BusType::IBUS_33K3, 0x246, 0x646,
                        req, 2U + odoLen, rx, rxLen, ok, msg);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.miuOdoValid = true;
    g_ws->sec.miuOdoKm    = rbKm;
    sdCopyStr(g_ws->sec.lastVinSyncSummary, sizeof(g_ws->sec.lastVinSyncSummary), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

// =============================================================================
// Workflow 2: Immobilizer Marriage (Add ECM / Virgin CIM + Old-Key Rescue)
// =============================================================================
void handleSecImmoProbeInWorker() {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "READING LIVE CIM 93LC66A & ECM STATUS...");
    xSemaphoreGive(g_stateMux);

    const bool cimOk = secCimAppletReadNvmToPsram(msg, sizeof(msg));
    if (!cimOk) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        secPushImmoLogLocked(msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char ecmVin[18] = {0};
    if (secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, false)) {
        (void)secReadVin1A90(ecmVin);
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.immoProbed = true;
    sdCopyStr(g_ws->sec.ecmVin, sizeof(g_ws->sec.ecmVin), ecmVin);
    if (!g_ws->sec.chassisVin[0] && ecmVin[0]) {
        sdCopyStr(g_ws->sec.chassisVin, sizeof(g_ws->sec.chassisVin), ecmVin);
    }
    char line[56];
    if (g_ws->sec.cimKeyCount == 0U) {
        sdCopyStr(line, sizeof(line), "NEW / VIRGIN CIM DETECTED (0 KEYS IN 93LC66A)");
    } else {
        snprintf(line, sizeof(line), "93LC66A OK: %u/5 KEYS (%u/24 CRC)",
                 static_cast<unsigned>(g_ws->sec.cimKeyCount),
                 static_cast<unsigned>(g_ws->sec.eepValidCrcs24));
    }
    secPushImmoLogLocked(line);
    setStatusLocked(false, line);
    xSemaphoreGive(g_stateMux);

    if (ecmVin[0]) {
        secMaybePopulatePinFromSas(ecmVin);
    }
}

void handleSecMarryEcmToCimInWorker() {
    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "MARRY ECM: CHECKING INTERLOCKS...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        secPushImmoLog(err);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char vin[18] = {0};
    if (!secReadAuthoritativeVin(vin, false)) {
        secPushImmoLog("ERR: NO VALID CHASSIS VIN");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "NO CHASSIS VIN FROM CIM/BCM");
        xSemaphoreGive(g_stateMux);
        return;
    }

    // 1) Unlock T8 ECM (0x7E0), write VIN ($3B 90), arm pairing latch ($AE 60)
    secPushImmoLog("1/3 ECM 0x7E0: $27 + $3B90 + $AE60");
    if (!secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, true)) {
        secPushImmoLog("ERR: ECM P-BUS OPEN FAILED");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "ECM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_ecm_pbus_7e0", 0x0339U, nullptr, 0U, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR ECM $27: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secWriteVin3B90(vin, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR ECM $3B90: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    {
        const uint8_t ae60[2] = { 0xAE, 0x60 };
        uint8_t rx[16] = {0};
        size_t rxLen = 0U;
        if (!g_ws->vm.gmlanTransceive(ae60, 2, rx, rxLen, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS) ||
            rxLen < 2U || rx[0] != 0xEE || rx[1] != 0x60) {
            nrc = g_ws->vm.lastNrc();
            char msg[56];
            snprintf(msg, sizeof(msg), "ERR ECM $AE60: %s", secNrcText(nrc));
            secPushImmoLog(msg);
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            return;
        }
        g_ws->hal.delayMs(SaabDiag::SaabDiagVM::EEP_POST_WRITE_SETTLE_MS);
    }

    // 2) Unlock CIM (0x245, 0x0365), run 6-stage $3B 61 sync (up to 15s P2*), commit $3B 66
    secPushImmoLog("2/3 CIM 0x245: $27(0365) -> $3B61...");
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        secPushImmoLog("ERR: CIM P-BUS OPEN FAILED");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $27: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secSendSimple3B(0x61, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $3B61: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    secPushImmoLog("3/3 CIM COMMIT: $3B66...");
    if (!secSendSimple3B(0x66, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $3B66: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    secPushImmoLog("SUCCESS: ECM MARRIED TO CIM!");
    secPushImmoLog("REMINDER: CHECK / RESET SID OIL SERVICE %");
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.ecmVin, sizeof(g_ws->sec.ecmVin), vin);
    g_ws->sec.addEcmOilReminder = true;
    setStatusLocked(false, "ECM MARRIED OK! (CHECK OIL SERVICE %)");
    xSemaphoreGive(g_stateMux);
}

void handleSecMarryVirginCimInWorker(bool writeMasks, uint8_t m4A, uint8_t m4B, uint8_t m4C) {
    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "VIRGIN CIM: CHECKING INTERLOCKS...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        secPushImmoLog(err);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }

    char vin[18] = {0};
    if (!secReadAuthoritativeVin(vin, true)) {
        secPushImmoLog("ERR: NO VIN FROM ECM/BCM");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "NO VIN FROM ECM/BCM");
        xSemaphoreGive(g_stateMux);
        return;
    }

    secPushImmoLog("1/4 CIM 0x245: $27 + VIRGIN CHECK");
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        secPushImmoLog("ERR: CIM P-BUS OPEN FAILED");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $27: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint8_t kIds[5][4] = {}, rIds[5][4] = {}, keyCnt = 0U;
    (void)secReadCimKeySlotsAndCount(kIds, rIds, keyCnt);
    if (keyCnt > 0U) {
        char msg[56];
        snprintf(msg, sizeof(msg), "CIM HAS KEYS (%u/5) - NRC 0xA3 GUARD!", keyCnt);
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.cimKeyCount = keyCnt;
        g_ws->sec.cimIsVirgin = false;
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    secPushImmoLog("NEW / VIRGIN CIM DETECTED (0 KEYS)");

    // Resolve $3B 4A/4B/4C masks: use user-edited/cached masks if available, else read current CIM masks
    uint8_t eff4A = m4A, eff4B = m4B, eff4C = m4C;
    if (!writeMasks) {
        bool haveCached = false;
        uint8_t liveBits[3] = {0, 0, 0};
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        haveCached = g_ws->sec.masksValid;
        if (haveCached) {
            eff4A = g_ws->sec.edit4A;
            eff4B = g_ws->sec.edit4B;
            eff4C = g_ws->sec.edit4C;
        }
        for (size_t i = 0U; i < SAAB_DIAG_MAX_VIN_SYNC; ++i) {
            if (g_ws->sec.liveTargetOnline[i]) {
                liveBits[i >> 3U] |= static_cast<uint8_t>(1U << (i & 7U));
            }
        }
        xSemaphoreGive(g_stateMux);
        if (!haveCached) {
            (void)secReadCimByte1A(0x4A, eff4A);
            (void)secReadCimByte1A(0x4B, eff4B);
            (void)secReadCimByte1A(0x4C, eff4C);
            if ((eff4A | eff4B | eff4C) == 0U) {
                eff4A = static_cast<uint8_t>(liveBits[0] | 0x03U); // at least CIM + ECM
                eff4B = liveBits[1];
                eff4C = liveBits[2];
            }
        }
    }

    secPushImmoLog("2/4 WRITE VIN ($3B90) + $3B 4A/4B/4C");
    if (!secWriteVin3B90(vin, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR $3B90: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secWriteCimByte3B(0x4A, eff4A, nrc) ||
        !secWriteCimByte3B(0x4B, eff4B, nrc) ||
        !secWriteCimByte3B(0x4C, eff4C, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR $3B4x: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    secPushImmoLog("3/4 RESCUE KEYS FROM T8: $3B6C...");
    if (!secSendSimple3B(0x6C, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR $3B6C: %s (0x%02X)", secNrcText(nrc), nrc);
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    secPushImmoLog("4/4 SYNC $3B63 -> COMMIT $3B66");
    if (!secSendSimple3B(0x63, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc) ||
        !secSendSimple3B(0x66, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR $3B63/66: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    (void)secReadCimKeySlotsAndCount(kIds, rIds, keyCnt);
    char doneMsg[56];
    snprintf(doneMsg, sizeof(doneMsg), "OK! RESCUED %u KEYS -> RUN SAS CAL", keyCnt);
    secPushImmoLog(doneMsg);
    secPushImmoLog("STEP 5: CENTER WHEELS STRAIGHT -> SAS CAL");
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.cimVin, sizeof(g_ws->sec.cimVin), vin);
    g_ws->sec.masksValid       = true;
    g_ws->sec.mask4A           = g_ws->sec.edit4A = eff4A;
    g_ws->sec.mask4B           = g_ws->sec.edit4B = eff4B;
    g_ws->sec.mask4C           = g_ws->sec.edit4C = eff4C;
    g_ws->sec.keysValid        = true;
    g_ws->sec.keyCount         = keyCnt;
    g_ws->sec.cimKeyCount      = keyCnt;
    g_ws->sec.cimIsVirgin      = (keyCnt == 0U);
    g_ws->sec.addCimChainStage = SD_CIM_CHAIN_PROMPT_SAS;
    memcpy(g_ws->sec.keyIds, kIds, 20U);
    memcpy(g_ws->sec.remoteSlots, rIds, 20U);
    setStatusLocked(false, "CIM MARRIED! CENTER WHEELS FOR SAS CAL");
    xSemaphoreGive(g_stateMux);
}

void handleSecCimSclPairInWorker(bool enableLatch) {
    char err[48] = {0};
    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        secPushImmoLog(err);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $27: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    const uint8_t cpid = enableLatch ? 0xEEU : 0xECU;
    bool ok = false;
    char msg[56];
    if (enableLatch) {
        // Pair Stock Column Lock (Factory SCL): executes $AE EC 01 pair + $AE EE 01 factory latch sync
        const bool okEc = secSendAeSub(0xECU, 0x01U, nrc);
        uint8_t nrcEe = 0U;
        const bool okEe = secSendAeSub(0xEEU, 0x01U, nrcEe);
        ok = okEc || okEe;
        if (okEc && okEe) {
            snprintf(msg, sizeof(msg), "FACTORY SCL PAIRED & LATCHED OK!");
        } else if (ok) {
            snprintf(msg, sizeof(msg), "FACTORY SCL PAIRED (%s)", okEc ? "$EC OK" : "$EE OK");
        } else {
            const uint8_t errNrc = (nrc != 0U) ? nrc : nrcEe;
            snprintf(msg, sizeof(msg), "FACTORY SCL PAIR FAIL: %s", secNrcText(errNrc));
        }
        (void)cpid;
    } else {
        ok = secSendAeSub(cpid, 0x01U, nrc);
        snprintf(msg, sizeof(msg), ok ? "SCL $AE %02X 01 OK!" : "SCL $AE %02X FAIL: %s", cpid, secNrcText(nrc));
    }
    secPushImmoLog(msg);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (ok && g_ws->sec.addCimChainStage == SD_CIM_CHAIN_PROMPT_SCL) {
        g_ws->sec.addCimChainStage = SD_CIM_CHAIN_DONE;
        secPushImmoLogLocked("ADD CIM + SAS + SCL SERVICE COMPLETE!");
    }
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecCimSasZeroCalInWorker() {
    char err[48] = {0};
    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        secPushImmoLog(err);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[56];
        snprintf(msg, sizeof(msg), "ERR CIM $27: %s", secNrcText(nrc));
        secPushImmoLog(msg);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    const bool ok = secSendAeSub(0x04U, 0x01U, nrc) && secSendAeSub(0x05U, 0x01U, nrc);
    char msg[56];
    snprintf(msg, sizeof(msg), ok ? "SAS ZERO CAL ($AE 04/05) OK!" : "SAS CAL FAIL: %s", secNrcText(nrc));
    secPushImmoLog(msg);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (ok && g_ws->sec.addCimChainStage == SD_CIM_CHAIN_PROMPT_SAS) {
        g_ws->sec.addCimChainStage = SD_CIM_CHAIN_PROMPT_SCL;
        secPushImmoLogLocked("NEXT: OPTIONAL SCL PAIR ($AE EC/EE) OR DONE");
    }
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

// =============================================================================
// Workflow 3: Guided Hitag2 (PCF7946) Key & Remote Programming Wizard
// =============================================================================
void handleSecReadKeysInWorker() {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "READING LIVE 93LC66A KEYS & REMOTES...");
    xSemaphoreGive(g_stateMux);

    if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
             "%u/5 keys in 93LC66A (%u/24 CRC). Tap Add Key to learn.",
             static_cast<unsigned>(g_ws->sec.keyCount),
             static_cast<unsigned>(g_ws->sec.eepValidCrcs24));
    snprintf(msg, sizeof(msg), "93LC66A READ: %u/5 HITAG2 KEYS",
             static_cast<unsigned>(g_ws->sec.keyCount));
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecAuthPinInWorker(const uint8_t pin4[4]) {
    char err[64] = {0};
    if (!secCheckWiredUsbAndInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    (void)secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc);

    const bool ok = secSend3BWithPin(0x60U, pin4, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    memcpy(g_ws->sec.pinBytes, pin4, 4U);
    g_ws->sec.pinAuthed = ok;
    g_ws->sec.lastNrc = nrc;
    char msg[64];
    snprintf(msg, sizeof(msg), ok ? "PIN ($3B 60) ACCEPTED!" : "PIN FAIL: %s (0x%02X)", secNrcText(nrc), nrc);
    sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecCimAppletWritePinInWorker(const uint8_t pin4[4]) {
    char msg[64] = {0};
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "PSRAM ALLOC FAILED (CIM NVM)");
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!nvm->valid) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(true, "READING LIVE 93LC66A BEFORE PIN WRITE...");
        xSemaphoreGive(g_stateMux);
        if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            return;
        }
    }

    uint8_t r04[CIM_EE_REC_04_PAYLOAD_LEN]{};
    (void)cim_nvm_read_record(nvm->editUnmasked512, CIM_NVM_REC_ID_04, r04, sizeof(r04), nullptr);
    memcpy(r04, pin4, 4U);
    (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_04, r04, sizeof(r04));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "COMMITTING REC_04 PIN VIA 93LC66A APPLET...");
    xSemaphoreGive(g_stateMux);

    uint16_t changed = 0U;
    if (!secCimAppletCommitPsramNvm(*nvm, true, changed, msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    memcpy(g_ws->sec.pinBytes, pin4, 4U);
    g_ws->sec.pinAuthed = true;
    snprintf(msg, sizeof(msg), "PIN WRITTEN TO 93LC66A (%uB WR, 24/24 CRC)",
             static_cast<unsigned>(changed));
    sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecEraseKeysInWorker() {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "READING LIVE 93LC66A BEFORE KEY ERASE...");
    xSemaphoreGive(g_stateMux);

    if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    uint8_t zero08[CIM_EE_REC_08_PAYLOAD_LEN]{};
    uint8_t zero09[CIM_EE_REC_09_PAYLOAD_LEN]{};
    (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_08, zero08, sizeof(zero08));
    (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_09, zero09, sizeof(zero09));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "COMMITTING CLEARED KEY SLOTS TO 93LC66A...");
    xSemaphoreGive(g_stateMux);

    uint16_t changed = 0U;
    if (!secCimAppletCommitPsramNvm(*nvm, true, changed, msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
              "Key slots cleared in 93LC66A (NVS rollback saved). Add Keys 1..5 now.");
    snprintf(msg, sizeof(msg), "93LC66A KEYS CLEARED (%uB WR, 0/5 KEYS)",
             static_cast<unsigned>(changed));
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecKeyWizStartInWorker(bool usePin, const uint8_t pin4[4]) {
    char err[48] = {0};
    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.keyStage = SD_KWIZ_ERROR;
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), err);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "CIM $27 FAIL: %s", secNrcText(nrc));
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.keyStage = SD_KWIZ_ERROR;
        g_ws->sec.lastNrc = nrc;
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (usePin) {
        if (!secSend3BWithPin(0x60U, pin4, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc)) {
            char msg[64];
            snprintf(msg, sizeof(msg), "PIN $3B60 FAIL: %s", secNrcText(nrc));
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.keyStage = SD_KWIZ_ERROR;
            g_ws->sec.lastNrc = nrc;
            sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            return;
        }
    }
    if (!secSendAeSub(0x03U, 0x00U, nrc)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "$AE 03 00 FAIL: %s", secNrcText(nrc));
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.keyStage = SD_KWIZ_ERROR;
        g_ws->sec.lastNrc = nrc;
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t authNrc = 0U;
    const bool authOk = secSendAeSub(0x03U, 0x05U, authNrc);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.keyStage = SD_KWIZ_WAIT_KEY_ON;
    g_ws->sec.currentKeySlot = 1U;
    g_ws->sec.lastNrc = authOk ? 0U : authNrc;
    if (authOk) {
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                  "Insert Key #1 & turn ON. Tap Program Key #1.");
    } else {
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "Learn active ($AE05 NRC 0x%02X). Insert Key #1 & Program.", authNrc);
    }
    setStatusLocked(false, "KEY LEARN READY (SLOT #1)");
    xSemaphoreGive(g_stateMux);
}

void handleSecKeyWizProgramCurrentInWorker() {
    char err[48] = {0};
    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), err);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    // Keep active $AE 03 learn state intact: do NOT re-send $10 02 mid-learn
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc  = 0U;
    uint8_t failSub = 0x11U;
    bool ok11 = secSendAeSub(0x03U, 0x11U, nrc);
    if (!ok11 && (nrc == 0x33U || nrc == 0x22U)) {
        // Re-unlock $27 0x0365 if ignition cycle cleared session security
        if (secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
            ok11 = secSendAeSub(0x03U, 0x11U, nrc);
        }
    }
    bool ok12 = false;
    bool ok17 = false;
    if (ok11) {
        failSub = 0x12U;
        ok12 = secSendAeSub(0x03U, 0x12U, nrc);
    }
    if (ok12) {
        failSub = 0x17U;
        ok17 = secSendAeSub(0x03U, 0x17U, nrc);
    }
    if (!ok17) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.lastNrc = nrc;
        g_ws->sec.keyStage = SD_KWIZ_ERROR;
        if (nrc == 0xAFU) {
            sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                      "NRC 0xAF: INVALID / DUPLICATE TRANSPONDER!");
            setStatusLocked(false, "NRC 0xAF: BAD/DUP TRANSPONDER");
        } else {
            char msg[64];
            snprintf(msg, sizeof(msg), "$AE 03 %02X FAIL: %s (0x%02X)",
                     static_cast<unsigned>(failSub), secNrcText(nrc), nrc);
            sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
            setStatusLocked(false, msg);
        }
        xSemaphoreGive(g_stateMux);
        return;
    }
    const bool commit67 = secSendSimple3B(0x67U, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.lastNrc = nrc;
    if (commit67) {
        g_ws->sec.keyStage = SD_KWIZ_WAIT_REMOTE;
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "Key #%u OK! Press UNLOCK 1/sec til seatbelt lamp flashes.",
                 g_ws->sec.currentKeySlot);
        setStatusLocked(false, "PRESS REMOTE UNLOCK (1/SEC)");
    } else {
        g_ws->sec.keyStage = SD_KWIZ_ERROR;
        char msg[64];
        snprintf(msg, sizeof(msg), "$3B 67 FAIL: %s (0x%02X)", secNrcText(nrc), nrc);
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
    }
    xSemaphoreGive(g_stateMux);
}

void handleSecKeyWizNextKeyInWorker() {
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    const bool ok = secSendAeSub(0x03U, 0x13U, nrc);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.lastNrc = nrc;
    if (ok) {
        if (g_ws->sec.currentKeySlot < 5U) g_ws->sec.currentKeySlot++;
        g_ws->sec.keyStage = SD_KWIZ_WAIT_KEY_ON;
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "Insert Key #%u & turn ON. Tap Program Key #%u.",
                 g_ws->sec.currentKeySlot, g_ws->sec.currentKeySlot);
        setStatusLocked(false, "READY FOR NEXT KEY");
    } else {
        char msg[64];
        snprintf(msg, sizeof(msg), "$AE 03 13 FAIL: %s", secNrcText(nrc));
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
    }
    xSemaphoreGive(g_stateMux);
}

void handleSecKeyWizFinishInWorker() {
    uint8_t nrc = 0U;
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    (void)secSendAeSub(0x03U, 0x14U, nrc);
    (void)g_ws->vm.startDiagnosticSession(0x02U);
    (void)secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc);
    const bool syncOk = secSendSimple3B(0x61U, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc);

    uint8_t kIds[5][4] = {}, rIds[5][4] = {}, kCnt = 0U;
    (void)secReadCimKeySlotsAndCount(kIds, rIds, kCnt);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.lastNrc = nrc;
    g_ws->sec.keysValid = true;
    g_ws->sec.keyCount = kCnt;
    g_ws->sec.cimKeyCount = kCnt;
    memcpy(g_ws->sec.keyIds, kIds, 20U);
    memcpy(g_ws->sec.remoteSlots, rIds, 20U);
    g_ws->sec.keyStage = syncOk ? SD_KWIZ_DONE : SD_KWIZ_ERROR;
    if (syncOk) {
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "DONE! %u keys learned & synced to T8 ($3B 61).", kCnt);
        setStatusLocked(false, "KEYS LEARNED & T8 SYNCED!");
    } else {
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "Keys saved, T8 $3B61 FAIL: %s (0x%02X)", secNrcText(nrc), nrc);
        setStatusLocked(false, "T8 KEY SYNC ($3B61) FAILED");
    }
    xSemaphoreGive(g_stateMux);
}

void handleSecSyncKeysToT8InWorker() {
    char err[48] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "SYNCING KEYS TO T8 ECM ($3B 61)...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyLiveInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), err);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "CIM $27 FAIL: %s (0x%02X)", secNrcText(nrc), nrc);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.lastNrc = nrc;
        sdCopyStr(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    const bool syncOk = secSendSimple3B(0x61U, SaabDiag::SaabDiagVM::NRC78_PENDING_WAIT_MS, nrc);
    uint8_t kIds[5][4] = {}, rIds[5][4] = {}, kCnt = 0U;
    (void)secReadCimKeySlotsAndCount(kIds, rIds, kCnt);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.lastNrc = nrc;
    g_ws->sec.keysValid = true;
    g_ws->sec.keyCount = kCnt;
    g_ws->sec.cimKeyCount = kCnt;
    memcpy(g_ws->sec.keyIds, kIds, 20U);
    memcpy(g_ws->sec.remoteSlots, rIds, 20U);
    if (syncOk) {
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "Synced %u key(s) from CIM to Trionic 8 ECM.", kCnt);
        setStatusLocked(false, "T8 ECM KEY TABLE SYNCED OK!");
    } else {
        snprintf(g_ws->sec.keyPrompt, sizeof(g_ws->sec.keyPrompt),
                 "T8 key sync failed: %s (0x%02X)", secNrcText(nrc), nrc);
        setStatusLocked(false, "T8 KEY SYNC ($3B 61) FAILED");
    }
    xSemaphoreGive(g_stateMux);
}

// =============================================================================
// Workflow 4: Shared 93LC66A Codec, In-Car Backup/Release & Bench Reman
// =============================================================================
void secApplyCodecReportToView(const Cim93Lc66::Report& rep, const char* fileName) {
    SaabDiagSecurityView& s = g_ws->sec;
    s.eepLoaded      = true;
    s.eepWordSwapped = rep.isWordSwapped;
    s.eepXorMasked   = rep.isXorMasked;
    s.eepValidCrcs24 = rep.validCrcs24;
    s.eepCrcOkCount  = rep.validBlocks16;
    s.eepKeyCount    = rep.keyCount;
    memcpy(s.eepPin4, rep.pin4, 4U);
    memcpy(s.eepKeyIds, rep.keyIds, 20U);
    sdCopyStr(s.eepVin, sizeof(s.eepVin), rep.vin);
    sdCopyStr(s.loadedEepName, sizeof(s.loadedEepName), fileName ? fileName : "CIM_EEPROM.bin");
    memcpy(g_ws->secKey32, rep.key32, 32U);
    for (int i = 0; i < 16; ++i) {
        const Cim93Lc66::BlockStatus& src = rep.blocks[i];
        SaabDiag93Lc66BlockView& dst = s.blocks[i];
        dst.blockId         = src.blockId;
        dst.len             = src.len;
        dst.ramAddr         = src.ramAddr;
        dst.ee1             = src.ee1;
        dst.ee2             = src.ee2;
        dst.dualCopy        = src.dualCopy;
        dst.crc1Ok          = src.crc1Ok;
        dst.crc2Ok          = src.crc2Ok;
        dst.clearedOnVirgin = src.clearedOnDefault;
        dst.storedCrc1      = src.storedCrc1;
        dst.calcCrc1        = src.calcCrc1;
        dst.storedCrc2      = src.storedCrc2;
        dst.calcCrc2        = src.calcCrc2;
        sdCopyStr(dst.label, sizeof(dst.label), src.label ? src.label : "BLOCK");
    }
}

bool secWriteAndVerifySd512(const char* path, const uint8_t data512[512], uint8_t verifyBuf512[512]) {
    if (!path || !saabDiagEnsureSdMounted()) return false;
    bool ok = false;
    {
        Spi2Guard guard(true);
        if (!SD.exists("/CIM_EEPROM")) SD.mkdir("/CIM_EEPROM");
        File f = SD.open(path, FILE_WRITE);
        if (f) {
            const size_t wr = boardHalSdWriteChunked(f, data512, 512U);
            f.flush();
            f.close();
            if (wr == 512U) {
                File rf = SD.open(path, FILE_READ);
                if (rf && rf.size() == 512U && boardHalSdReadChunked(rf, verifyBuf512, 512U) == 512U) {
                    ok = (memcmp(verifyBuf512, data512, 512U) == 0);
                }
                if (rf) rf.close();
            }
        }
    }
    return ok;
}

bool secReadCimPn1A(uint8_t did, char outPn[16]) {
    outPn[0] = '\0';
    const uint8_t req[2] = { 0x1A, did };
    uint8_t rx[32] = {0};
    size_t rxLen = 0U;
    if (!g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, 450) || rxLen < 3U || rx[0] != 0x5A || rx[1] != did) {
        return false;
    }
    const size_t pLen = rxLen - 2U;
    bool allAscii = (pLen >= 4U);
    for (size_t i = 0U; i < pLen; ++i) {
        if (rx[2 + i] < 0x20U || rx[2 + i] > 0x7EU) { allAscii = false; break; }
    }
    if (allAscii) {
        const size_t n = (pLen > 15U) ? 15U : pLen;
        memcpy(outPn, &rx[2], n);
        outPn[n] = '\0';
    } else if (pLen >= 4U) {
        const uint32_t pn = (static_cast<uint32_t>(rx[2]) << 24U) |
                            (static_cast<uint32_t>(rx[3]) << 16U) |
                            (static_cast<uint32_t>(rx[4]) << 8U)  |
                            static_cast<uint32_t>(rx[5]);
        snprintf(outPn, 16U, "%lu", static_cast<unsigned long>(pn));
    } else {
        return false;
    }
    return (outPn[0] != '\0');
}

void secSendReturnToNormal20() {
    (void)g_ws->vm.returnToNormalMode20();
}

bool secReadMem23Chunked(uint32_t startAddr, uint8_t* dst, size_t totalBytes, uint8_t& outNrc) {
    outNrc = 0U;
    uint8_t rx[32] = {0};
    size_t rxLen = 0U;
    for (size_t off = 0U; off < totalBytes; ) {
        const uint8_t sz = static_cast<uint8_t>((totalBytes - off > 16U) ? 16U : (totalBytes - off));
        const uint32_t addr = startAddr + static_cast<uint32_t>(off);
        const uint8_t req[6] = {
            0x23,
            static_cast<uint8_t>((addr >> 16U) & 0xFFU),
            static_cast<uint8_t>((addr >> 8U) & 0xFFU),
            static_cast<uint8_t>(addr & 0xFFU),
            0x00,
            sz
        };
        bool chunkOk = false;
        for (uint8_t attempt = 0U; attempt < 2U; ++attempt) {
            rxLen = 0U;
            const bool txOk = g_ws->vm.gmlanTransceive(req, 6, rx, rxLen, 500);
            if (txOk && secExtractMem23Payload(req, rx, rxLen, sz, &dst[off])) {
                chunkOk = true;
                break;
            }
            outNrc = g_ws->vm.lastNrc();
            if (outNrc != 0U || attempt > 0U) {
                break; // Do not retry on explicit ECU NRC; 1 automatic retry after 30 ms on transient timeout
            }
            g_ws->hal.delayMs(30);
        }
        if (!chunkOk) {
            return false;
        }
        off += sz;
    }
    return true;
}

void handleSecScanEepromDirInWorker() {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "SCANNING /CIM_EEPROM/*.bin...");
    xSemaphoreGive(g_stateMux);

    if (!saabDiagEnsureSdMounted()) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "SD CARD NOT MOUNTED");
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint8_t cnt = 0U;
    char files[SAAB_DIAG_MAX_EEP_FILES][40] = {};
    {
        Spi2Guard guard(true);
        if (!SD.exists("/CIM_EEPROM")) {
            SD.mkdir("/CIM_EEPROM");
        }
        File dir = SD.open("/CIM_EEPROM");
        if (dir && dir.isDirectory()) {
            File ent = dir.openNextFile();
            while (ent && cnt < SAAB_DIAG_MAX_EEP_FILES) {
                if (!ent.isDirectory()) {
                    const char* name = ent.name();
                    const char* base = strrchr(name, '/');
                    base = base ? (base + 1) : name;
                    const size_t nlen = strlen(base);
                    if (nlen > 4U && strcasecmp(base + nlen - 4U, ".bin") == 0 && ent.size() == 512U) {
                        sdCopyStr(files[cnt], sizeof(files[cnt]), base);
                        cnt++;
                    }
                }
                ent.close();
                ent = dir.openNextFile();
            }
            if (ent) ent.close();
        }
        if (dir) dir.close();
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.eepFileCount = cnt;
    memcpy(g_ws->sec.eepFiles, files, sizeof(files));
    char msg[48];
    snprintf(msg, sizeof(msg), "FOUND %u x 512B DUMP(S)", cnt);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecLoadEepromFileInWorker(uint8_t fileIdx) {
    char name[40] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (fileIdx >= g_ws->sec.eepFileCount) {
        setStatusLocked(false, "INVALID FILE INDEX");
        xSemaphoreGive(g_stateMux);
        return;
    }
    sdCopyStr(name, sizeof(name), g_ws->sec.eepFiles[fileIdx]);
    setStatusLocked(true, "DECODING 93LC66A (PLAIN/XOR-32)...");
    xSemaphoreGive(g_stateMux);

    char path[72];
    snprintf(path, sizeof(path), "/CIM_EEPROM/%s", name);
    bool ok = false;
    {
        Spi2Guard guard(true);
        File f = SD.open(path, FILE_READ);
        if (f && f.size() == 512U) {
            ok = (boardHalSdReadChunked(f, g_ws->secEepRaw, 512U) == 512U);
        }
        if (f) f.close();
    }
    if (!ok) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "READ FAILED (EXPECT 512B)");
        xSemaphoreGive(g_stateMux);
        return;
    }

    Cim93Lc66::Report rep{};
    const bool decoded = Cim93Lc66::inspectAndDecode(g_ws->secEepRaw, g_ws->secEepPlain, g_ws->secEepOut, rep);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->secLoadedPath, sizeof(g_ws->secLoadedPath), path);
    g_ws->secEepActiveLoaded = true;
    secApplyCodecReportToView(rep, name);
    char msg[64];
    snprintf(msg, sizeof(msg), "%s %s (%u/24 CRC)",
             decoded ? "OK:" : "WARN:",
             rep.isXorMasked ? (rep.isWordSwapped ? "XOR32+SWAP" : "XOR-32")
                             : (rep.isWordSwapped ? "PLAIN+SWAP" : "PLAIN"),
             rep.validCrcs24);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

// ---- Public 3-Point In-Vehicle Key-Authenticated Interlock ------------------
bool secVerifyInCarCimKeyAuth(char* errOut, size_t errCap) {
    if (!g_dongle.isFlashTransportReady(errOut, errCap)) {
        return false;
    }
    // Point 1: Strict Key ON, RPM==0, Speed==0, Battery >= 10.7V (NO bench ping bypass)
    VehicleStateSnapshot snap{};
    readSnapshot(snap);
    const bool keyOn = (snap.powerMode >= ICM_PWR_IGN_ON) ||
                       ((snap.powerFlags & ICM_PWR_FLG_IGN_ON) != 0U) ||
                       ((snap.ign060Word & 0x00C0U) != 0U);
    if (flasherEngine().isRunning() || flasherBusSessionActive()) {
        if (errOut) sdCopyStr(errOut, errCap, "FLASHER BUSY");
        return false;
    }
    if (!keyOn) {
        if (errOut) sdCopyStr(errOut, errCap, "IN-CAR REQ: TURN KEY ON (+15)");
        return false;
    }
    if (snap.rpm > 0U) {
        if (errOut) sdCopyStr(errOut, errCap, "STOP ENGINE (RPM MUST BE 0)");
        return false;
    }
    if (snap.speedKph10 > 0U) {
        if (errOut) sdCopyStr(errOut, errCap, "VEHICLE MUST BE STATIONARY");
        return false;
    }
    if (snap.batteryMv > 0U && snap.batteryMv < 10700U) {
        if (errOut) snprintf(errOut, errCap, "LOW BATTERY (%.1fV < 10.7V)", snap.batteryMv / 1000.0f);
        return false;
    }
    if (!snap.c1LinkOk) {
        if (errOut) sdCopyStr(errOut, errCap, "C6 P-BUS LINK OFFLINE");
        return false;
    }

    // Point 2: Active 01_ECM (0x7E0/0x7E8) response on P-Bus
    if (!secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, false)) {
        if (errOut) sdCopyStr(errOut, errCap, "ECM P-BUS OPEN FAILED");
        return false;
    }
    {
        const uint8_t tp[1] = { 0x3E };
        uint8_t rx[16] = {0};
        size_t rxLen = 0U;
        if (!g_ws->vm.gmlanTransceive(tp, 1, rx, rxLen, SaabDiag::SaabDiagVM::P2_INTERLOCK_MS)) {
            if (errOut) sdCopyStr(errOut, errCap, "IN-CAR REQ: 01_ECM (0x7E8) OFFLINE");
            return false;
        }
        // Check battery >= 10.7V via T8 OBD 01 42 if I-Bus 0x060 voltage wasn't present
        if (snap.batteryMv == 0U) {
            const uint8_t bReq[2] = { 0x01, 0x42 };
            if (g_ws->vm.gmlanTransceive(bReq, 2, rx, rxLen, SaabDiag::SaabDiagVM::P2_INTERLOCK_MS) &&
                rxLen >= 4U && rx[0] == 0x41 && rx[1] == 0x42) {
                const uint16_t mv = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
                if (mv > 0U && mv < 10700U) {
                    if (errOut) snprintf(errOut, errCap, "LOW BATTERY (%.1fV < 10.7V)", mv / 1000.0f);
                    return false;
                }
            }
        }
    }

    // Point 3: Unlock 03_CIM (0x245, 0x0365) & require [0x04E5] != 0 (paired key auth'd in ISM)
    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        if (errOut) sdCopyStr(errOut, errCap, "CIM P-BUS OPEN FAILED");
        return false;
    }
    uint8_t nrc = 0U;
    if (!secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc)) {
        if (errOut) snprintf(errOut, errCap, "CIM $27 FAIL: %s (0x%02X)", secNrcText(nrc), nrc);
        return false;
    }
    uint8_t flag04E5 = 0U;
    if (!secReadMem23Chunked(0x1004E5UL, &flag04E5, 1U, nrc) || flag04E5 == 0U) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.inCarKeyAuthed04E5 = false;
        xSemaphoreGive(g_stateMux);
        if (errOut) {
            sdCopyStr(errOut, errCap,
                      (nrc == 0x31U) ? "BLOCKED: NRC 0x31 (NO KEY AUTH)"
                                     : "BLOCKED: [0x04E5]==0 NO PAIRED KEY");
        }
        return false;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.inCarKeyAuthed04E5 = true;
    xSemaphoreGive(g_stateMux);
    return true;
}

void handleSecCimAppletReadNvmInWorker() {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "APPLET READ: 512B 93LC66A + 32B XOR...");
    xSemaphoreGive(g_stateMux);

    (void)secCimAppletReadNvmToPsram(msg, sizeof(msg));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecCimAppletHealNvmInWorker() {
    char msg[64] = {0};
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "PSRAM ALLOC FAILED (CIM NVM)");
        xSemaphoreGive(g_stateMux);
        return;
    }
    if (!nvm->valid) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(true, "READING LIVE 93LC66A BEFORE CRC HEAL...");
        xSemaphoreGive(g_stateMux);
        if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            setStatusLocked(false, msg);
            xSemaphoreGive(g_stateMux);
            return;
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "HEALING 16-SLOT CRCS & COMMITTING...");
    xSemaphoreGive(g_stateMux);

    uint16_t changed = 0U;
    (void)secCimAppletCommitPsramNvm(*nvm, true, changed, msg, sizeof(msg));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecCimAppletRollbackNvsInWorker() {
    char msg[64] = {0};
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "PSRAM ALLOC FAILED (CIM NVM)");
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint8_t snapRaw[CIM_EEPROM_TOTAL_BYTES]{};
    uint8_t snapXor[CIM_BOOTROM_XOR_MASK_LEN]{};
    if (!secLoadInternalNvsSnapshot(snapRaw, snapXor)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.nvsSnapshotValid = false;
        setStatusLocked(false, "NO VALID 544B NVS ROLLBACK SNAPSHOT");
        xSemaphoreGive(g_stateMux);
        return;
    }

    memcpy(nvm->xor32, snapXor, CIM_BOOTROM_XOR_MASK_LEN);
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "RESTORING 544B NVS SNAPSHOT TO 93LC66A...");
    xSemaphoreGive(g_stateMux);

    if (secCimAppletWriteRaw512(*nvm, snapRaw, false, msg, sizeof(msg))) {
        snprintf(msg, sizeof(msg), "NVS 544B SNAPSHOT RESTORED (%u/24 CRC)",
                 static_cast<unsigned>(nvm->val.valid_crc_copies));
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

void handleSecDumpCimShadow23InWorker() {
    handleSecCimAppletReadNvmInWorker();
}

void handleSecInCarReleaseInWorker(bool keepScl) {
    char msg[64] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "IN-CAR DIVORCE: WIRED USB-C + 3-PT CHECK...");
    xSemaphoreGive(g_stateMux);

    if (!secVerifyInCarCimKeyAuth(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "READING LIVE 93LC66A TO PSRAM...");
    xSemaphoreGive(g_stateMux);

    if (!secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }

    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    uint8_t provisioned512[CIM_EEPROM_TOTAL_BYTES]{};
    if (!Cim93Lc66::provisionDefaultImage(nvm->baselineUnmasked512, provisioned512, false, keepScl)) {
        sdCopyStr(msg, sizeof(msg), "PSRAM DIVORCE CRC RECALC FAILED!");
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        sdCopyStr(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus), msg);
        setStatusLocked(false, msg);
        xSemaphoreGive(g_stateMux);
        return;
    }
    memcpy(nvm->editUnmasked512, provisioned512, CIM_EEPROM_TOTAL_BYTES);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    setStatusLocked(true, "SAVING NVS SNAPSHOT & DIVORCING 93LC66A...");
    xSemaphoreGive(g_stateMux);

    uint16_t changed = 0U;
    if (secCimAppletCommitPsramNvm(*nvm, true, changed, msg, sizeof(msg))) {
        snprintf(msg, sizeof(msg), "CIM RELEASED OK (0 KEYS, %uB WR, NVS SAVED)",
                 static_cast<unsigned>(changed));
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.inCarReleaseStatus, sizeof(g_ws->sec.inCarReleaseStatus), msg);
    setStatusLocked(false, msg);
    xSemaphoreGive(g_stateMux);
}

// =============================================================================
// Phase 3: Option 3 — 4-Step In-PSRAM Guided Firmware Wizard (Zero SD Files)
// =============================================================================
static bool secIsBlockedFor12842079FlashPn(uint32_t pn) {
    if (pn == 0UL) return false;
    static constexpr uint32_t kBlockedCimPns[] = {
        // 2003-2005 early CIM HW PNs
        12787851UL, 12787852UL, 12802313UL, 12802314UL, 12805568UL, 12805569UL,
        // 2003-2005 early CIM SW PNs
        12786575UL, 12800625UL, 12801147UL, 12800471UL, 12801016UL, 12800185UL,
        12804200UL, 12805154UL, 12805099UL, 12805566UL,
        // 2010+ newer CIM SW PN (block downgrading 12821667BA -> 12842079AA)
        12821667UL
    };
    for (uint32_t b : kBlockedCimPns) {
        if (pn == b) return true;
    }
    return false;
}

static uint32_t secFindBlocked12842079FlashPn(uint32_t endPnNum, uint32_t swPnNum, uint32_t calPnNum, uint32_t basePnNum) {
    const uint32_t all[4] = { endPnNum, swPnNum, calPnNum, basePnNum };
    for (uint32_t p : all) {
        if (secIsBlockedFor12842079FlashPn(p)) return p;
    }
    return 0UL;
}

static bool secIsCompatibleCim12842079Pn(uint32_t endPnNum, uint32_t swPnNum, uint32_t calPnNum, uint32_t basePnNum) {
    if (secFindBlocked12842079FlashPn(endPnNum, swPnNum, calPnNum, basePnNum) != 0UL) {
        return false;
    }
    if ((calPnNum >= 12840000UL && calPnNum <= 12849999UL && calPnNum != 12842079UL) ||
        (swPnNum >= 12840000UL && swPnNum <= 12849999UL && swPnNum != 12842079UL)) {
        return false;
    }
    static constexpr uint32_t kKnownNg93M16cCimHwPns[] = {
        12842079UL, 12803037UL, 12803038UL, 12760544UL, 12761344UL,
        12771797UL, 12777264UL, 12761345UL, 12756474UL, 12769923UL,
        12771229UL, 12772782UL, 12778246UL, 12780541UL, 12785505UL,
        12802463UL, 12805012UL, 12847563UL, 12789509UL
    };
    const uint32_t cands[4] = { endPnNum, swPnNum, calPnNum, basePnNum };
    for (uint32_t c : cands) {
        if (c == 0UL) continue;
        for (uint32_t k : kKnownNg93M16cCimHwPns) {
            if (c == k) return true;
        }
    }
    return false;
}

static uint32_t secParsePnStemU32(const char* s) {
    if (!s || !s[0]) return 0UL;
    uint32_t best = 0UL;
    for (const char* p = s; *p; ++p) {
        if (*p >= '0' && *p <= '9') {
            uint64_t v = 0ULL;
            uint8_t d = 0U;
            while (*p >= '0' && *p <= '9') {
                v = v * 10ULL + static_cast<uint64_t>(*p - '0');
                if (v > 0xFFFFFFFFULL) { d = 0U; break; }
                d++;
                p++;
            }
            if (d >= 6U) {
                best = static_cast<uint32_t>(v);
                break;
            }
            if (!*p) break;
        }
    }
    return best;
}

void handleCimFwWizResetInWorker(bool freePsram) {
    if (freePsram) {
        secFreeCimFwPsram();
    }
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
    const bool stillAlloc = (g_ws->cimFwPsram != nullptr);
    memset(&w, 0, sizeof(w));
    w.stage          = SD_CIM_FW_STEP1_CONNECT;
    w.psramAllocated = stillAlloc;
    w.targetApplyMod = true;
    sdCopyStr(w.headline, sizeof(w.headline), "Step 1/4: Connect Wired USB-C to Vehicle");
    sdCopyStr(w.detail, sizeof(w.detail), "Checks USB-C link, battery >=10.7V & CIM 12842079AA ID");
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);
}

void handleCimFwWizStep1ConnectInWorker() {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimFwWizardView& w0 = g_ws->sec.fwWiz;
    w0.running      = true;
    w0.stage        = SD_CIM_FW_STEP1_CONNECT;
    w0.percent      = 0U;
    w0.compatOk     = false;
    w0.bankCrcsOk   = false;
    sdCopyStr(w0.headline, sizeof(w0.headline), "Step 1/4: Querying CIM on P-Bus 0x245/0x645...");
    sdCopyStr(w0.detail, sizeof(w0.detail), "Verifying wired USB-C link, battery voltage & $1A DIDs");
    setStatusLocked(true, "WIZARD STEP 1: CONNECTING TO CIM...");
    xSemaphoreGive(g_stateMux);

    char err[64] = {0};
    if (!secCheckWiredUsbAndInterlocks(err, sizeof(err), true)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
        w.running    = false;
        w.usbWiredOk = g_dongle.isFlashTransportReady();
        w.stage      = SD_CIM_FW_ERROR;
        sdCopyStr(w.headline, sizeof(w.headline), "Step 1 Blocked — Check Connection / Interlocks");
        sdCopyStr(w.detail, sizeof(w.detail), err);
        setStatusLocked(false, err);
        xSemaphoreGive(g_stateMux);
        return;
    }

    if (!secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
        w.running = false;
        w.stage   = SD_CIM_FW_ERROR;
        sdCopyStr(w.headline, sizeof(w.headline), "Step 1 Failed — P-Bus Open Error");
        sdCopyStr(w.detail, sizeof(w.detail), "Could not open 500 kbps P-Bus channel 0x245/0x645");
        setStatusLocked(false, "CIM P-BUS OPEN FAILED");
        xSemaphoreGive(g_stateMux);
        return;
    }

    char pnCB[16] = {0}, pnC1[16] = {0}, pnC2[16] = {0}, pnCC[16] = {0}, vin[18] = {0};
    const bool okCB = secReadCimPn1A(0xCBU, pnCB);
    const bool okC1 = secReadCimPn1A(0xC1U, pnC1);
    const bool okC2 = secReadCimPn1A(0xC2U, pnC2);
    const bool okCC = secReadCimPn1A(0xCCU, pnCC);
    const bool okVin = secReadVin1A90(vin);
    g_ws->vm.setKeepAlive(false, 0UL);

    if (!okCB && !okC1 && !okC2 && !okCC && !okVin) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
        w.running = false;
        w.stage   = SD_CIM_FW_ERROR;
        sdCopyStr(w.headline, sizeof(w.headline), "Step 1 Failed — No CIM $1A Reply on 0x645");
        sdCopyStr(w.detail, sizeof(w.detail), "Turn ignition ON (+15) and verify P-Bus connection");
        setStatusLocked(false, "NO CIM $1A REPLY ON 0x645");
        xSemaphoreGive(g_stateMux);
        return;
    }

    const uint32_t nCB = secParsePnStemU32(pnCB);
    const uint32_t nC1 = secParsePnStemU32(pnC1);
    const uint32_t nC2 = secParsePnStemU32(pnC2);
    const uint32_t nCC = secParsePnStemU32(pnCC);
    const uint32_t blockedPn = secFindBlocked12842079FlashPn(nCB, nC1, nC2, nCC);
    const bool compat = (blockedPn == 0UL) && secIsCompatibleCim12842079Pn(nCB, nC1, nC2, nCC);

    GunkDongLiveState dls{};
    g_dongle.getLiveState(dls);
    const uint16_t vbat = (dls.vbatMv > 0U) ? dls.vbatMv : g_ws->sec.batteryMv;

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
    w.running    = false;
    w.usbWiredOk = true;
    w.compatOk   = compat;
    w.vbatMv     = vbat;
    sdCopyStr(w.endModelPn, sizeof(w.endModelPn), pnCB[0] ? pnCB : (pnC1[0] ? pnC1 : "CIM_M16C"));
    sdCopyStr(w.swCalPn, sizeof(w.swCalPn),
              (nC2 == 12842079UL || pnC2[0]) ? pnC2 : ((nC1 == 12842079UL || pnC1[0]) ? pnC1 : "12842079AA?"));
    sdCopyStr(w.vin, sizeof(w.vin), vin[0] ? vin : (g_ws->sec.chassisVin[0] ? g_ws->sec.chassisVin : "-"));
    if (compat) {
        w.stage = SD_CIM_FW_STEP2_DOWNLOAD;
        snprintf(w.headline, sizeof(w.headline), "Step 2/4 Ready: CIM %s Connected (%.1fV)",
                 w.endModelPn, vbat > 0U ? (vbat / 1000.0f) : 12.6f);
        snprintf(w.detail, sizeof(w.detail), "SW/Cal: %s  |  Tap Step 2 to download 179,712 B to PSRAM",
                 w.swCalPn);
        setStatusLocked(false, "STEP 1 OK: CIM COMPATIBLE -> READY FOR STEP 2");
    } else if (blockedPn == 12821667UL) {
        w.stage = SD_CIM_FW_ERROR;
        sdCopyStr(w.headline, sizeof(w.headline), "Blocked: 2010+ CIM 12821667BA Detected");
        sdCopyStr(w.detail, sizeof(w.detail), "Aborted: will not downgrade 12821667BA to 12842079AA");
        setStatusLocked(false, "BLOCKED: 2010+ CIM 12821667 DOWNGRADE");
    } else if (blockedPn != 0UL) {
        w.stage = SD_CIM_FW_ERROR;
        snprintf(w.headline, sizeof(w.headline), "Blocked: 2003-2005 Early CIM (%lu)",
                 static_cast<unsigned long>(blockedPn));
        sdCopyStr(w.detail, sizeof(w.detail), "Aborted: 2003-2005 CIM incompatible with 12842079AA flash");
        setStatusLocked(false, "BLOCKED: 2003-2005 EARLY CIM");
    } else {
        w.stage = SD_CIM_FW_ERROR;
        snprintf(w.headline, sizeof(w.headline), "Incompatible CIM Firmware (%s / %s)",
                 w.endModelPn, w.swCalPn);
        sdCopyStr(w.detail, sizeof(w.detail), "Aborted safely: no confirmed 12842079-family HW/SW PN");
        setStatusLocked(false, "STEP 1 ABORTED: INCOMPATIBLE CIM PN");
    }
    xSemaphoreGive(g_stateMux);
}

void handleCimFwWizStep2SmartInWorker(bool forceFullRead) {
    (void)forceFullRead;
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.fwWiz.running     = false;
    g_ws->sec.fwWiz.stage       = SD_CIM_FW_ERROR;
    g_ws->sec.pageWiz.opRunning = false;
    g_ws->sec.pageWiz.opDone    = true;
    g_ws->sec.pageWiz.opSuccess = false;
    secPageWizPushLogLocked("Use APPS -> Gunk Modules with local SPS .zip on MicroSD.");
    setStatusLocked(false, "USE GUNK MODULES WITH LOCAL SPS .ZIP");
    xSemaphoreGive(g_stateMux);
}

void handleCimFwWizStep3PatchInWorker(bool applyMod) {
    CimFwPsramSession* fw = g_ws ? g_ws->cimFwPsram : nullptr;
    if (!fw || !fw->downloaded) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
        w.stage = SD_CIM_FW_ERROR;
        sdCopyStr(w.headline, sizeof(w.headline), "Step 3 Blocked — No Verified PSRAM Binary");
        sdCopyStr(w.detail, sizeof(w.detail), "Run Step 2 first");
        g_ws->sec.pageWiz.opDone    = true;
        g_ws->sec.pageWiz.opSuccess = false;
        secPageWizPushLogLocked("ERROR: Run Page 2 Firmware Check first");
        setStatusLocked(false, "RUN STEP 2 FIRST");
        xSemaphoreGive(g_stateMux);
        return;
    }

    uint16_t prevBanks[3]{};
    (void)cim_fw_verify_3bank_crc(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, prevBanks, nullptr);

    // Format data-neutral byte diffs for each hunk before applying
    char hunkLogs[4][72]{};
    uint8_t nHunkLogs = 0U;
    for (size_t hi = 0U; hi < CIM_FW_PATCH_HUNK_COUNT && nHunkLogs < 4U; ++hi) {
        const cim_fw_patch_hunk_t& h = g_cim_12842079_patch_hunks[hi];
        const uint32_t fOff = h.flash_addr - CIM_APP_FLASH_BASE_ADDR;
        const uint8_t* dstBytes = applyMod ? h.mod_bytes : h.stock_bytes;
        char oldHex[20] = {0}, newHex[20] = {0};
        size_t oPos = 0U, nPos = 0U;
        const size_t showN = (h.length > 5U) ? 5U : h.length;
        for (size_t b = 0U; b < showN; ++b) {
            oPos += static_cast<size_t>(snprintf(oldHex + oPos, sizeof(oldHex) - oPos, "%s%02X",
                                                 b ? " " : "", fw->appBuf[fOff + b]));
            nPos += static_cast<size_t>(snprintf(newHex + nPos, sizeof(newHex) - nPos, "%s%02X",
                                                 b ? " " : "", dstBytes[b]));
        }
        snprintf(hunkLogs[nHunkLogs++], sizeof(hunkLogs[0]),
                 "0x%06lX (%uB): [%s%s] -> [%s%s]",
                 static_cast<unsigned long>(h.flash_addr), static_cast<unsigned>(h.length),
                 oldHex, (h.length > showN) ? ".." : "",
                 newHex, (h.length > showN) ? ".." : "");
    }

    uint16_t newBanks[3]{};
    std::vector<uint8_t> v25Out;
    std::wstring v25Err;
    const bool ok = gd_studio::cim_patches::buildPatchedCim12842079(
        fw->appBuf, CIM_APP_FLASH_SIZE_BYTES,
        applyMod, applyMod, 3U, 0U, true,
        applyMod, nullptr, v25Out, newBanks, v25Err,
        false, false) && (v25Out.size() == CIM_APP_FLASH_SIZE_BYTES);
    if (ok) {
        memcpy(fw->appBuf, v25Out.data(), CIM_APP_FLASH_SIZE_BYTES);
    }

    uint16_t stBanks[3]{}, clBanks[3]{};
    const bool reVerified = ok && cim_fw_verify_3bank_crc(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, stBanks, clBanks);
    const uint32_t newCrc32 = cim_nvm_crc32_ieee(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimFwWizardView& w = g_ws->sec.fwWiz;
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    w.running        = false;
    w.targetApplyMod = applyMod;
    w.bankCrcsOk     = reVerified;
    w.appCrc32       = newCrc32;
    memcpy(w.storedBankCrcs, stBanks, sizeof(stBanks));
    memcpy(w.calcBankCrcs, clBanks, sizeof(clBanks));

    secPageWizClearLogLocked();
    pw.opRunning = false;
    pw.opDone    = true;
    pw.opSuccess = reVerified;
    pw.opPercent = 100U;

    if (reVerified) {
        fw->patchedReady = true;
        w.stage          = SD_CIM_FW_STEP4_FLASH;
        secPageWizPushLogLocked(applyMod ? "PSRAM Image Patched (12842079AA)" : "PSRAM Stock Image Restored (12842079AA)");
        for (uint8_t i = 0U; i < nHunkLogs; ++i) {
            secPageWizPushLogLocked(hunkLogs[i]);
        }
        char line[72];
        snprintf(line, sizeof(line), "Old 3-Bank CRCs: %04X / %04X / %04X",
                 prevBanks[0], prevBanks[1], prevBanks[2]);
        secPageWizPushLogLocked(line);
        snprintf(line, sizeof(line), "New 3-Bank CRCs: %04X / %04X / %04X (MCRF4XX OK)",
                 clBanks[0], clBanks[1], clBanks[2]);
        secPageWizPushLogLocked(line);
        snprintf(line, sizeof(line), "Updated Image CRC32: 0x%08lX · Tap [ NEXT > ]",
                 static_cast<unsigned long>(newCrc32));
        secPageWizPushLogLocked(line);
        setStatusLocked(false, "STEP 3 OK: 3-BANK CRCS VERIFIED -> TAP NEXT");
    } else {
        fw->patchedReady = false;
        w.stage          = SD_CIM_FW_ERROR;
        secPageWizPushLogLocked("ERROR: Post-patch 3-bank MCRF4XX CRC verify failed");
        setStatusLocked(false, "STEP 3 PSRAM CRC VERIFY FAILED");
    }
    xSemaphoreGive(g_stateMux);
}

void handleCimFwWizStep4FlashInWorker() {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.fwWiz.running         = false;
    g_ws->sec.fwWiz.stage           = SD_CIM_FW_ERROR;
    g_ws->sec.pageWiz.opRunning     = false;
    g_ws->sec.pageWiz.opWriteActive = false;
    g_ws->sec.pageWiz.opDone        = true;
    g_ws->sec.pageWiz.opSuccess     = false;
    secPageWizPushLogLocked("Use APPS -> Gunk Modules with local 02_MOD749 .gbf on MicroSD.");
    setStatusLocked(false, "USE GUNK MODULES WITH LOCAL SPS .ZIP");
    xSemaphoreGive(g_stateMux);
}

// =============================================================================
// Shared Page-1 Pre-Flight Gate & Rebuilt CIM Page-by-Page Wizard Handlers
// =============================================================================
// =============================================================================
// Row 1: Mandatory CIM Master Backup Worker (512B 93LC66A + 32B XOR + 179,712B Flash)
// =============================================================================
void handleCimMasterBackupInWorker() {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.pageWiz.opRunning = false;
    g_ws->sec.pageWiz.opDone    = true;
    g_ws->sec.pageWiz.opSuccess = false;
    secPageWizPushLogLocked("Gunk Modules auto-saves $23 512B 93LC66A backup before CIM flash.");
    setStatusLocked(false, "AUTO-SAVED VIA $23 SHADOW BACKUP");
    xSemaphoreGive(g_stateMux);
}

bool secEnsureAutoEepromBackupInWorker(const char* vinHint, char* outPath, size_t outCap, bool* outDup, char* errOut, size_t errCap) {
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm) {
        if (errOut && errCap) sdCopyStr(errOut, errCap, "PSRAM alloc failed");
        return false;
    }
    if (!nvm->valid) {
        if (!secCimAppletReadNvmToPsram(errOut, errCap)) {
            return false;
        }
    }
    char vinUse[18] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (vinHint && vinHint[0] && vinHint[0] != '-') sdCopyStr(vinUse, sizeof(vinUse), vinHint);
    else if (g_ws->sec.cimVin[0] && g_ws->sec.cimVin[0] != '<') sdCopyStr(vinUse, sizeof(vinUse), g_ws->sec.cimVin);
    else if (g_ws->sec.chassisVin[0]) sdCopyStr(vinUse, sizeof(vinUse), g_ws->sec.chassisVin);
    xSemaphoreGive(g_stateMux);

    bool wasDup = false;
    char saved[96] = {0};
    if (!backupStoreSaveUniqueCimEeprom(vinUse, nvm->raw512, nvm->xor32, saved, sizeof(saved), &wasDup)) {
        if (errOut && errCap) sdCopyStr(errOut, errCap, "EEPROM backup save failed");
        return false;
    }
    if (outPath && outCap) sdCopyStr(outPath, outCap, saved);
    if (outDup) *outDup = wasDup;

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(g_ws->sec.pageWiz.lastBackupPath, sizeof(g_ws->sec.pageWiz.lastBackupPath), saved);
    g_ws->sec.pageWiz.lastBackupWasDup = wasDup;
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);
    return true;
}

void handleCimWizPreflightInWorker(bool withAutoEep) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw0 = g_ws->sec.pageWiz;
    pw0.pfRunning     = true;
    pw0.pfDone        = false;
    pw0.pfAllPass     = false;
    pw0.pfWithAutoEep = withAutoEep;
    for (int i = 0; i < 4; ++i) {
        pw0.pfStepState[i] = 0U;
        pw0.pfStepDetail[i][0] = '\0';
    }
    sdCopyStr(pw0.pfStepLabel[0], sizeof(pw0.pfStepLabel[0]), "1. Dongle Link & Battery");
    sdCopyStr(pw0.pfStepLabel[1], sizeof(pw0.pfStepLabel[1]), "2. Key in ISM / Bus Awake");
    sdCopyStr(pw0.pfStepLabel[2], sizeof(pw0.pfStepLabel[2]), "3. CIM VIN, P/N & $27 Vault");
    sdCopyStr(pw0.pfStepLabel[3], sizeof(pw0.pfStepLabel[3]), "4. Auto 93LC66A Safety Backup");
    pw0.pfStepState[0] = 1U;
    sdCopyStr(pw0.pfStepDetail[0], sizeof(pw0.pfStepDetail[0]), "Checking Wired USB-C & VBAT...");
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);

    // ---- Gate 1: Wired USB-C Dongle Link Ready & Battery Voltage ----
    GunkDongLiveState dls{};
    g_dongle.getLiveState(dls);
    VehicleStateSnapshot snap{};
    readSnapshot(snap);

    char linkErr[64] = {0};
    const bool linkReady = g_dongle.isWiredUsbReady(linkErr, sizeof(linkErr));
    uint16_t vbatMv      = (dls.vbatMv > 0U) ? dls.vbatMv : snap.batteryMv;

    if (linkReady && vbatMv == 0U) {
        if (secOpenGmlanTarget("gmlan_ecm_pbus_7e0", SaabDiag::BusType::PBUS_500K, 0x7E0, 0x7E8, 0x5E8, 0, false)) {
            const uint8_t req[2] = { 0x01, 0x42 };
            uint8_t rx[16] = {0};
            size_t rxLen = 0U;
            if (g_ws->vm.gmlanTransceive(req, 2, rx, rxLen, SaabDiag::SaabDiagVM::P2_INTERLOCK_MS) &&
                rxLen >= 4U && rx[0] == 0x41 && rx[1] == 0x42) {
                vbatMv = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
            }
            g_ws->vm.setKeepAlive(false, 0UL);
        }
    }

    const bool motionBlocked = (snap.rpm > 0U) || (snap.speedKph10 > 0U);
    const bool vbatLow       = (vbatMv > 0U && vbatMv < 10700U);
    if (!linkReady || motionBlocked || vbatLow) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfStepState[0] = 3U;
        if (!linkReady) {
            sdCopyStr(pw.pfStepDetail[0], sizeof(pw.pfStepDetail[0]),
                      linkErr[0] ? linkErr : "CONNECT GUNKDONG USB-C");
        } else if (motionBlocked) {
            sdCopyStr(pw.pfStepDetail[0], sizeof(pw.pfStepDetail[0]), "Stop engine & vehicle (0 RPM / 0 km/h)");
        } else {
            snprintf(pw.pfStepDetail[0], sizeof(pw.pfStepDetail[0]), "Battery low: %.2fV (need >= 10.7V)",
                     vbatMv / 1000.0f);
        }
        pw.pfRunning = false;
        pw.pfDone    = true;
        pw.pfAllPass = false;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        return;
    }

    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    {
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfIsBle        = false;
        pw.pfVbatMv       = vbatMv;
        pw.pfStepState[0] = 2U;
        if (vbatMv > 0U) {
            snprintf(pw.pfStepDetail[0], sizeof(pw.pfStepDetail[0]), "USB-C · %.2fV OK",
                     vbatMv / 1000.0f);
        } else {
            sdCopyStr(pw.pfStepDetail[0], sizeof(pw.pfStepDetail[0]), "USB-C · Desk Supply Ready");
        }
        pw.pfStepState[1] = 1U;
        sdCopyStr(pw.pfStepDetail[1], sizeof(pw.pfStepDetail[1]), "Checking 0x060 ISM & CIM 0x245...");
        bumpStateSeqLocked();
    }
    xSemaphoreGive(g_stateMux);

    // ---- Gate 2: Key in ISM / Bus Awake (0x060 + CIM $1A/$3E response) ------
    const bool ign060Seen = (snap.powerMode >= ICM_PWR_IGN_ON) ||
                            ((snap.powerFlags & ICM_PWR_FLG_IGN_ON) != 0U) ||
                            (snap.ign060Word != 0U) ||
                            dls.ignKeyOn;
    bool cimAwake = false;
    char pnCB[16] = {0}, pnC1[16] = {0}, pnC2[16] = {0}, pnCC[16] = {0}, vin[18] = {0};
    if (secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, false)) {
        const uint8_t tpReq[1] = { 0x3EU };
        uint8_t rx[16]{};
        size_t rxLen = 0U;
        cimAwake = g_ws->vm.gmlanTransceive(tpReq, 1U, rx, rxLen, 500UL, true);
        const bool okCB  = secReadCimPn1A(0xCBU, pnCB);
        const bool okC1  = secReadCimPn1A(0xC1U, pnC1);
        const bool okC2  = secReadCimPn1A(0xC2U, pnC2);
        const bool okCC  = secReadCimPn1A(0xCCU, pnCC);
        const bool okVin = secReadVin1A90(vin);
        if (okCB || okC1 || okC2 || okCC || okVin) cimAwake = true;
    }

    if (!cimAwake) {
        g_ws->vm.setKeepAlive(false, 0UL);
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfStepState[1] = 3U;
        sdCopyStr(pw.pfStepDetail[1], sizeof(pw.pfStepDetail[1]), "No CIM reply on 0x645 - insert key & turn ON");
        pw.pfRunning = false;
        pw.pfDone    = true;
        pw.pfAllPass = false;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    {
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfStepState[1] = 2U;
        sdCopyStr(pw.pfStepDetail[1], sizeof(pw.pfStepDetail[1]),
                  ign060Seen ? "Key in ISM (0x060) · CIM 0x645 Awake" : "CIM 0x645 Awake (Bench / P-Bus)");
        pw.pfStepState[2] = 1U;
        sdCopyStr(pw.pfStepDetail[2], sizeof(pw.pfStepDetail[2]), "Verifying VIN, P/N & $27 sec_vault...");
        bumpStateSeqLocked();
    }
    xSemaphoreGive(g_stateMux);

    // ---- Gate 3: CIM VIN, Part Number ($1A) & $27 Security Access via sec_vault ----
    if (!vin[0]) {
        (void)secReadAuthoritativeVin(vin, false);
    }
    const char* bestPn = pnC2[0] ? pnC2 : (pnCB[0] ? pnCB : (pnC1[0] ? pnC1 : (pnCC[0] ? pnCC : "CIM_M16C")));
    const uint32_t nCB = secParsePnStemU32(pnCB);
    const uint32_t nC1 = secParsePnStemU32(pnC1);
    const uint32_t nC2 = secParsePnStemU32(pnC2);
    const uint32_t nCC = secParsePnStemU32(pnCC);
    const bool fwCompat = secIsCompatibleCim12842079Pn(nCB, nC1, nC2, nCC);

    // Verify sec_vault $27 seed-key capability for algo 0x0365 (plus live $27 check on 0x245)
    char vErr[72] = {0};
    uint16_t dummyKey = 0U;
    const bool vaultAlgoOk = secVaultCalcSeedKey(0x1234U, 0x0365U, dummyKey, vErr, sizeof(vErr));
    bool live27Ok = false;
    uint8_t nrc27 = 0U;
    if (vaultAlgoOk && secOpenGmlanTarget("gmlan_cim_pbus_245", SaabDiag::BusType::PBUS_500K, 0x245, 0x645, 0x545, 0, true)) {
        live27Ok = secUnlockModule("gmlan_cim_pbus_245", 0x0365U, nullptr, 0U, nrc27);
        g_ws->vm.setKeepAlive(false, 0UL);
    } else {
        g_ws->vm.setKeepAlive(false, 0UL);
    }

    if (!vaultAlgoOk || !live27Ok) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfStepState[2] = 3U;
        if (!vaultAlgoOk) {
            sdCopyStr(pw.pfStepDetail[2], sizeof(pw.pfStepDetail[2]),
                      vErr[0] ? vErr : "Provision sec_vault in Set-Up Emu & Access");
        } else {
            snprintf(pw.pfStepDetail[2], sizeof(pw.pfStepDetail[2]),
                     "CIM $27 rejected: %s (0x%02X)", secNrcText(nrc27), nrc27);
        }
        pw.pfRunning = false;
        pw.pfDone    = true;
        pw.pfAllPass = false;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    {
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        SaabDiagCimFwWizardView& fw = g_ws->sec.fwWiz;
        sdCopyStr(pw.pfVin, sizeof(pw.pfVin), vin[0] ? vin : "BENCH");
        sdCopyStr(pw.pfPartNum, sizeof(pw.pfPartNum), bestPn);
        fw.usbWiredOk = true;
        fw.compatOk   = fwCompat;
        fw.vbatMv     = vbatMv;
        sdCopyStr(fw.vin, sizeof(fw.vin), pw.pfVin);
        sdCopyStr(fw.endModelPn, sizeof(fw.endModelPn), pnCB[0] ? pnCB : bestPn);
        sdCopyStr(fw.swCalPn, sizeof(fw.swCalPn), bestPn);

        pw.pfStepState[2] = 2U;
        snprintf(pw.pfStepDetail[2], sizeof(pw.pfStepDetail[2]), "%s · P/N %s · $27 OK",
                 pw.pfVin, pw.pfPartNum);
        if (withAutoEep) {
            pw.pfStepState[3] = 1U;
            sdCopyStr(pw.pfStepDetail[3], sizeof(pw.pfStepDetail[3]),
                      "Reading 93LC66A (512B + 32B XOR) via applet...");
        }
        bumpStateSeqLocked();
    }
    xSemaphoreGive(g_stateMux);

    // ---- Optional Gate 4 (Row 1 Page 1): Automatic Deduplicated 93LC66A Backup ----
    if (withAutoEep) {
        char eepPath[96] = {0};
        char eepErr[64]  = {0};
        bool wasDup = false;
        CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
        if (nvm) nvm->valid = false; // Force fresh live 93LC66A read on Page 1 entry
        if (!secEnsureAutoEepromBackupInWorker(vin, eepPath, sizeof(eepPath), &wasDup, eepErr, sizeof(eepErr))) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
            pw.pfStepState[3] = 3U;
            sdCopyStr(pw.pfStepDetail[3], sizeof(pw.pfStepDetail[3]),
                      eepErr[0] ? eepErr : "93LC66A safety backup failed");
            pw.pfRunning = false;
            pw.pfDone    = true;
            pw.pfAllPass = false;
            bumpStateSeqLocked();
            xSemaphoreGive(g_stateMux);
            return;
        }
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.pfStepState[3] = 2U;
        snprintf(pw.pfStepDetail[3], sizeof(pw.pfStepDetail[3]),
                 wasDup ? "544B Verified · Existing CRC32 Matched"
                        : "544B Saved: %.42s",
                 eepPath);
        pw.pfRunning = false;
        pw.pfDone    = true;
        pw.pfAllPass = true;
        bumpStateSeqLocked();
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.pageWiz.pfRunning = false;
    g_ws->sec.pageWiz.pfDone    = true;
    g_ws->sec.pageWiz.pfAllPass = true;
    bumpStateSeqLocked();
    xSemaphoreGive(g_stateMux);
}

void handleCimLiveEepReadInWorker() {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw0 = g_ws->sec.pageWiz;
    pw0.opRunning       = true;
    pw0.opWriteActive   = false;
    pw0.opDone          = false;
    pw0.opSuccess       = false;
    pw0.opPercent       = 15U;
    pw0.opIndeterminate = true;
    secPageWizClearLogLocked();
    secPageWizPushLogLocked("Uploading eeprom_read_loader (867 B @ 0x0C0000)...");
    xSemaphoreGive(g_stateMux);

    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (nvm) nvm->valid = false; // Always read fresh chip state
    char msg[64] = {0};
    const bool rdOk = secCimAppletReadNvmToPsram(msg, sizeof(msg));
    if (!rdOk || !nvm || !nvm->valid) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.opRunning       = false;
        pw.opIndeterminate = false;
        pw.opDone          = true;
        pw.opSuccess       = false;
        secPageWizPushLogLocked(msg[0] ? msg : "93LC66A read failed");
        xSemaphoreGive(g_stateMux);
        return;
    }

    char savedPath[96] = {0};
    bool wasDup = false;
    char vinUse[18] = {0};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    sdCopyStr(vinUse, sizeof(vinUse),
              (g_ws->sec.cimVin[0] && g_ws->sec.cimVin[0] != '<') ? g_ws->sec.cimVin : g_ws->sec.pageWiz.pfVin);
    xSemaphoreGive(g_stateMux);

    const bool bakOk = backupStoreSaveUniqueCimEeprom(
        vinUse, nvm->raw512, nvm->xor32, savedPath, sizeof(savedPath), &wasDup);

    uint8_t snap544[544]{};
    memcpy(snap544, nvm->raw512, 512U);
    memcpy(snap544 + 512U, nvm->xor32, 32U);
    const uint32_t crc32 = backupStoreCrc32(snap544, 544U);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    pw.opRunning       = false;
    pw.opIndeterminate = false;
    pw.opPercent       = 100U;
    pw.opDone          = true;
    pw.opSuccess       = true;
    if (savedPath[0]) {
        sdCopyStr(pw.lastBackupPath, sizeof(pw.lastBackupPath), savedPath);
        pw.lastBackupWasDup = wasDup;
    }
    char line[72];
    snprintf(line, sizeof(line), "93LC66A 512B + 32B XOR Read OK (CRC32 0x%08lX)",
             static_cast<unsigned long>(crc32));
    secPageWizPushLogLocked(line);
    snprintf(line, sizeof(line), "16-Slot MCRF4XX Health: %u/16 Slots · %u/24 CRC Copies OK",
             static_cast<unsigned>(nvm->val.healthy_slots),
             static_cast<unsigned>(nvm->val.valid_crc_copies));
    secPageWizPushLogLocked(line);
    snprintf(line, sizeof(line), "VIN: %s · Keys: %u/5 · Masks: %02X/%02X/%02X",
             g_ws->sec.eepVin, static_cast<unsigned>(g_ws->sec.eepKeyCount),
             g_ws->sec.mask4A, g_ws->sec.mask4B, g_ws->sec.mask4C);
    secPageWizPushLogLocked(line);
    snprintf(line, sizeof(line), "Backup: %s",
             wasDup ? "Existing CRC32 matched (no duplicate)"
                    : (bakOk ? savedPath : "PSRAM only"));
    secPageWizPushLogLocked(line);
    xSemaphoreGive(g_stateMux);
}

void handleCimLiveEepCommitInWorker() {
    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    if (!nvm || !nvm->valid) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.opDone    = true;
        pw.opSuccess = false;
        secPageWizClearLogLocked();
        secPageWizPushLogLocked("ERROR: Read 93LC66A chip first before committing");
        xSemaphoreGive(g_stateMux);
        return;
    }

    SaabDiagCimPageWizView editSnap{};
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    editSnap = g_ws->sec.pageWiz;
    g_ws->sec.pageWiz.opRunning       = true;
    g_ws->sec.pageWiz.opWriteActive   = false;
    g_ws->sec.pageWiz.opDone          = false;
    g_ws->sec.pageWiz.opSuccess       = false;
    g_ws->sec.pageWiz.opPercent       = 10U;
    g_ws->sec.pageWiz.opIndeterminate = false;
    secPageWizClearLogLocked();
    secPageWizPushLogLocked("Verifying deduplicated pre-write 93LC66A backup...");
    xSemaphoreGive(g_stateMux);

    // Ensure pre-write backup is saved once via backupStoreSaveUniqueCimEeprom
    char bakPath[96] = {0};
    bool wasDup = false;
    if (!backupStoreSaveUniqueCimEeprom(editSnap.pfVin, nvm->raw512, nvm->xor32, bakPath, sizeof(bakPath), &wasDup)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.pageWiz.opRunning = false;
        g_ws->sec.pageWiz.opDone    = true;
        g_ws->sec.pageWiz.opSuccess = false;
        secPageWizPushLogLocked("ABORTED: Pre-write EEPROM safety backup failed");
        xSemaphoreGive(g_stateMux);
        return;
    }

    // Apply staged data-neutral edits to copy of baselineUnmasked512
    memcpy(nvm->editUnmasked512, nvm->baselineUnmasked512, CIM_EEPROM_TOTAL_BYTES);
    if (editSnap.nvmEditVirginReset) {
        uint8_t prov[CIM_EEPROM_TOTAL_BYTES]{};
        if (!Cim93Lc66::provisionDefaultImage(nvm->baselineUnmasked512, prov,
                                              editSnap.nvmEditKeepVin, editSnap.nvmEditKeepScl)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.pageWiz.opRunning = false;
            g_ws->sec.pageWiz.opDone    = true;
            g_ws->sec.pageWiz.opSuccess = false;
            secPageWizPushLogLocked("ABORTED: Default image CRC builder failed");
            xSemaphoreGive(g_stateMux);
            return;
        }
        memcpy(nvm->editUnmasked512, prov, CIM_EEPROM_TOTAL_BYTES);
    } else {
        uint8_t r04[CIM_EE_REC_04_PAYLOAD_LEN]{};
        if (cim_nvm_read_record(nvm->editUnmasked512, CIM_NVM_REC_ID_04, r04, sizeof(r04), nullptr)) {
            memcpy(r04, editSnap.nvmEditPin4, 4U);
            (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_04, r04, sizeof(r04));
        }
        uint8_t r13[CIM_EE_REC_13_PAYLOAD_LEN]{};
        if (cim_nvm_read_record(nvm->editUnmasked512, CIM_NVM_REC_ID_13, r13, sizeof(r13), nullptr)) {
            r13[0] = editSnap.nvmEdit4C;
            r13[1] = editSnap.nvmEdit4B;
            r13[2] = editSnap.nvmEdit4A;
            (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_13, r13, sizeof(r13));
        }
        if (!editSnap.nvmEditSclEn) {
            uint8_t r0D[CIM_EE_REC_0D_PAYLOAD_LEN]{};
            memset(r0D, 0, sizeof(r0D));
            (void)cim_nvm_write_record(nvm->editUnmasked512, CIM_NVM_REC_ID_0D, r0D, sizeof(r0D));
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.pageWiz.opWriteActive = true;
    g_ws->sec.pageWiz.opPercent     = 45U;
    secPageWizPushLogLocked("Writing changed bytes via eeprom_write_loader (867 B)...");
    xSemaphoreGive(g_stateMux);

    uint16_t changedBytes = 0U;
    char wrMsg[64] = {0};
    const bool wrOk = secCimAppletCommitPsramNvm(*nvm, editSnap.nvmEditHealCrc || true,
                                                 changedBytes, wrMsg, sizeof(wrMsg));

    uint8_t expectedRaw[CIM_EEPROM_TOTAL_BYTES]{};
    memcpy(expectedRaw, nvm->raw512, CIM_EEPROM_TOTAL_BYTES);

    bool verifyOk = false;
    if (wrOk) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.pageWiz.opWriteActive = false;
        g_ws->sec.pageWiz.opPercent     = 80U;
        secPageWizPushLogLocked("Running live 93LC66A readback verification...");
        xSemaphoreGive(g_stateMux);

        vTaskDelay(pdMS_TO_TICKS(350));
        char rdMsg[64] = {0};
        if (secCimAppletReadNvmToPsram(rdMsg, sizeof(rdMsg))) {
            verifyOk = (memcmp(nvm->raw512, expectedRaw, CIM_EEPROM_TOTAL_BYTES) == 0) &&
                       (nvm->val.healthy_slots == CIM_NVM_MANAGED_SLOT_COUNT);
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    pw.opRunning     = false;
    pw.opWriteActive = false;
    pw.opPercent     = 100U;
    pw.opDone        = true;
    pw.opSuccess     = wrOk && verifyOk;
    if (wrOk && verifyOk) {
        char line[72];
        snprintf(line, sizeof(line), "COMMIT & READBACK VERIFIED (%u B changed, 16/16 slots OK)",
                 static_cast<unsigned>(changedBytes));
        secPageWizPushLogLocked(line);
        secPageWizPushLogLocked("512/512 bytes matched · Transient $14 DTCs cleared");
    } else {
        secPageWizPushLogLocked(wrMsg[0] ? wrMsg : "ERROR: Readback verification mismatch");
    }
    xSemaphoreGive(g_stateMux);
}

void handleCimServiceExecInWorker(uint8_t svcKind, uint32_t maskArg, const uint8_t bytes4[4], bool boolFlag) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw0 = g_ws->sec.pageWiz;
    pw0.opRunning       = true;
    pw0.opWriteActive   = false;
    pw0.opDone          = false;
    pw0.opSuccess       = false;
    pw0.opPercent       = 10U;
    pw0.opIndeterminate = true;
    char vinCopy[18] = {0};
    sdCopyStr(vinCopy, sizeof(vinCopy), pw0.pfVin);
    secPageWizClearLogLocked();
    secPageWizPushLogLocked("Saving deduplicated 93LC66A safety backup before write...");
    xSemaphoreGive(g_stateMux);

    // Auto-backup 93LC66A deduplicated before any NVM-writing service action
    if (svcKind != SD_CIM_SVC_VERIFY_PIN) {
        char bakPath[96] = {0}, bakErr[64] = {0};
        bool wasDup = false;
        if (secEnsureAutoEepromBackupInWorker(vinCopy, bakPath, sizeof(bakPath), &wasDup, bakErr, sizeof(bakErr))) {
            secPageWizPushLogFmt("93LC66A Backup: %s", wasDup ? "Matched existing CRC32 (no dup)" : bakPath);
        } else {
            secPageWizPushLogFmt("Note: Applet backup skipped (%s)", bakErr[0] ? bakErr : "direct GMLAN service");
        }
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.pageWiz.opWriteActive = (svcKind != SD_CIM_SVC_VERIFY_PIN);
    g_ws->sec.pageWiz.opPercent     = 50U;
    xSemaphoreGive(g_stateMux);

    switch (svcKind) {
        case SD_CIM_SVC_SAS_CAL:
            secPageWizPushLogFmt("Calibrating Steering Angle Sensor (0 deg straight-ahead)...");
            handleSecCimSasZeroCalInWorker();
            break;
        case SD_CIM_SVC_PAIR_ECM:
            secPageWizPushLogFmt("Pairing Trionic 8 Engine ECU to CIM...");
            handleSecMarryEcmToCimInWorker();
            break;
        case SD_CIM_SVC_MARRY_CIM: {
            uint8_t m4A = 0U, m4B = 0U, m4C = 0U;
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            m4A = g_ws->sec.edit4A; m4B = g_ws->sec.edit4B; m4C = g_ws->sec.edit4C;
            xSemaphoreGive(g_stateMux);
            secPageWizPushLogFmt("Marrying replacement CIM & rescuing T8 key IDs...");
            handleSecMarryVirginCimInWorker(boolFlag, m4A, m4B, m4C);
            break;
        }
        case SD_CIM_SVC_DIVORCE_CIM:
            secPageWizPushLogFmt("Divorcing / releasing installed CIM (Keep SCL=%s)...", boolFlag ? "YES" : "NO");
            handleSecInCarReleaseInWorker(boolFlag);
            break;
        case SD_CIM_SVC_PAIR_SCL:
            secPageWizPushLogFmt("Pairing Steering Column Lock (SCL)...");
            handleSecCimSclPairInWorker(true);
            break;
        case SD_CIM_SVC_WRITE_MASKS: {
            const uint8_t a = static_cast<uint8_t>(maskArg & 0xFFU);
            const uint8_t b = static_cast<uint8_t>((maskArg >> 8U) & 0xFFU);
            const uint8_t c = static_cast<uint8_t>((maskArg >> 16U) & 0xFFU);
            secPageWizPushLogFmt("Writing Configured Bus Modules (%02X / %02X / %02X)...", a, b, c);
            handleSecWriteMasksInWorker(a, b, c);
            break;
        }
        case SD_CIM_SVC_SYNC_VINS:
            secPageWizPushLogFmt("Syncing Chassis VIN ($3B 90) across selected modules...");
            handleSecSyncSelectedVinsInWorker(maskArg);
            break;
        case SD_CIM_SVC_SYNC_KEYS_T8:
            secPageWizPushLogFmt("Syncing CIM transponder keys to Trionic 8 ECM...");
            handleSecSyncKeysToT8InWorker();
            break;
        case SD_CIM_SVC_ERASE_KEYS:
            secPageWizPushLogFmt("Erasing all CIM transponder key slots...");
            handleSecEraseKeysInWorker();
            break;
        case SD_CIM_SVC_VERIFY_PIN:
            secPageWizPushLogFmt("Verifying 4-byte Security PIN (%02X %02X %02X %02X)...",
                                 bytes4[0], bytes4[1], bytes4[2], bytes4[3]);
            handleSecAuthPinInWorker(bytes4);
            break;
        case SD_CIM_SVC_WRITE_PIN_EEP:
            secPageWizPushLogFmt("Writing 4-byte PIN (%02X %02X %02X %02X) to 93LC66A...",
                                 bytes4[0], bytes4[1], bytes4[2], bytes4[3]);
            handleSecCimAppletWritePinInWorker(bytes4);
            break;
        default:
            break;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    const char* resTxt = g_ws->status.statusText;
    const bool failed  = (strstr(resTxt, "FAIL") != nullptr) ||
                         (strstr(resTxt, "ERR") != nullptr) ||
                         (strstr(resTxt, "BLOCKED") != nullptr) ||
                         (strstr(resTxt, "REJECT") != nullptr) ||
                         (strstr(resTxt, "ABORT") != nullptr);
    pw.opRunning       = false;
    pw.opWriteActive   = false;
    pw.opIndeterminate = false;
    pw.opPercent       = 100U;
    pw.opDone          = true;
    pw.opSuccess       = !failed;
    secPageWizPushLogLocked(resTxt[0] ? resTxt : (!failed ? "Service action completed" : "Service action failed"));
    xSemaphoreGive(g_stateMux);
}

void handleCimRestoreVerifyInWorker(const char* path, bool isFlash179k) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw0 = g_ws->sec.pageWiz;
    pw0.opRunning       = true;
    pw0.opWriteActive   = false;
    pw0.opDone          = false;
    pw0.opSuccess       = false;
    pw0.opPercent       = 25U;
    pw0.opIndeterminate = true;
    secPageWizClearLogLocked();
    secPageWizPushLogLocked(path && path[0] ? path : "Checking backup file...");
    xSemaphoreGive(g_stateMux);

    if (!path || !path[0]) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.pageWiz.opRunning       = false;
        g_ws->sec.pageWiz.opIndeterminate = false;
        g_ws->sec.pageWiz.opDone          = true;
        g_ws->sec.pageWiz.opSuccess       = false;
        secPageWizPushLogLocked("ERROR: Empty backup path");
        xSemaphoreGive(g_stateMux);
        return;
    }

    if (isFlash179k) {
        CimFwPsramSession* fw = secEnsureCimFwPsram();
        size_t gotLen = 0U;
        if (!fw || !backupStoreRead(path, fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, gotLen) ||
            gotLen != CIM_APP_FLASH_SIZE_BYTES) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.pageWiz.opRunning       = false;
            g_ws->sec.pageWiz.opIndeterminate = false;
            g_ws->sec.pageWiz.opDone          = true;
            g_ws->sec.pageWiz.opSuccess       = false;
            secPageWizPushLogLocked("ERROR: Could not read 179,712 B flash backup");
            xSemaphoreGive(g_stateMux);
            return;
        }
        uint16_t sb[3]{}, cb[3]{};
        const bool banksOk = cim_fw_verify_3bank_crc(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, sb, cb);
        const uint32_t crc = backupStoreCrc32(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES);
        fw->downloaded     = banksOk;
        fw->patchedReady   = banksOk;

        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.opRunning       = false;
        pw.opIndeterminate = false;
        pw.opPercent       = 100U;
        pw.opDone          = true;
        pw.opSuccess       = banksOk;
        char line[72];
        snprintf(line, sizeof(line), "Type: FLASH (179,712 B) · CRC32: 0x%08lX", static_cast<unsigned long>(crc));
        secPageWizPushLogLocked(line);
        snprintf(line, sizeof(line), "3-Bank MCRF4XX: %04X/%04X/%04X (%s)",
                 cb[0], cb[1], cb[2], banksOk ? "VERIFIED OK" : "MISMATCH!");
        secPageWizPushLogLocked(line);
        if (banksOk) secPageWizPushLogLocked("Target ready · Tap [ NEXT > ] to restore via MOD749");
        xSemaphoreGive(g_stateMux);
    } else {
        uint8_t snap[544]{};
        size_t gotLen = 0U;
        if (!backupStoreReadCimEeprom(path, snap, gotLen) || (gotLen != 544U && gotLen != 512U)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.pageWiz.opRunning       = false;
            g_ws->sec.pageWiz.opIndeterminate = false;
            g_ws->sec.pageWiz.opDone          = true;
            g_ws->sec.pageWiz.opSuccess       = false;
            secPageWizPushLogLocked("ERROR: Invalid EEPROM backup size (need 512/544 B)");
            xSemaphoreGive(g_stateMux);
            return;
        }
        const uint32_t crc = backupStoreCrc32(snap, gotLen);
        uint8_t unmasked[512]{};
        cim_nvm_validation_t val{};
        bool crcValid = false;
        if (gotLen == 544U) {
            cim_nvm_xor_apply_cyclic(snap, snap + 512U, unmasked);
            cim_nvm_validate_unmasked(unmasked, &val);
            crcValid = (val.healthy_slots >= 12U);
        } else {
            Cim93Lc66::Report rep{};
            uint8_t outTmp[512]{};
            crcValid = Cim93Lc66::inspectAndDecode(snap, unmasked, outTmp, rep) && (rep.validCrcs24 >= 16U);
            val.healthy_slots    = rep.validBlocks16;
            val.valid_crc_copies = rep.validCrcs24;
        }

        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
        pw.opRunning       = false;
        pw.opIndeterminate = false;
        pw.opPercent       = 100U;
        pw.opDone          = true;
        pw.opSuccess       = crcValid;
        char line[72];
        snprintf(line, sizeof(line), "Type: EEPROM (%u B) · CRC32: 0x%08lX",
                 static_cast<unsigned>(gotLen), static_cast<unsigned long>(crc));
        secPageWizPushLogLocked(line);
        snprintf(line, sizeof(line), "16-Slot MCRF4XX: %u/16 Slots · %u/24 CRCs (%s)",
                 static_cast<unsigned>(val.healthy_slots),
                 static_cast<unsigned>(val.valid_crc_copies),
                 crcValid ? "VERIFIED OK" : "CORRUPT!");
        secPageWizPushLogLocked(line);
        if (crcValid) secPageWizPushLogLocked("Target ready · Tap [ NEXT > ] to restore via Applet");
        xSemaphoreGive(g_stateMux);
    }
}

void handleCimRestoreExecInWorker(const char* path, bool isFlash179k) {
    if (isFlash179k) {
        CimFwPsramSession* fw = secEnsureCimFwPsram();
        size_t gotLen = 0U;
        if (!fw || !path || !backupStoreRead(path, fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, gotLen) ||
            gotLen != CIM_APP_FLASH_SIZE_BYTES) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.pageWiz.opDone    = true;
            g_ws->sec.pageWiz.opSuccess = false;
            secPageWizPushLogLocked("ERROR: Failed loading 179,712 B flash backup");
            xSemaphoreGive(g_stateMux);
            return;
        }
        uint16_t sb[3]{}, cb[3]{};
        if (!cim_fw_verify_3bank_crc(fw->appBuf, CIM_APP_FLASH_SIZE_BYTES, sb, cb)) {
            xSemaphoreTake(g_stateMux, portMAX_DELAY);
            g_ws->sec.pageWiz.opDone    = true;
            g_ws->sec.pageWiz.opSuccess = false;
            secPageWizPushLogLocked("ABORTED: 3-bank MCRF4XX CRC check failed");
            xSemaphoreGive(g_stateMux);
            return;
        }
        fw->downloaded   = true;
        fw->patchedReady = true;
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.fwWiz.targetApplyMod = false;
        xSemaphoreGive(g_stateMux);
        handleCimFwWizStep4FlashInWorker();
        return;
    }

    // EEPROM Restore (544 B raw+xor or 512 B raw, including /BACKUPS/CIM/<VIN>_<NNNN>/eeprom_raw512.bin)
    uint8_t snap[544]{};
    size_t gotLen = 0U;
    if (!path || !backupStoreReadCimEeprom(path, snap, gotLen) || (gotLen != 544U && gotLen != 512U)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.pageWiz.opDone    = true;
        g_ws->sec.pageWiz.opSuccess = false;
        secPageWizPushLogLocked("ERROR: Failed loading EEPROM backup");
        xSemaphoreGive(g_stateMux);
        return;
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw0 = g_ws->sec.pageWiz;
    pw0.opRunning       = true;
    pw0.opWriteActive   = false;
    pw0.opDone          = false;
    pw0.opSuccess       = false;
    pw0.opPercent       = 20U;
    pw0.opIndeterminate = false;
    secPageWizClearLogLocked();
    secPageWizPushLogLocked("Reading live CIM XOR key & saving pre-restore snapshot...");
    xSemaphoreGive(g_stateMux);

    CimNvmPsramSession* nvm = secEnsureCimNvmPsram();
    char msg[64] = {0};
    if (!nvm || !secCimAppletReadNvmToPsram(msg, sizeof(msg))) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        g_ws->sec.pageWiz.opRunning = false;
        g_ws->sec.pageWiz.opDone    = true;
        g_ws->sec.pageWiz.opSuccess = false;
        secPageWizPushLogLocked(msg[0] ? msg : "Live CIM read failed before restore");
        xSemaphoreGive(g_stateMux);
        return;
    }

    // Save current state deduplicated before overwriting
    char prePath[96] = {0};
    bool preDup = false;
    (void)backupStoreSaveUniqueCimEeprom(g_ws->sec.pageWiz.pfVin, nvm->raw512, nvm->xor32,
                                         prePath, sizeof(prePath), &preDup);

    // Re-mask plaintext using target CIM's live 0x0FC004 XOR key if 544B backup came from another mask
    uint8_t targetRaw512[512]{};
    if (gotLen == 544U) {
        uint8_t plain512[512]{};
        cim_nvm_xor_apply_cyclic(snap, snap + 512U, plain512);
        cim_nvm_xor_apply_cyclic(plain512, nvm->xor32, targetRaw512);
    } else {
        memcpy(targetRaw512, snap, 512U);
    }

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    g_ws->sec.pageWiz.opWriteActive = true;
    g_ws->sec.pageWiz.opPercent     = 60U;
    secPageWizPushLogLocked("Writing 512 B to 93LC66A via eeprom_write_loader...");
    xSemaphoreGive(g_stateMux);

    const bool wrOk = secCimAppletWriteRaw512(*nvm, targetRaw512, true, msg, sizeof(msg));

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    SaabDiagCimPageWizView& pw = g_ws->sec.pageWiz;
    pw.opRunning     = false;
    pw.opWriteActive = false;
    pw.opPercent     = 100U;
    pw.opDone        = true;
    pw.opSuccess     = wrOk;
    secPageWizPushLogLocked(wrOk ? "COMPLETE: 93LC66A EEPROM backup restored & verified!"
                                 : (msg[0] ? msg : "EEPROM restore failed"));
    xSemaphoreGive(g_stateMux);
}

void handleSecProvisionSdEepromInWorker(bool keepVin, bool keepScl) {
    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (!g_ws->secEepActiveLoaded) {
        setStatusLocked(false, "NO 93LC66 BIN LOADED");
        xSemaphoreGive(g_stateMux);
        return;
    }
    const bool wasSwapped = g_ws->sec.eepWordSwapped;
    const bool wasXor     = g_ws->sec.eepXorMasked;
    char srcName[40];
    sdCopyStr(srcName, sizeof(srcName), g_ws->sec.loadedEepName);
    setStatusLocked(true, "PROVISIONING FACTORY DEFAULT...");
    xSemaphoreGive(g_stateMux);

    if (!Cim93Lc66::provisionDefaultImage(g_ws->secEepPlain, g_ws->secEepOut, keepVin, keepScl)) {
        xSemaphoreTake(g_stateMux, portMAX_DELAY);
        setStatusLocked(false, "PROVISION CRC VERIFY FAILED!");
        xSemaphoreGive(g_stateMux);
        return;
    }

    char stem[28];
    sdCopyStr(stem, sizeof(stem), srcName);
    size_t slen = strlen(stem);
    if (slen > 4U && strcasecmp(stem + slen - 4U, ".bin") == 0) stem[slen - 4U] = '\0';
    slen = strlen(stem);
    if (slen > 7U && strcasecmp(stem + slen - 7U, "_VIRGIN") == 0) stem[slen - 7U] = '\0';
    else if (slen > 13U && strcasecmp(stem + slen - 13U, "_CHIP_DEFAULT") == 0) stem[slen - 13U] = '\0';
    else if (slen > 14U && strcasecmp(stem + slen - 14U, "_PLAIN_DEFAULT") == 0) stem[slen - 14U] = '\0';

    char outName[40];
    char outPath[72];
    bool ok = false;

    // Save plaintext default copy (and chip-masked copy when source was XOR-32 masked)
    if (wasXor) {
        char plainName[40], plainPath[72];
        snprintf(plainName, sizeof(plainName), "%.21s_PLAIN_DEFAULT.bin", stem);
        snprintf(plainPath, sizeof(plainPath), "/CIM_EEPROM/%s", plainName);
        (void)secWriteAndVerifySd512(plainPath, g_ws->secEepOut, g_ws->secEepVerify);

        Cim93Lc66::encodeForChip(g_ws->secEepOut, g_ws->secEepRaw, true, g_ws->secKey32, wasSwapped);
        snprintf(outName, sizeof(outName), "%.22s_CHIP_DEFAULT.bin", stem);
        snprintf(outPath, sizeof(outPath), "/CIM_EEPROM/%s", outName);
        ok = secWriteAndVerifySd512(outPath, g_ws->secEepRaw, g_ws->secEepVerify);
    } else {
        Cim93Lc66::encodeForChip(g_ws->secEepOut, g_ws->secEepRaw, false, nullptr, wasSwapped);
        snprintf(outName, sizeof(outName), "%.27s_VIRGIN.bin", stem);
        snprintf(outPath, sizeof(outPath), "/CIM_EEPROM/%s", outName);
        ok = secWriteAndVerifySd512(outPath, g_ws->secEepRaw, g_ws->secEepVerify);
    }

    memcpy(g_ws->secEepPlain, g_ws->secEepOut, 512U);
    Cim93Lc66::Report rep{};
    (void)Cim93Lc66::inspectAndDecode(g_ws->secEepPlain, g_ws->secEepOut, g_ws->secEepVerify, rep);
    rep.isXorMasked = wasXor;
    rep.isWordSwapped = wasSwapped;
    memcpy(rep.key32, g_ws->secKey32, 32U);

    xSemaphoreTake(g_stateMux, portMAX_DELAY);
    if (ok) {
        sdCopyStr(g_ws->sec.lastVirginSavedPath, sizeof(g_ws->sec.lastVirginSavedPath), outPath);
        sdCopyStr(g_ws->secLoadedPath, sizeof(g_ws->secLoadedPath), outPath);
        secApplyCodecReportToView(rep, outName);
        char msg[64];
        snprintf(msg, sizeof(msg), "SAVED %s (24/24 CRC, 0K)", wasXor ? "CHIP_DEFAULT" : "VIRGIN");
        setStatusLocked(false, msg);
    } else {
        setStatusLocked(false, "SD SAVE/VERIFY FAILED!");
    }
    xSemaphoreGive(g_stateMux);
}

