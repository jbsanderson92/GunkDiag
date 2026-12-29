// =============================================================================
// cim_adjust_ui.h - Uniform Saab Matte THEME CIM Adjustments Page-by-Page
//                   Wizards (Mandatory CIM Master Backup + Clean 6-Row Menu)
// -----------------------------------------------------------------------------
// Textually #included inside icm2_ui.cpp's anonymous namespace right after
// can_filter_ui.h. Allocates all working UI state in PSRAM on app entry and
// frees it when popping back to SCR_CAT_APPS. Wired USB-C only (zero BLE).
// =============================================================================
#ifndef GUNKDIAG_CIM_ADJUST_UI_FRAGMENT_H_
#define GUNKDIAG_CIM_ADJUST_UI_FRAGMENT_H_

enum CimPageWizFlow : uint8_t {
    CWIZ_NONE            = 0,
    CWIZ_MASTER_BACKUP   = 1, // Row 1: 2-Page Mandatory CIM Master Backup (512B+XOR32+179K -> Int + /BACKUPS/CIM/<VIN>_<NNNN>/)
    CWIZ_FW_MOD          = 2, // Row 2: 4-Page Guided CIM Firmware Patch Wizard
    CWIZ_LIVE_EEP_READ   = 3, // Row 3 Pages 1..2 -> SCR_CIM_NVM_EDIT_MENU (Page 3)
    CWIZ_LIVE_EEP_COMMIT = 4, // Row 3 Page 4: Guided Commit & Live Readback-Verify Wizard
    CWIZ_RESTORE_3P      = 5, // Row 4: 3-Page Guided Restore CIM Backup Wizard
    CWIZ_SERVICE_3P      = 6, // Row 5 Steering Angle Calibration & Row 6 Service Wizards (3 Pages)
    CWIZ_HITAG2_KEYS     = 7  // Row 6 -> Guided Hitag2 Transponder Key Programming (3 Pages)
};

static constexpr size_t kCimUiMaxSavedBackups = 64U;

struct CimAdjustUiWorkspace {
    CimPageWizFlow      flow              = CWIZ_NONE;
    uint8_t             curPage           = 1U;
    uint8_t             totalPages        = 3U;
    uint8_t             svcKind           = 0U;   // SaabDiagCimSvcWizKind
    bool                divorceKeepScl    = false;
    uint8_t             edit4A            = 0U;
    uint8_t             edit4B            = 0U;
    uint8_t             edit4C            = 0U;
    bool                masksSeeded       = false;
    uint32_t            vinSyncSelMask    = 0xFFFFFFFFUL;
    uint8_t             pinBytes[4]       = { 0U, 0U, 0U, 0U };
    bool                pinSeeded         = false;

    // Step gating flags
    bool                step3PatchClicked = false;
    bool                step4FlashClicked = false;
    bool                commitClicked     = false;
    bool                keyStartSent      = false;

    // Saved backup list (MicroSD /BACKUPS/CIM/<VIN>_<NNNN>/, /CIM_BACKUPS, & internal SPIFFS)
    size_t              backupCount       = 0U;
    int                 selectedBackupIdx = -1;
    CimSavedBackupEntry backups[kCimUiMaxSavedBackups]{};

    // Cached engine snapshot & dirty hash
    SaabDiagStatusView   sdStatus{};
    SaabDiagSecurityView sdSec{};
    uint32_t             syncedSeq        = 0U;
    uint32_t             lastWizHash      = 0U;
    char                 wizTitle[36]     = "";
};

CimAdjustUiWorkspace* s_cimUiPtr     = nullptr;
uint32_t              s_ledUiLastSeq = 0U;

CimAdjustUiWorkspace* cimUiEnsureWs() {
    if (s_cimUiPtr) return s_cimUiPtr;
    void* mem = heap_caps_calloc(1U, sizeof(CimAdjustUiWorkspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) mem = heap_caps_calloc(1U, sizeof(CimAdjustUiWorkspace), MALLOC_CAP_8BIT);
    if (mem) {
        s_cimUiPtr = new (mem) CimAdjustUiWorkspace();
    }
    return s_cimUiPtr;
}

void cimUiSyncFromEngine(bool force = false) {
    CimAdjustUiWorkspace* ws = s_cimUiPtr;
    if (!ws) return;
    const uint32_t seq = saabDiagStateSeq();
    if (!force && seq == ws->syncedSeq) return;
    ws->syncedSeq = seq;
    saabDiagCopyStatus(ws->sdStatus);
    saabDiagCopySecurityView(ws->sdSec);
    if (!ws->masksSeeded && ws->sdSec.masksValid) {
        ws->edit4A      = ws->sdSec.mask4A;
        ws->edit4B      = ws->sdSec.mask4B;
        ws->edit4C      = ws->sdSec.mask4C;
        ws->masksSeeded = true;
    }
    if (!ws->pinSeeded && (ws->sdSec.pinBytes[0] || ws->sdSec.pinBytes[1] ||
                           ws->sdSec.pinBytes[2] || ws->sdSec.pinBytes[3])) {
        memcpy(ws->pinBytes, ws->sdSec.pinBytes, 4U);
        ws->pinSeeded = true;
    }
}

void cimUiScanSavedBackups() {
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) return;
    ws->backupCount = backupStoreListUniqueCimBackups(ws->backups, kCimUiMaxSavedBackups);
}

bool cimAdjustUiIsMenuScreen(ScreenId scr) {
    switch (scr) {
        case SCR_LED_ENABLE:
        case SCR_CIM_ADJUST_HOME:
        case SCR_CIM_KEY_VIEWER:
        case SCR_CIM_5ISK_PAIR:
        case SCR_CIM_SCL_STATUS:
        case SCR_CIM_NVM_EDIT_MENU:
        case SCR_CIM_SERVICE_MENU:
        case SCR_CIM_BUS_MODS_MENU:
        case SCR_CIM_VIN_SYNC_MENU:
        case SCR_CIM_KEYS_MENU:
        case SCR_CIM_PIN_MENU:
        case SCR_CIM_BACKUP_MENU:
            return true;
        default:
            return false;
    }
}

bool cimAdjustUiIsWizardScreen(ScreenId scr) {
    return scr == SCR_CIM_WIZ_PAGE;
}

bool cimAdjustUiIsStepperScreen(ScreenId scr) {
    return scr == SCR_CIM_NVM_EDIT_MENU || scr == SCR_CIM_PIN_MENU || scr == SCR_CIM_5ISK_PAIR;
}

bool cimAdjustUiKeepAwake(ScreenId scr) {
    if (scr == SCR_LED_ENABLE) return ledEnableInProcIsBusy();
    if (scr == SCR_CIM_WIZ_PAGE || cimAdjustUiIsMenuScreen(scr)) {
        if (s_cimUiPtr) {
            return s_cimUiPtr->sdStatus.busy ||
                   s_cimUiPtr->sdSec.pageWiz.pfRunning ||
                   s_cimUiPtr->sdSec.pageWiz.opRunning ||
                   saabDiagCimIsWriteTransmitting();
        }
    }
    return false;
}

bool cimAdjustUiOpen(const VehicleStateSnapshot& st) {
    if (flasherEngine().isRunning() || flasherBusSessionActive()) {
        showToast("FLASHER BUSY");
        return false;
    }
    if (usbSdAppIsActive()) {
        showToast("CLOSE USB SD DRIVE FIRST");
        return false;
    }
    if (st.ptMode != PT_OFF || isFlashSafeActive()) {
        showToast("STOP USB PASSTHROUGH FIRST");
        return false;
    }
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) {
        showToast("PSRAM ALLOC FAILED");
        return false;
    }
    if (!saabDiagEnterSession(st.vin[0] ? st.vin : nullptr, false)) {
        showToast("DIAG ENGINE INIT FAILED");
        return false;
    }
    ws->flow        = CWIZ_NONE;
    ws->curPage     = 1U;
    ws->totalPages  = 3U;
    ws->syncedSeq   = 0U;
    ws->lastWizHash = 0U;
    cimUiScanSavedBackups();
    cimUiSyncFromEngine(true);
    pushScreen(SCR_CIM_ADJUST_HOME, &st);
    return true;
}

void cimAdjustUiClose() {
    (void)saabDiagCimFwWizardReset(true);
    saabDiagExitSessionAndFreePsram();
    if (s_cimUiPtr) {
        s_cimUiPtr->~CimAdjustUiWorkspace();
        heap_caps_free(s_cimUiPtr);
        s_cimUiPtr = nullptr;
    }
}

bool ledEnableUiOpen(const VehicleStateSnapshot& st) {
    if (flasherEngine().isRunning() || flasherBusSessionActive() || saabDiagBusSessionActive()) {
        showToast("DIAG / FLASHER BUSY");
        return false;
    }
    if (usbSdAppIsActive()) {
        showToast("CLOSE USB SD DRIVE FIRST");
        return false;
    }
    if (st.ptMode != PT_OFF || isFlashSafeActive()) {
        showToast("STOP USB PASSTHROUGH FIRST");
        return false;
    }
    if (!ledEnableInProcOpen()) {
        showToast("LED APP INIT FAILED");
        return false;
    }
    s_ledUiLastSeq = 0U;
    pushScreen(SCR_LED_ENABLE, &st);
    GunkDongLiveState dls{};
    g_dongle.getLiveState(dls);
    if (dls.usbAttached && dls.protoReady) {
        (void)ledEnableInProcRequestRead();
    }
    return true;
}

void ledEnableUiClose() {
    ledEnableInProcClose();
}

const char* cimUiServiceTitle(uint8_t svcKind) {
    switch (svcKind) {
        case SD_CIM_SVC_SAS_CAL:       return "STEERING ANGLE CAL";
        case SD_CIM_SVC_PAIR_ECM:      return "PAIR ECM TO CIM";
        case SD_CIM_SVC_MARRY_CIM:     return "MARRY VIRGIN CIM";
        case SD_CIM_SVC_DIVORCE_CIM:   return "DIVORCE CIM";
        case SD_CIM_SVC_PAIR_SCL:      return "PAIR COLUMN LOCK";
        case SD_CIM_SVC_WRITE_MASKS:   return "WRITE BUS MASKS";
        case SD_CIM_SVC_SYNC_VINS:     return "SYNC MODULE VINS";
        case SD_CIM_SVC_SYNC_KEYS_T8:  return "SYNC KEYS TO T8";
        case SD_CIM_SVC_ERASE_KEYS:    return "ERASE CIM KEYS";
        case SD_CIM_SVC_VERIFY_PIN:    return "VERIFY CIM PIN";
        case SD_CIM_SVC_WRITE_PIN_EEP: return "WRITE PIN EEPROM";
        default:                       return "SERVICE WIZARDS";
    }
}

const char* cimAdjustUiScreenTitle(ScreenId scr) {
    switch (scr) {
        case SCR_LED_ENABLE:        return "LED ENABLER";
        case SCR_CIM_ADJUST_HOME:   return CIM_UI_APP_TITLE;
        case SCR_CIM_KEY_VIEWER:    return "93LC66A & KEY SLOTS";
        case SCR_CIM_5ISK_PAIR:     return "5-ISK & KEY PAIRING";
        case SCR_CIM_SCL_STATUS:    return "UNPLUGGED-SCL STATUS";
        case SCR_CIM_NVM_EDIT_MENU: return "EEPROM CONFIGURATION";
        case SCR_CIM_SERVICE_MENU:  return "MARRIAGE & VIN TOOLS";
        case SCR_CIM_BUS_MODS_MENU: return "CONFIGURED MODULES";
        case SCR_CIM_VIN_SYNC_MENU: return "SYNC CHASSIS VIN";
        case SCR_CIM_KEYS_MENU:     return "KEYS & REMOTES";
        case SCR_CIM_PIN_MENU:      return "SECURITY PIN";
        case SCR_CIM_BACKUP_MENU:   return "RESTORE CIM BACKUP";
        case SCR_CIM_WIZ_PAGE:
            if (s_cimUiPtr && s_cimUiPtr->wizTitle[0] != '\0') {
                return s_cimUiPtr->wizTitle;
            }
            return CIM_UI_APP_TITLE;
        default:
            return "";
    }
}

bool cimAdjustUiHeaderBadge(ScreenId scr, char* outTxt, size_t cap,
                            uint32_t& bg, uint32_t& bd, uint32_t& fg,
                            const UiThemePalette& p) {
    if (scr == SCR_CIM_5ISK_PAIR) {
        if (gunkV245HasUnsaved5IskChanges()) {
            snprintf(outTxt, cap, "UNSAVED");
            bg = COL_AMBER; bd = COL_AMBER; fg = COL_BLACK;
            return true;
        }
        return false;
    }
    if (scr == SCR_CIM_WIZ_PAGE) {
        const uint8_t cp = s_cimUiPtr ? s_cimUiPtr->curPage : 1U;
        const uint8_t tp = s_cimUiPtr ? s_cimUiPtr->totalPages : 3U;
        snprintf(outTxt, cap, "STEP %u/%u", static_cast<unsigned>(cp), static_cast<unsigned>(tp));
        if (saabDiagCimIsWriteTransmitting()) {
            bg = 0x3C0B0BUL; bd = COL_RED; fg = COL_WHITE;
        } else if (s_cimUiPtr && (s_cimUiPtr->sdSec.pageWiz.pfRunning || s_cimUiPtr->sdSec.pageWiz.opRunning)) {
            bg = 0x2A1C06UL; bd = COL_AMBER; fg = COL_AMBER;
        } else {
            bg = 0x0A2A16UL; bd = COL_EMERALD; fg = COL_EMERALD;
        }
        return true;
    }
    if (scr == SCR_CIM_NVM_EDIT_MENU) {
        snprintf(outTxt, cap, "STEP 3/4");
        const bool dirty = s_cimUiPtr && s_cimUiPtr->sdSec.pageWiz.nvmEditDirty;
        bg = dirty ? 0x2A1C06UL : 0x0A2A16UL;
        bd = dirty ? COL_AMBER  : COL_EMERALD;
        fg = dirty ? COL_AMBER  : COL_EMERALD;
        return true;
    }
    if (scr == SCR_LED_ENABLE) {
        if (ledEnableInProcIsBusy()) {
            snprintf(outTxt, cap, "WORKING");
            bg = 0x2A1C06UL; bd = COL_AMBER; fg = COL_AMBER;
        } else if (ledEnableInProcHasUnsavedEdits()) {
            snprintf(outTxt, cap, "MODIFIED");
            bg = 0x2A1C06UL; bd = COL_AMBER; fg = COL_AMBER;
        } else if (ledEnableInProcIsLoaded()) {
            snprintf(outTxt, cap, "UEC+REC");
            bg = 0x0A2A16UL; bd = COL_EMERALD; fg = COL_EMERALD;
        } else {
            snprintf(outTxt, cap, "USB-C");
            bg = p.card; bd = p.line; fg = uiSubtleTextCol(p);
        }
        return true;
    }
    if (scr == SCR_CIM_BACKUP_MENU) {
        const unsigned cnt = s_cimUiPtr ? static_cast<unsigned>(s_cimUiPtr->backupCount) : 0U;
        snprintf(outTxt, cap, "%u SAVED", cnt);
        bg = p.card; bd = p.line; fg = p.primary;
        return true;
    }
    return false;
}

// ---- Launch Helpers for Each Page-by-Page Wizard Flow -----------------------
void cimUiLaunchWizard(CimPageWizFlow flow, uint8_t totalPages, const char* title,
                       bool autoEepromOnPage1, const VehicleStateSnapshot& st) {
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) return;
    ws->flow              = flow;
    ws->curPage           = 1U;
    ws->totalPages        = totalPages;
    ws->step3PatchClicked = false;
    ws->step4FlashClicked = false;
    ws->commitClicked     = false;
    ws->keyStartSent      = false;
    ws->lastWizHash       = 0U;
    strncpy(ws->wizTitle, title ? title : CIM_UI_APP_TITLE, sizeof(ws->wizTitle) - 1U);
    ws->wizTitle[sizeof(ws->wizTitle) - 1U] = '\0';
    saabDiagCimPageWizClearOpLog();
    if (flow == CWIZ_LIVE_EEP_COMMIT) {
        ws->curPage    = 4U;
        ws->totalPages = 4U;
    } else {
        (void)saabDiagRequestCimWizPreflight(autoEepromOnPage1);
    }
    pushScreen(SCR_CIM_WIZ_PAGE, &st);
}

void cimUiLaunchServiceWizard(uint8_t svcKind, const VehicleStateSnapshot& st) {
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) return;
    ws->svcKind = svcKind;
    cimUiLaunchWizard(CWIZ_SERVICE_3P, 3U, cimUiServiceTitle(svcKind), false, st);
}

// ---- MenuRow Builder for Exact 6-Row CIM Adjustments & Sub-Menus ------------
int cimAdjustUiBuildMenuRows(ScreenId scr, const VehicleStateSnapshot& st, MenuRow* rows, int maxRows) {
    (void)st;
    if (!rows || maxRows <= 0) return 0;
    int n = 0;
    auto add = [&](const char* lbl, const char* val = "", bool sub = false, uint8_t kind = ROW_NORMAL) {
        if (n >= maxRows) return;
        MenuRow& r = rows[n++];
        memset(&r, 0, sizeof(r));
        strncpy(r.label, lbl ? lbl : "", sizeof(r.label) - 1U);
        strncpy(r.value, val ? val : "", sizeof(r.value) - 1U);
        r.hasSubmenu = sub;
        r.kind       = kind;
    };

    if (scr == SCR_LED_ENABLE) {
        const bool busy   = ledEnableInProcIsBusy();
        const bool loaded = ledEnableInProcIsLoaded();
        const bool dirty  = ledEnableInProcHasUnsavedEdits();
        add("Read Car Lighting Config", busy ? "WAIT" : (loaded ? "REFRESH" : "READ"), false, ROW_ACTION);
        add("Save LED Settings to Car", !loaded ? "NONE" : (dirty ? "SAVE" : "CLEAN"), false, ROW_ACTION);
        add("Set All Exterior Lamps LED", loaded ? "ALL LED" : "NONE", false, ROW_ACTION);
        add("Set All Lamps Stock Halogen", loaded ? "STOCK" : "NONE", false, ROW_ACTION);
        const int lampCnt = ledEnableInProcLampCount();
        for (int i = 0; i < lampCnt && n < maxRows; ++i) {
            const char* lbl = ledEnableInProcLampLabel(i);
            if (!loaded) {
                add(lbl, "READ FIRST", false, ROW_INFO);
            } else if (!ledEnableInProcLampAvailable(i)) {
                add(lbl, "N/A", false, ROW_INFO);
            } else {
                add(lbl, ledEnableInProcLampIsLed(i) ? "LED" : "HALOGEN", false, ROW_NORMAL);
            }
        }
        add("3-Second Live Lamp Test ($AE)", loaded ? "TEST" : "NONE", false, ROW_ACTION);
        add("Restore Stock Lighting Backup", ledEnableInProcHasStockBackup() ? "RESTORE" : "NO SAVE", false, ROW_ACTION);
        const char* stTxt = ledEnableInProcStatusText();
        if (stTxt && stTxt[0] != '\0') {
            add(stTxt, ledEnableInProcTowbarDetected() ? "TOWBAR" : "", false, ROW_INFO);
        }
        return n;
    }

    cimUiSyncFromEngine(false);
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    char vbuf[28];

    switch (scr) {
        case SCR_CIM_ADJUST_HOME: {
            add("93LC66A Backup & Key Slots", "KEY #1 SAFE", true);
            add("5-ISK & Ignition Key Pairing", gunkV245HasUnsaved5IskChanges() ? "UNSAVED*" : "READ KEY", true);
            add("SAS 0.0\xC2\xB0 Steering Angle Cal", "0.0 DEG", true);
            add("Unplugged-SCL Status & Faults", "AUTO ON", true);
            add("CIM Marriage, VIN & Backups", "TOOLS", true);
            break;
        }

        case SCR_CIM_KEY_VIEWER:
        case SCR_CIM_5ISK_PAIR:
        case SCR_CIM_SCL_STATUS: {
            GunkV245MenuRowOut gr[24]{};
            const int gn = (scr == SCR_CIM_KEY_VIEWER) ? gunkV245BuildCimKeyViewerRows(gr, 24)
                         : (scr == SCR_CIM_5ISK_PAIR)  ? gunkV245BuildCim5IskRows(gr, 24)
                                                       : gunkV245BuildCimSclStatusRows(gr, 24);
            for (int i = 0; i < gn && n < maxRows; ++i) {
                MenuRow& r = rows[n++];
                memset(&r, 0, sizeof(r));
                strncpy(r.label, gr[i].label, sizeof(r.label) - 1U);
                strncpy(r.value, gr[i].value, sizeof(r.value) - 1U);
                r.hasSubmenu = gr[i].hasSubmenu;
                r.swatch     = gr[i].swatchCol;
                r.kind       = gr[i].isAction   ? ROW_ACTION
                             : gr[i].isStepper  ? ROW_STEPPER
                             : gr[i].isSwatch   ? ROW_SWATCH
                             : gr[i].isInfoOnly ? ROW_INFO
                                                : ROW_NORMAL;
            }
            break;
        }

        case SCR_CIM_NVM_EDIT_MENU: {
            const SaabDiagCimPageWizView& pw = ws->sdSec.pageWiz;
            add("Write to CIM",
                pw.nvmEditReady ? (pw.nvmEditDirty ? "COMMIT" : "WRITE TO CIM") : "NONE",
                false, ROW_ACTION);
            for (int b = 0; b < 4; ++b) {
                char lbl[28];
                snprintf(lbl, sizeof(lbl), "Security PIN Byte %d", b + 1);
                snprintf(vbuf, sizeof(vbuf), "0x%02X", static_cast<unsigned>(pw.nvmEditPin4[b]));
                add(lbl, vbuf, false, ROW_STEPPER);
            }
            add("Steering Column Lock (SCL)", pw.nvmEditSclEn ? "ON" : "OFF");
            add("Heal 16-Slot Mirror CRCs", pw.nvmEditHealCrc ? "ON" : "OFF");
            add("Factory Virgin 0-Key Reset", pw.nvmEditVirginReset ? "ON" : "OFF");
            add("Keep Chassis VIN on Virgin", pw.nvmEditKeepVin ? "ON" : "OFF");
            add("Keep SCL Latch on Virgin", pw.nvmEditKeepScl ? "ON" : "OFF");
            for (uint8_t k = 0U; k < 24U && n < maxRows; ++k) {
                const uint8_t didOff = k / 8U;
                const uint8_t bit    = k & 7U;
                const uint8_t mask   = (didOff == 0U) ? pw.nvmEdit4A
                                     : ((didOff == 1U) ? pw.nvmEdit4B : pw.nvmEdit4C);
                add(sduiPlainBusModuleName(didOff, bit), ((mask & (1U << bit)) != 0U) ? "ON" : "OFF");
            }
            break;
        }

        case SCR_CIM_SERVICE_MENU: {
            add("Pair Engine ECU (T8) to CIM", "WIZARD", true);
            add("Marry Replacement / Virgin CIM", "WIZARD", true);
            add("Configured Bus Modules", "24 ECUs", true);
            add("Sync Chassis VIN Across Modules", "$3B 90", true);
            snprintf(vbuf, sizeof(vbuf), "%u SAVED",
                     static_cast<unsigned>(ws ? ws->backupCount : 0U));
            add("Restore Saved CIM Backup", vbuf, true);
            add("93LC66A EEPROM Configuration", "93LC66A", true);
            add("Transponder Keys & PIN Tools", "HITAG2", true);
            break;
        }

        case SCR_CIM_BUS_MODS_MENU: {
            add("Read Live Bus Masks ($1A 4A..4C)", ws->sdStatus.busy ? "WAIT" : "READ", false, ROW_ACTION);
            add("Write Configured Modules Wizard", "COMMIT", false, ROW_ACTION);
            for (uint8_t k = 0U; k < 24U && n < maxRows; ++k) {
                const uint8_t didOff = k / 8U;
                const uint8_t bit    = k & 7U;
                const uint8_t mask   = (didOff == 0U) ? ws->edit4A
                                     : ((didOff == 1U) ? ws->edit4B : ws->edit4C);
                add(sduiPlainBusModuleName(didOff, bit), ((mask & (1U << bit)) != 0U) ? "ON" : "OFF");
            }
            break;
        }

        case SCR_CIM_VIN_SYNC_MENU: {
            add("Probe Live Module VINs ($1A 90)", ws->sdStatus.busy ? "WAIT" : "SCAN", false, ROW_ACTION);
            const size_t tCnt = saabDiagVinSyncTargetCount();
            const uint32_t fullMask = (tCnt >= 32U) ? 0xFFFFFFFFUL : ((1UL << tCnt) - 1UL);
            const bool allOn = ((ws->vinSyncSelMask & fullMask) == fullMask);
            add(allOn ? "Deselect All Target Modules" : "Select All Target Modules",
                allOn ? "CLEAR" : "ALL", false, ROW_ACTION);
            add("Sync Selected Modules Wizard", "SYNC", false, ROW_ACTION);
            for (size_t i = 0U; i < tCnt && n < maxRows; ++i) {
                SaabDiagVinSyncTargetInfo ti{};
                if (!saabDiagGetVinSyncTarget(i, ti)) continue;
                char lbl[36];
                const uint8_t vst = (i < SAAB_DIAG_MAX_VIN_SYNC) ? ws->sdSec.liveTargetVinState[i] : 0U;
                const char* tag = (vst == 1U) ? " [OK]" : ((vst == 2U) ? " [DIFF]" : "");
                snprintf(lbl, sizeof(lbl), "%s %.18s%s", ti.code, ti.name, tag);
                const bool selOn = ((ws->vinSyncSelMask & (1UL << i)) != 0UL);
                add(lbl, selOn ? "ON" : "OFF");
            }
            break;
        }

        case SCR_CIM_KEYS_MENU: {
            add("Read Live Keys & Remotes ($1A)", ws->sdStatus.busy ? "WAIT" : "READ", false, ROW_ACTION);
            snprintf(vbuf, sizeof(vbuf), "%02X%02X%02X%02X",
                     ws->pinBytes[0], ws->pinBytes[1], ws->pinBytes[2], ws->pinBytes[3]);
            add("Security PIN Entry & Write", vbuf, true);
            add("Program Transponder Keys ($3B)", "WIZARD", true);
            add("Sync CIM Keys to Trionic 8", "WIZARD", true);
            add("Erase All CIM Keys ($3B 60)", "WIZARD", true);
            if (ws->sdSec.keysValid) {
                snprintf(vbuf, sizeof(vbuf), "%u KEYS", static_cast<unsigned>(ws->sdSec.keyCount));
                add("Transponder Key Count", vbuf, false, ROW_INFO);
                for (uint8_t s = 0U; s < ws->sdSec.keyCount && s < 5U && n < maxRows; ++s) {
                    char klbl[24];
                    snprintf(klbl, sizeof(klbl), "Key Slot %u ID", static_cast<unsigned>(s + 1U));
                    snprintf(vbuf, sizeof(vbuf), "%02X %02X %02X %02X",
                             ws->sdSec.keyIds[s][0], ws->sdSec.keyIds[s][1],
                             ws->sdSec.keyIds[s][2], ws->sdSec.keyIds[s][3]);
                    add(klbl, vbuf, false, ROW_INFO);
                }
            }
            break;
        }

        case SCR_CIM_PIN_MENU: {
            for (int b = 0; b < 4; ++b) {
                char lbl[28];
                snprintf(lbl, sizeof(lbl), "Security PIN Byte %d", b + 1);
                snprintf(vbuf, sizeof(vbuf), "0x%02X", static_cast<unsigned>(ws->pinBytes[b]));
                add(lbl, vbuf, false, ROW_STEPPER);
            }
            add("Verify Security PIN ($3B 67)", "TEST", false, ROW_ACTION);
            add("Write PIN to 93LC66A EEPROM", "COMMIT", false, ROW_ACTION);
            break;
        }

        case SCR_CIM_BACKUP_MENU: {
            add("Rescan Saved CIM Backups", "SCAN", false, ROW_ACTION);
            if (!ws || ws->backupCount == 0U) {
                add("No Saved CIM Backups Found", "SD / SPIFFS", false, ROW_INFO);
            } else {
                for (size_t i = 0U; i < ws->backupCount && n < maxRows; ++i) {
                    const CimSavedBackupEntry& b = ws->backups[i];
                    char lbl[36];
                    const char* kindTag = (b.kind == CIM_BAK_FLASH_179K) ? "179K" : "512B";
                    const char* vinStr  = b.vin[0] ? b.vin : "BENCH";
                    if (b.masterSeq > 0U) {
                        const size_t vlen = strlen(vinStr);
                        const char* shortVin = (vlen > 8U) ? (vinStr + (vlen - 8U)) : vinStr;
                        snprintf(lbl, sizeof(lbl), "%s *%s #%04u",
                                 kindTag, shortVin, static_cast<unsigned>(b.masterSeq));
                    } else {
                        snprintf(lbl, sizeof(lbl), "%s %.15s%s",
                                 kindTag, vinStr, b.isSpiffs ? " [INT]" : " [SD]");
                    }
                    snprintf(vbuf, sizeof(vbuf), "%08lX", static_cast<unsigned long>(b.crc32));
                    add(lbl, vbuf, true);
                }
            }
            break;
        }

        default:
            break;
    }
    return n;
}

void cimAdjustUiStepper(ScreenId scr, int idx, int delta) {
    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) return;
    const int step = (delta >= 0) ? +1 : -1;
    if (scr == SCR_CIM_5ISK_PAIR) {
        gunkV245StepCim5IskRow(idx, delta);
        g_ui.rowsNeedCheck = true;
        markDirtyList(scr);
        markDirtySubHeader();
        return;
    }
    if (scr == SCR_CIM_NVM_EDIT_MENU && idx >= 1 && idx <= 4) {
        saabDiagStageCimNvmAdjustment(static_cast<uint8_t>(SD_CIM_NVM_PIN_B0 + (idx - 1)), step);
        cimUiSyncFromEngine(true);
        g_ui.rowsNeedCheck = true;
        markDirtyList(scr);
        markDirtySubHeader();
    } else if (scr == SCR_CIM_PIN_MENU && idx >= 0 && idx <= 3) {
        ws->pinBytes[idx] = static_cast<uint8_t>((static_cast<int>(ws->pinBytes[idx]) + step) & 0xFF);
        g_ui.rowsNeedCheck = true;
        markDirtyList(scr);
    }
}

void cimAdjustUiActivateMenuRow(ScreenId scr, int idx, const VehicleStateSnapshot& st) {
    if (scr == SCR_LED_ENABLE) {
        if (ledEnableInProcIsBusy()) {
            showToast("LED OPERATION RUNNING");
            return;
        }
        const int lampCnt = ledEnableInProcLampCount();
        if (idx == 0) {
            (void)ledEnableInProcRequestRead();
            showToast("READING UEC & REC...");
        } else if (idx == 1) {
            if (!ledEnableInProcIsLoaded()) {
                showToast("READ CAR LIGHTING FIRST");
            } else {
                (void)ledEnableInProcRequestSave();
                showToast("WRITING LED CONFIG...");
            }
        } else if (idx == 2) {
            if (!ledEnableInProcIsLoaded()) showToast("READ CAR LIGHTING FIRST");
            else ledEnableInProcSetAllLamps(true);
        } else if (idx == 3) {
            if (!ledEnableInProcIsLoaded()) showToast("READ CAR LIGHTING FIRST");
            else ledEnableInProcSetAllLamps(false);
        } else if (idx >= 4 && idx < (4 + lampCnt)) {
            const int lIdx = idx - 4;
            if (!ledEnableInProcIsLoaded()) showToast("READ CAR LIGHTING FIRST");
            else if (!ledEnableInProcLampAvailable(lIdx)) showToast("LAMP NOT EQUIPPED");
            else ledEnableInProcToggleLamp(lIdx);
        } else if (idx == (4 + lampCnt)) {
            if (!ledEnableInProcIsLoaded()) showToast("READ CAR LIGHTING FIRST");
            else {
                (void)ledEnableInProcRequestPreview3s();
                showToast("3S LIVE LAMP TEST ($AE)");
            }
        } else if (idx == (5 + lampCnt)) {
            char msg[64] = "";
            const bool ok = ledEnableInProcRestoreStockToEdit(msg, sizeof(msg));
            showToast(msg[0] ? msg : (ok ? "STOCK LOADED - TAP SAVE" : "NO STOCK BACKUP"));
        }
        g_ui.rowsNeedCheck = true;
        markDirtyAll();
        return;
    }

    CimAdjustUiWorkspace* ws = cimUiEnsureWs();
    if (!ws) return;
    cimUiSyncFromEngine(false);

    switch (scr) {
        case SCR_CIM_ADJUST_HOME:
            if (idx == 0) {
                pushScreen(SCR_CIM_KEY_VIEWER, &st);
            } else if (idx == 1) {
                pushScreen(SCR_CIM_5ISK_PAIR, &st);
            } else if (idx == 2) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_SAS_CAL, st);
            } else if (idx == 3) {
                pushScreen(SCR_CIM_SCL_STATUS, &st);
            } else if (idx == 4) {
                cimUiScanSavedBackups();
                pushScreen(SCR_CIM_SERVICE_MENU, &st);
            }
            break;

        case SCR_CIM_KEY_VIEWER: {
            bool openMaster = false;
            gunkV245ActivateCimKeyViewerRow(idx, openMaster);
            if (openMaster) {
                if (!g_dongle.isUsbConnected()) {
                    showToast("WIRED USB-C REQUIRED FOR 179K MASTER BACKUP");
                } else {
                    cimUiLaunchWizard(CWIZ_MASTER_BACKUP, 2U, "CIM MASTER BACKUP", false, st);
                }
            }
            g_ui.rowsNeedCheck = true;
            markDirtyAll();
            break;
        }

        case SCR_CIM_5ISK_PAIR: {
            bool wantApplyModal = false;
            bool openVirginWiz  = false;
            gunkV245ActivateCim5IskRow(idx, wantApplyModal, openVirginWiz);
            if (openVirginWiz) {
                if (!g_dongle.isUsbConnected()) {
                    showToast("WIRED USB-C REQUIRED FOR KEY MARRIAGE");
                } else {
                    cimUiLaunchWizard(CWIZ_HITAG2_KEYS, 3U, "VIRGIN KEY MARRIAGE", false, st);
                }
            } else if (wantApplyModal) {
                char subT[44]{};
                gunkV245Format5IskConfirm(subT, sizeof(subT),
                                          s_gunkModalQuestion, sizeof(s_gunkModalQuestion),
                                          s_gunkModalDetail, sizeof(s_gunkModalDetail));
                openConfirm(UI_CONFIRM_APPLY_5ISK, UI_ACT_APPLY_5ISK, subT);
            }
            g_ui.rowsNeedCheck = true;
            markDirtyAll();
            break;
        }

        case SCR_CIM_SCL_STATUS: {
            bool jumpGunkMods = false;
            gunkV245ActivateCimSclStatusRow(idx, jumpGunkMods);
            if (jumpGunkMods) {
                pushScreen(SCR_GUNK_MODULES_V25, &st);
            }
            g_ui.rowsNeedCheck = true;
            markDirtyAll();
            break;
        }

        case SCR_CIM_NVM_EDIT_MENU: {
            const SaabDiagCimPageWizView& pw = ws->sdSec.pageWiz;
            if (idx == 0) {
                if (!pw.nvmEditReady) {
                    showToast("READ 93LC66A EEPROM FIRST");
                } else {
                    cimUiLaunchWizard(CWIZ_LIVE_EEP_COMMIT, 4U, "WRITE TO CIM", false, st);
                }
            } else if (idx >= 1 && idx <= 4) {
                cimAdjustUiStepper(scr, idx, +1);
            } else if (idx == 5) {
                saabDiagStageCimNvmAdjustment(SD_CIM_NVM_SCL_ENABLE, pw.nvmEditSclEn ? 0 : 1);
            } else if (idx == 6) {
                saabDiagStageCimNvmAdjustment(SD_CIM_NVM_HEAL_MIRRORS, pw.nvmEditHealCrc ? 0 : 1);
            } else if (idx == 7) {
                saabDiagStageCimNvmAdjustment(SD_CIM_NVM_VIRGIN_RESET, pw.nvmEditVirginReset ? 0 : 1);
            } else if (idx == 8) {
                saabDiagStageCimNvmAdjustment(SD_CIM_NVM_KEEP_VIN, pw.nvmEditKeepVin ? 0 : 1);
            } else if (idx == 9) {
                saabDiagStageCimNvmAdjustment(SD_CIM_NVM_KEEP_SCL, pw.nvmEditKeepScl ? 0 : 1);
            } else if (idx >= 10 && idx < 34) {
                const uint8_t k      = static_cast<uint8_t>(idx - 10);
                const uint8_t didOff = k / 8U;
                const uint8_t bit    = k & 7U;
                const uint8_t mask   = (didOff == 0U) ? pw.nvmEdit4A
                                     : ((didOff == 1U) ? pw.nvmEdit4B : pw.nvmEdit4C);
                const bool curOn     = ((mask & (1U << bit)) != 0U);
                saabDiagStageCimNvmAdjustment(static_cast<uint8_t>(SD_CIM_NVM_MASK_BIT_BASE + k), curOn ? 0 : 1);
            }
            cimUiSyncFromEngine(true);
            g_ui.rowsNeedCheck = true;
            markDirtyList(scr);
            markDirtySubHeader();
            break;
        }

        case SCR_CIM_SERVICE_MENU:
            if (idx == 0)      cimUiLaunchServiceWizard(SD_CIM_SVC_PAIR_ECM, st);
            else if (idx == 1) cimUiLaunchServiceWizard(SD_CIM_SVC_MARRY_CIM, st);
            else if (idx == 2) {
                if (!ws->masksSeeded) (void)saabDiagRequestReadMarriageMasks();
                pushScreen(SCR_CIM_BUS_MODS_MENU, &st);
            } else if (idx == 3) {
                (void)saabDiagRequestReadMarriageMasks();
                pushScreen(SCR_CIM_VIN_SYNC_MENU, &st);
            } else if (idx == 4) {
                cimUiScanSavedBackups();
                pushScreen(SCR_CIM_BACKUP_MENU, &st);
            } else if (idx == 5) {
                cimUiLaunchWizard(CWIZ_LIVE_EEP_READ, 4U, "EEPROM CONFIGURATION", false, st);
            } else if (idx == 6) {
                (void)saabDiagRequestReadKeysAndRemotes();
                pushScreen(SCR_CIM_KEYS_MENU, &st);
            }
            break;

        case SCR_CIM_BUS_MODS_MENU:
            if (idx == 0) {
                ws->masksSeeded = false;
                (void)saabDiagRequestReadMarriageMasks();
                showToast("READING $1A 4A..4C...");
            } else if (idx == 1) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_WRITE_MASKS, st);
            } else if (idx >= 2 && idx < 26) {
                const uint8_t k      = static_cast<uint8_t>(idx - 2);
                const uint8_t didOff = k / 8U;
                const uint8_t bit    = static_cast<uint8_t>(1U << (k & 7U));
                if (didOff == 0U)      ws->edit4A ^= bit;
                else if (didOff == 1U) ws->edit4B ^= bit;
                else                   ws->edit4C ^= bit;
                ws->masksSeeded    = true;
                g_ui.rowsNeedCheck = true;
                markDirtyList(scr);
            }
            break;

        case SCR_CIM_VIN_SYNC_MENU:
            if (idx == 0) {
                (void)saabDiagRequestReadMarriageMasks();
                showToast("PROBING MODULE VINS...");
            } else if (idx == 1) {
                const size_t tCnt = saabDiagVinSyncTargetCount();
                const uint32_t fullMask = (tCnt >= 32U) ? 0xFFFFFFFFUL : ((1UL << tCnt) - 1UL);
                if ((ws->vinSyncSelMask & fullMask) == fullMask) ws->vinSyncSelMask = 0U;
                else                                             ws->vinSyncSelMask = fullMask;
                g_ui.rowsNeedCheck = true;
                markDirtyList(scr);
            } else if (idx == 2) {
                if (ws->vinSyncSelMask == 0U) {
                    showToast("SELECT >= 1 MODULE FIRST");
                } else {
                    cimUiLaunchServiceWizard(SD_CIM_SVC_SYNC_VINS, st);
                }
            } else if (idx >= 3) {
                const uint32_t bit = 1UL << static_cast<unsigned>(idx - 3);
                ws->vinSyncSelMask ^= bit;
                g_ui.rowsNeedCheck  = true;
                markDirtyList(scr);
            }
            break;

        case SCR_CIM_KEYS_MENU:
            if (idx == 0) {
                (void)saabDiagRequestReadKeysAndRemotes();
                showToast("READING KEYS ($1A)...");
            } else if (idx == 1) {
                pushScreen(SCR_CIM_PIN_MENU, &st);
            } else if (idx == 2) {
                cimUiLaunchWizard(CWIZ_HITAG2_KEYS, 3U, "KEY PROGRAMMING", false, st);
            } else if (idx == 3) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_SYNC_KEYS_T8, st);
            } else if (idx == 4) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_ERASE_KEYS, st);
            }
            break;

        case SCR_CIM_PIN_MENU:
            if (idx >= 0 && idx <= 3) {
                cimAdjustUiStepper(scr, idx, +1);
            } else if (idx == 4) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_VERIFY_PIN, st);
            } else if (idx == 5) {
                cimUiLaunchServiceWizard(SD_CIM_SVC_WRITE_PIN_EEP, st);
            }
            break;

        case SCR_CIM_BACKUP_MENU:
            if (idx == 0) {
                cimUiScanSavedBackups();
                g_ui.rowsNeedCheck = true;
                markDirtyAll();
                showToast("BACKUPS RESCANNED");
            } else if (idx >= 1 && static_cast<size_t>(idx - 1) < ws->backupCount) {
                ws->selectedBackupIdx = idx - 1;
                const CimSavedBackupEntry& b = ws->backups[ws->selectedBackupIdx];
                cimUiLaunchWizard(CWIZ_RESTORE_3P, 3U,
                                  (b.kind == CIM_BAK_FLASH_179K) ? "RESTORE 179K FLASH" : "RESTORE 512B EEPROM",
                                  false, st);
            }
            break;

        default:
            break;
    }
}

// ---- Instant < BACK / Swipe-Back Handler (Abort Confirm ONLY on Active Write!) ----
bool cimAdjustUiHandleBack(ScreenId scr) {
    if (scr == SCR_LED_ENABLE) {
        if (ledEnableInProcIsWriteActive()) {
            openConfirm(UI_CONFIRM_ABORT_TX, UI_ACT_ABORT_INPROC_WRITE, "ACTIVE UEC/REC WRITE");
            return true;
        }
        return false; // Instant popScreen() when idle or reading!
    }
    if (scr != SCR_CIM_WIZ_PAGE) {
        return false; // Instant popScreen() on all idle menus!
    }
    if (saabDiagCimIsWriteTransmitting()) {
        openConfirm(UI_CONFIRM_ABORT_TX, UI_ACT_ABORT_INPROC_WRITE, "ACTIVE CIM CAN WRITE");
        return true;
    }
    CimAdjustUiWorkspace* ws = s_cimUiPtr;
    if (!ws) return false;
    const SaabDiagCimPageWizView& pw = ws->sdSec.pageWiz;
    if (pw.pfRunning || pw.opRunning) {
        showToast("PLEASE WAIT - READ IN PROGRESS");
        return true;
    }
    // Single-page Commit Wizard or Page 1 -> pop immediately with zero confirmation modal!
    if (ws->flow == CWIZ_LIVE_EEP_COMMIT || ws->curPage <= 1U) {
        cimUiScanSavedBackups();
        g_ui.rowsNeedCheck = true;
        return false; // Instant popScreen()
    }
    // If completed on final page, pop straight back to menu cleanly
    if (ws->curPage >= ws->totalPages && pw.opDone && pw.opSuccess) {
        cimUiScanSavedBackups();
        g_ui.rowsNeedCheck = true;
        return false;
    }
    // Step back 1 page immediately with zero confirmation modal!
    ws->curPage--;
    ws->lastWizHash = 0U;
    markDirtyAll();
    return true;
}

// ---- Guided Instructions for Page 2 of Row 5 & Row 6 Service Wizards --------
void cimUiGetServiceGuidance(const CimAdjustUiWorkspace& ws,
                             const char*& outHead,
                             const char*& outL1,
                             const char*& outL2,
                             const char*& outL3,
                             const char*& outBtn) {
    outHead = "GUIDED CIM SERVICE PROCEDURE";
    outL1   = "Automatic 93LC66A safety backup runs before write.";
    outL2   = "Keep key in ISM (ON, engine OFF, 0 RPM) during procedure.";
    outL3   = "Tap action button below to execute and verify.";
    outBtn  = "EXECUTE >";
    switch (ws.svcKind) {
        case SD_CIM_SVC_SAS_CAL:
            outHead = "CENTER FRONT WHEELS & ZERO SAS";
            outL1   = "1. Park on level ground with front wheels straight ahead.";
            outL2   = "2. Center steering wheel near 0.0 deg and release wheel.";
            outL3   = "3. Tap [ CALIBRATE ] to unlock CIM $27 and zero SAS ($AE 04/05).";
            outBtn  = "CALIBRATE";
            break;
        case SD_CIM_SVC_PAIR_ECM:
            outHead = "PAIR ENGINE ECU (TRIONIC 8) TO CIM";
            outL1   = "1. Saves 93LC66A NVM backup (internal + SD if inserted).";
            outL2   = "2. Unlocks CIM & Trionic 8 via sec_vault ($27) and pairs immo.";
            outL3   = "3. Syncs transponder key table so engine cranking is authorized.";
            outBtn  = "PAIR ECM >";
            break;
        case SD_CIM_SVC_MARRY_CIM:
            outHead = "MARRY REPLACEMENT / VIRGIN CIM";
            outL1   = "1. Saves 93LC66A NVM backup before marriage programming.";
            outL2   = "2. Transfers chassis immobilizer secret & VIN from Trionic 8.";
            outL3   = "3. Applies configured bus module masks ($3B 4A..4C).";
            outBtn  = "MARRY CIM >";
            break;
        case SD_CIM_SVC_DIVORCE_CIM:
            outHead = "DIVORCE / RELEASE INSTALLED CIM";
            outL1   = "1. Saves 93LC66A NVM backup before release.";
            outL2   = ws.divorceKeepScl
                          ? "2. Resets CIM to Factory Virgin while keeping SCL latch."
                          : "2. Resets CIM & SCL marriage state to Factory Virgin.";
            outL3   = "3. Live 93LC66A readback verifies virginized 16-slot CRCs.";
            outBtn  = "DIVORCE CIM >";
            break;
        case SD_CIM_SVC_PAIR_SCL:
            outHead = "PAIR STEERING COLUMN LOCK (SCL)";
            outL1   = "1. Saves 93LC66A NVM backup before SCL pairing.";
            outL2   = "2. Keep key in ISM with column unlocked and stationary.";
            outL3   = "3. Pairs SCL security latch to installed CIM via $27 / $3B.";
            outBtn  = "PAIR SCL >";
            break;
        case SD_CIM_SVC_WRITE_MASKS:
            outHead = "COMMIT CONFIGURED BUS MODULES ($3B 4A..4C)";
            outL1   = "1. Saves 93LC66A NVM backup before updating bus presence masks.";
            outL2   = "2. Writes edited 4A / 4B / 4C configured ECU masks to CIM.";
            outL3   = "3. Eliminates false missing-ECU DTCs after audio/body retrofits.";
            outBtn  = "WRITE MASKS >";
            break;
        case SD_CIM_SVC_SYNC_VINS:
            outHead = "SYNC CHASSIS VIN ACROSS SELECTED MODULES";
            outL1   = "1. Reads authoritative 17-character chassis VIN from CIM.";
            outL2   = "2. Unlocks each selected body/audio/cluster module ($27).";
            outL3   = "3. Programs DID $3B 90 and verifies $1A 90 readback.";
            outBtn  = "SYNC VINS >";
            break;
        case SD_CIM_SVC_SYNC_KEYS_T8:
            outHead = "SYNC CIM TRANSPONDER KEYS TO TRIONIC 8";
            outL1   = "1. Reads active Hitag2 transponder table from CIM.";
            outL2   = "2. Unlocks Trionic 8 ($27) and resynchronizes immobilizer link.";
            outL3   = "3. Resolves P1610 / P1614 after key or ECU service.";
            outBtn  = "SYNC TO T8 >";
            break;
        case SD_CIM_SVC_ERASE_KEYS:
            outHead = "ERASE ALL CIM TRANSPONDER KEYS ($3B 60)";
            outL1   = "1. Saves 93LC66A NVM backup before key erase!";
            outL2   = "2. Authenticates CIM Security PIN and clears key slots.";
            outL3   = "3. Have valid Hitag2 key(s) ready to re-program afterward.";
            outBtn  = "ERASE KEYS >";
            break;
        case SD_CIM_SVC_VERIFY_PIN:
            outHead = "VERIFY CIM 4-BYTE SECURITY PIN ($3B 67)";
            outL1   = "1. Unlocks CIM ($27) and submits entered 4-byte Security PIN.";
            outL2   = "2. Non-destructive live check (zero NVM modification).";
            outL3   = "3. Reports immediate CIM acceptance or NRC code.";
            outBtn  = "VERIFY PIN >";
            break;
        case SD_CIM_SVC_WRITE_PIN_EEP:
            outHead = "WRITE 4-BYTE SECURITY PIN TO 93LC66A";
            outL1   = "1. Reads live 93LC66A & saves safety backup first.";
            outL2   = "2. Stages new 4-byte PIN across dual-bank MCRF4XX mirrors.";
            outL3   = "3. Commits via g_cim_eeprom_write_loader & readback-verifies.";
            outBtn  = "WRITE PIN >";
            break;
        default:
            break;
    }
}

// ---- Wizard Bottom-Bar Layout Helper (Shared by Draw & Tap) -----------------
struct CimWizFooterButtons {
    bool          hasMidBtn = false;
    const char*   leftLbl   = "< BACK";
    UiActionStyle leftSt    = UI_ACT_STYLE_NEUTRAL;
    bool          leftLock  = false;
    const char*   midLbl    = "";
    UiActionStyle midSt     = UI_ACT_STYLE_NEUTRAL;
    bool          midEn     = false;
    const char*   rightLbl  = "NEXT >";
    UiActionStyle rightSt   = UI_ACT_STYLE_PRIMARY;
    bool          rightEn   = false;
};

CimWizFooterButtons cimUiComputeWizButtons(const CimAdjustUiWorkspace& ws) {
    CimWizFooterButtons fb{};
    const SaabDiagCimPageWizView& pw = ws.sdSec.pageWiz;
    const bool busy = pw.pfRunning || pw.opRunning || ws.sdStatus.busy;
    fb.leftLock = pw.opWriteActive;

    // Shared Page 1 Pre-Flight Gate across all multi-page flows
    if (ws.curPage == 1U && ws.flow != CWIZ_LIVE_EEP_COMMIT) {
        if (pw.pfRunning) {
            fb.rightLbl = "CHECKING...";
            fb.rightSt  = UI_ACT_STYLE_DISABLED;
            fb.rightEn  = false;
        } else if (pw.pfDone && pw.pfAllPass) {
            if (ws.flow == CWIZ_MASTER_BACKUP)      fb.rightLbl = "START BACKUP >";
            else if (ws.flow == CWIZ_LIVE_EEP_READ) fb.rightLbl = "READ EEPROM >";
            else if (ws.flow == CWIZ_RESTORE_3P)    fb.rightLbl = "VERIFY TARGET >";
            else                                    fb.rightLbl = "NEXT >";
            fb.rightSt = UI_ACT_STYLE_SUCCESS;
            fb.rightEn = true;
        } else {
            fb.rightLbl = "RETRY GATE";
            fb.rightSt  = UI_ACT_STYLE_WARN;
            fb.rightEn  = true;
        }
        return fb;
    }

    switch (ws.flow) {
        case CWIZ_MASTER_BACKUP:
            if (busy) {
                fb.rightLbl = "BACKING UP...";
                fb.rightSt  = UI_ACT_STYLE_DISABLED;
                fb.rightEn  = false;
            } else if (pw.opDone && pw.opSuccess) {
                fb.rightLbl = "DONE";
                fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                fb.rightEn  = true;
            } else {
                fb.rightLbl = "RETRY BACKUP";
                fb.rightSt  = UI_ACT_STYLE_WARN;
                fb.rightEn  = true;
            }
            break;

        case CWIZ_FW_MOD:
            if (ws.curPage == 2U) {
                if (busy) {
                    fb.rightLbl = "READING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (pw.opDone && pw.opSuccess) {
                    if (pw.fastPathMatched) {
                        fb.hasMidBtn = true;
                        fb.midLbl    = "FULL READ";
                        fb.midSt     = UI_ACT_STYLE_NEUTRAL;
                        fb.midEn     = true;
                    }
                    fb.rightLbl = "NEXT >";
                    fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                    fb.rightEn  = true;
                } else {
                    fb.rightLbl = "RETRY READ";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                }
            } else if (ws.curPage == 3U) {
                if (busy) {
                    fb.rightLbl = "PATCHING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (ws.step3PatchClicked && pw.opDone && pw.opSuccess) {
                    fb.rightLbl = "NEXT >";
                    fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                    fb.rightEn  = true;
                } else {
                    const bool isMod = (ws.sdSec.fwWiz.detectedState == 2U); // CIM_FW_STATE_MODIFIED
                    fb.rightLbl = isMod ? "RESTORE STOCK" : CIM_UI_WIZ_STEP3_BTN;
                    fb.rightSt  = isMod ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_ACCENT;
                    fb.rightEn  = true;
                }
            } else { // Page 4: Flash Updated Module
                if (busy) {
                    fb.rightLbl = "FLASHING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (ws.step4FlashClicked && pw.opDone && pw.opSuccess) {
                    fb.rightLbl = "DONE";
                    fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                    fb.rightEn  = true;
                } else if (ws.step4FlashClicked && pw.opDone && !pw.opSuccess) {
                    fb.rightLbl = "RETRY FLASH";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                } else {
                    fb.rightLbl = "FLASH MODULE";
                    fb.rightSt  = UI_ACT_STYLE_PRIMARY;
                    fb.rightEn  = true;
                }
            }
            break;

        case CWIZ_LIVE_EEP_READ:
            if (busy) {
                fb.rightLbl = "READING...";
                fb.rightSt  = UI_ACT_STYLE_DISABLED;
                fb.rightEn  = false;
            } else if (pw.opDone && pw.opSuccess) {
                fb.rightLbl = "EDIT SETTINGS >";
                fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                fb.rightEn  = true;
            } else {
                fb.rightLbl = "RETRY READ";
                fb.rightSt  = UI_ACT_STYLE_WARN;
                fb.rightEn  = true;
            }
            break;

        case CWIZ_LIVE_EEP_COMMIT:
            if (busy) {
                fb.rightLbl = "WRITING...";
                fb.rightSt  = UI_ACT_STYLE_DISABLED;
                fb.rightEn  = false;
            } else if (ws.commitClicked && pw.opDone && pw.opSuccess) {
                fb.rightLbl = "DONE";
                fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                fb.rightEn  = true;
            } else if (ws.commitClicked && pw.opDone && !pw.opSuccess) {
                fb.rightLbl = "RETRY WRITE";
                fb.rightSt  = UI_ACT_STYLE_WARN;
                fb.rightEn  = true;
            } else {
                fb.rightLbl = "WRITE TO CIM";
                fb.rightSt  = UI_ACT_STYLE_PRIMARY;
                fb.rightEn  = pw.nvmEditReady;
            }
            break;

        case CWIZ_SERVICE_3P:
            if (ws.curPage == 2U) {
                const char *h = nullptr, *l1 = nullptr, *l2 = nullptr, *l3 = nullptr, *btn = nullptr;
                cimUiGetServiceGuidance(ws, h, l1, l2, l3, btn);
                fb.rightLbl = btn;
                fb.rightSt  = (ws.svcKind == SD_CIM_SVC_ERASE_KEYS || ws.svcKind == SD_CIM_SVC_DIVORCE_CIM)
                                  ? UI_ACT_STYLE_WARN
                                  : UI_ACT_STYLE_PRIMARY;
                fb.rightEn  = !busy;
            } else {
                if (busy) {
                    fb.rightLbl = "WORKING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (pw.opDone && pw.opSuccess) {
                    fb.rightLbl = "DONE";
                    fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                    fb.rightEn  = true;
                } else {
                    fb.rightLbl = "RETRY";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                }
            }
            break;

        case CWIZ_HITAG2_KEYS:
            if (ws.curPage == 2U) {
                fb.hasMidBtn = true;
                fb.midLbl    = "PROGRAM KEY";
                fb.midSt     = UI_ACT_STYLE_ACCENT;
                fb.midEn     = !busy;
                fb.rightLbl  = "FINISH >";
                fb.rightSt   = UI_ACT_STYLE_SUCCESS;
                fb.rightEn   = !busy;
            } else {
                fb.rightLbl = busy ? "CLOSING..." : "DONE";
                fb.rightSt  = busy ? UI_ACT_STYLE_DISABLED : UI_ACT_STYLE_SUCCESS;
                fb.rightEn  = !busy;
            }
            break;

        case CWIZ_RESTORE_3P:
            if (ws.curPage == 2U) {
                if (busy) {
                    fb.rightLbl = "VERIFYING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (pw.opDone && pw.opSuccess) {
                    fb.rightLbl = "RESTORE";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                } else {
                    fb.rightLbl = "RETRY VERIFY";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                }
            } else {
                if (busy) {
                    fb.rightLbl = "RESTORING...";
                    fb.rightSt  = UI_ACT_STYLE_DISABLED;
                    fb.rightEn  = false;
                } else if (pw.opDone && pw.opSuccess) {
                    fb.rightLbl = "DONE";
                    fb.rightSt  = UI_ACT_STYLE_SUCCESS;
                    fb.rightEn  = true;
                } else {
                    fb.rightLbl = "RETRY RESTORE";
                    fb.rightSt  = UI_ACT_STYLE_WARN;
                    fb.rightEn  = true;
                }
            }
            break;

        default:
            break;
    }
    return fb;
}

void cimUiTriggerServiceExec(CimAdjustUiWorkspace& ws) {
    uint8_t arg4[4] = { 0U, 0U, 0U, 0U };
    uint32_t maskArg = 0U;
    bool flag = false;
    if (ws.svcKind == SD_CIM_SVC_MARRY_CIM) {
        arg4[0] = ws.edit4A;
        arg4[1] = ws.edit4B;
        arg4[2] = ws.edit4C;
        flag    = ws.masksSeeded;
    } else if (ws.svcKind == SD_CIM_SVC_WRITE_MASKS) {
        maskArg = static_cast<uint32_t>(ws.edit4A) |
                  (static_cast<uint32_t>(ws.edit4B) << 8U) |
                  (static_cast<uint32_t>(ws.edit4C) << 16U);
    } else if (ws.svcKind == SD_CIM_SVC_DIVORCE_CIM) {
        flag = ws.divorceKeepScl;
    } else if (ws.svcKind == SD_CIM_SVC_PAIR_SCL) {
        flag = true;
    } else if (ws.svcKind == SD_CIM_SVC_SYNC_VINS) {
        maskArg = ws.vinSyncSelMask;
    } else if (ws.svcKind == SD_CIM_SVC_VERIFY_PIN || ws.svcKind == SD_CIM_SVC_WRITE_PIN_EEP) {
        memcpy(arg4, ws.pinBytes, 4U);
    }
    saabDiagCimPageWizClearOpLog();
    (void)saabDiagRequestCimServiceExec(ws.svcKind, maskArg, arg4, flag);
}

void cimUiHandlePrimaryWizAction(const VehicleStateSnapshot& st, bool isMidBtn) {
    CimAdjustUiWorkspace* ws = s_cimUiPtr;
    if (!ws) return;
    cimUiSyncFromEngine(true);
    const CimWizFooterButtons fb = cimUiComputeWizButtons(*ws);
    if (isMidBtn) {
        if (!fb.hasMidBtn || !fb.midEn) return;
        audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
        if (ws->flow == CWIZ_FW_MOD && ws->curPage == 2U) {
            saabDiagCimPageWizClearOpLog();
            (void)saabDiagRequestCimFwWizStep2Smart(true); // [ FULL READ ] override
        } else if (ws->flow == CWIZ_HITAG2_KEYS && ws->curPage == 2U) {
            if (ws->sdSec.keyStage == SD_KWIZ_WAIT_REMOTE) {
                (void)saabDiagRequestKeyWizNextKey();
            } else {
                (void)saabDiagRequestKeyWizProgramCurrent();
            }
        }
        ws->lastWizHash = 0U;
        markDirtyAll();
        return;
    }

    if (!fb.rightEn) return;
    audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
    const SaabDiagCimPageWizView& pw = ws->sdSec.pageWiz;

    // Page 1 Pre-Flight Gate advancement
    if (ws->curPage == 1U && ws->flow != CWIZ_LIVE_EEP_COMMIT) {
        if (!(pw.pfDone && pw.pfAllPass)) {
            (void)saabDiagRequestCimWizPreflight(ws->flow == CWIZ_FW_MOD);
            ws->lastWizHash = 0U;
            markDirtyAll();
            return;
        }
        ws->curPage = 2U;
        saabDiagCimPageWizClearOpLog();
        if (ws->flow == CWIZ_MASTER_BACKUP) {
            (void)saabDiagRequestCimMasterBackup();
        } else if (ws->flow == CWIZ_FW_MOD) {
            (void)saabDiagRequestCimFwWizStep2Smart(false);
        } else if (ws->flow == CWIZ_LIVE_EEP_READ) {
            (void)saabDiagRequestCimLiveEepromRead();
        } else if (ws->flow == CWIZ_HITAG2_KEYS) {
            const bool hasPin = (ws->pinBytes[0] || ws->pinBytes[1] || ws->pinBytes[2] || ws->pinBytes[3]);
            ws->keyStartSent  = true;
            (void)saabDiagRequestKeyWizStart(hasPin, ws->pinBytes);
        } else if (ws->flow == CWIZ_RESTORE_3P &&
                   ws->selectedBackupIdx >= 0 &&
                   static_cast<size_t>(ws->selectedBackupIdx) < ws->backupCount) {
            const CimSavedBackupEntry& b = ws->backups[ws->selectedBackupIdx];
            (void)saabDiagRequestCimRestoreVerify(b.path, b.kind == CIM_BAK_FLASH_179K);
        }
        ws->lastWizHash = 0U;
        markDirtyAll();
        return;
    }

    switch (ws->flow) {
        case CWIZ_MASTER_BACKUP:
            if (pw.opDone && pw.opSuccess) {
                cimUiScanSavedBackups();
                g_ui.rowsNeedCheck = true;
                popScreen();
                return;
            }
            saabDiagCimPageWizClearOpLog();
            (void)saabDiagRequestCimMasterBackup();
            break;

        case CWIZ_FW_MOD:
            if (ws->curPage == 2U) {
                if (pw.opDone && pw.opSuccess) {
                    ws->curPage           = 3U;
                    ws->step3PatchClicked = false;
                    saabDiagCimPageWizClearOpLog();
                } else {
                    saabDiagCimPageWizClearOpLog();
                    (void)saabDiagRequestCimFwWizStep2Smart(false);
                }
            } else if (ws->curPage == 3U) {
                if (ws->step3PatchClicked && pw.opDone && pw.opSuccess) {
                    ws->curPage           = 4U;
                    ws->step4FlashClicked = false;
                    saabDiagCimPageWizClearOpLog();
                } else {
                    ws->step3PatchClicked = true;
                    const bool applyMod = (ws->sdSec.fwWiz.detectedState != 2U); // restore stock if already modified
                    saabDiagCimPageWizClearOpLog();
                    (void)saabDiagRequestCimFwWizStep3Patch(applyMod);
                }
            } else { // Page 4
                if (ws->step4FlashClicked && pw.opDone && pw.opSuccess) {
                    cimUiScanSavedBackups();
                    g_ui.rowsNeedCheck = true;
                    popScreen();
                    return;
                }
                ws->step4FlashClicked = true;
                saabDiagCimPageWizClearOpLog();
                (void)saabDiagRequestCimFwWizStep4Flash();
            }
            break;

        case CWIZ_LIVE_EEP_READ:
            if (pw.opDone && pw.opSuccess) {
                cimUiScanSavedBackups();
                // Replace SCR_CIM_WIZ_PAGE with SCR_CIM_NVM_EDIT_MENU so < BACK returns cleanly to SCR_CIM_ADJUST_HOME
                popScreen();
                pushScreen(SCR_CIM_NVM_EDIT_MENU, &st);
                return;
            } else {
                saabDiagCimPageWizClearOpLog();
                (void)saabDiagRequestCimLiveEepromRead();
            }
            break;

        case CWIZ_LIVE_EEP_COMMIT:
            if (ws->commitClicked && pw.opDone && pw.opSuccess) {
                cimUiScanSavedBackups();
                g_ui.rowsNeedCheck = true;
                popScreen();
                return;
            }
            ws->commitClicked = true;
            saabDiagCimPageWizClearOpLog();
            (void)saabDiagRequestCimLiveEepromCommit();
            break;

        case CWIZ_SERVICE_3P:
            if (ws->curPage == 2U) {
                ws->curPage = 3U;
                cimUiTriggerServiceExec(*ws);
            } else {
                if (pw.opDone && pw.opSuccess) {
                    cimUiScanSavedBackups();
                    g_ui.rowsNeedCheck = true;
                    popScreen();
                    return;
                }
                cimUiTriggerServiceExec(*ws);
            }
            break;

        case CWIZ_HITAG2_KEYS:
            if (ws->curPage == 2U) {
                ws->curPage = 3U;
                (void)saabDiagRequestKeyWizFinish();
            } else {
                popScreen();
                return;
            }
            break;

        case CWIZ_RESTORE_3P:
            if (ws->selectedBackupIdx < 0 ||
                static_cast<size_t>(ws->selectedBackupIdx) >= ws->backupCount) {
                popScreen();
                return;
            }
            if (ws->curPage == 2U) {
                const CimSavedBackupEntry& b = ws->backups[ws->selectedBackupIdx];
                if (pw.opDone && pw.opSuccess) {
                    ws->curPage = 3U;
                    saabDiagCimPageWizClearOpLog();
                    (void)saabDiagRequestCimRestoreExecute(b.path, b.kind == CIM_BAK_FLASH_179K);
                } else {
                    saabDiagCimPageWizClearOpLog();
                    (void)saabDiagRequestCimRestoreVerify(b.path, b.kind == CIM_BAK_FLASH_179K);
                }
            } else {
                if (pw.opDone && pw.opSuccess) {
                    popScreen();
                    return;
                }
                const CimSavedBackupEntry& b = ws->backups[ws->selectedBackupIdx];
                saabDiagCimPageWizClearOpLog();
                (void)saabDiagRequestCimRestoreExecute(b.path, b.kind == CIM_BAK_FLASH_179K);
            }
            break;

        default:
            break;
    }
    ws->lastWizHash = 0U;
    markDirtyAll();
}

void cimAdjustUiTapWizard(int16_t x, int16_t y, const VehicleStateSnapshot& st) {
    CimAdjustUiWorkspace* ws = s_cimUiPtr;
    if (!ws) return;
    if (y < 270 || y > 318) return;

    const CimWizFooterButtons fb = cimUiComputeWizButtons(*ws);
    // Left [ < BACK ] button: x = 8..136
    if (x >= 6 && x <= 140) {
        audioEnginePlayUiEvent(UI_AUDIO_BACK);
        if (!cimAdjustUiHandleBack(SCR_CIM_WIZ_PAGE)) {
            popScreen();
        }
        return;
    }
    if (fb.hasMidBtn) {
        // Middle button: x = 146..298, Right button: x = 306..472
        if (x >= 144 && x <= 300) {
            cimUiHandlePrimaryWizAction(st, true);
        } else if (x >= 304 && x <= 474) {
            cimUiHandlePrimaryWizAction(st, false);
        }
    } else {
        // Wide primary button: x = 146..472
        if (x >= 144 && x <= 474) {
            cimUiHandlePrimaryWizAction(st, false);
        }
    }
}

void cimAdjustUiTick(ScreenId scr, uint32_t nowMs, const VehicleStateSnapshot& st) {
    (void)st;
    if (scr == SCR_LED_ENABLE) {
        const uint32_t lseq = ledEnableInProcStateSeq();
        if (lseq != s_ledUiLastSeq) {
            s_ledUiLastSeq     = lseq;
            g_ui.rowsNeedCheck = true;
            markDirtySubHeader();
            markDirtyBody();
        }
        return;
    }

    if (!s_cimUiPtr) return;
    if (!cimAdjustUiIsWizardScreen(scr) && !cimAdjustUiIsMenuScreen(scr)) return;

    const uint32_t prevSeq = s_cimUiPtr->syncedSeq;
    cimUiSyncFromEngine(false);
    const SaabDiagCimPageWizView& pw = s_cimUiPtr->sdSec.pageWiz;
    const bool anim    = pw.pfRunning || (pw.opRunning && pw.opIndeterminate);
    const bool liveSas = (scr == SCR_CIM_WIZ_PAGE) &&
                         (s_cimUiPtr->flow == CWIZ_SERVICE_3P) &&
                         (s_cimUiPtr->svcKind == SD_CIM_SVC_SAS_CAL) &&
                         (s_cimUiPtr->curPage >= 2U);

    uint32_t h = 2166136261UL;
    h = fnvHash(h, s_cimUiPtr->syncedSeq);
    h = fnvHash(h, s_cimUiPtr->curPage);
    h = fnvHash(h, static_cast<uint32_t>(s_cimUiPtr->flow));
    if (anim || liveSas) h = fnvHash(h, nowMs / 95UL);

    if (scr == SCR_CIM_WIZ_PAGE) {
        if (h != s_cimUiPtr->lastWizHash) {
            s_cimUiPtr->lastWizHash = h;
            markDirtySubHeader();
            markDirtyYRange(UI_SUB_BODY_TOP, ICM_LCD_HEIGHT);
        }
    } else if (s_cimUiPtr->syncedSeq != prevSeq) {
        g_ui.rowsNeedCheck = true;
        markDirtySubHeader();
        markDirtyList(scr);
    }
}

// ---- Shared Page-by-Page Wizard Renderer (SCR_CIM_WIZ_PAGE) -----------------
void cimAdjustUiDrawWizard(StripCanvas& c, const VehicleStateSnapshot& st, uint32_t nowMs) {
    (void)st;
    const UiThemePalette& p = g_ui.pal;
    CimAdjustUiWorkspace* ws = s_cimUiPtr;
    if (!ws) return;
    cimUiSyncFromEngine(false);
    const SaabDiagCimPageWizView& pw = ws->sdSec.pageWiz;

    // 1. Recessed Console / Checklist Card (x=8, y=46, w=464, h=222)
    constexpr int kCardX = 8;
    constexpr int kCardY = UI_SUB_BODY_TOP + 3; // 46
    constexpr int kCardW = ICM_LCD_WIDTH - 16;  // 464
    constexpr int kCardH = 222;                 // 46..268

    if (c.intersectsY(kCardY, kCardH)) {
        const char* panelTitle = "SHARED PRE-FLIGHT GATE";
        if (ws->curPage != 1U || ws->flow == CWIZ_LIVE_EEP_COMMIT) {
            if (ws->flow == CWIZ_MASTER_BACKUP) {
                panelTitle = "CIM MASTER BACKUP (INTERNAL + MICROSD)";
            } else if (ws->flow == CWIZ_FW_MOD) {
                panelTitle = (ws->curPage == 2U) ? "FAST FINGERPRINT & 179K BACKUP"
                           : ((ws->curPage == 3U) ? "PATCH CONSOLE & 3-BANK MCRF4XX CRC"
                                                  : "MOD749 FLASH & TRANSIENT DTC CLEAR");
            } else if (ws->flow == CWIZ_LIVE_EEP_READ) {
                panelTitle = "LIVE 93LC66A READ & 16-SLOT CRC HEALTH";
            } else if (ws->flow == CWIZ_LIVE_EEP_COMMIT) {
                panelTitle = "WRITE 93LC66A & LIVE READBACK VERIFY";
            } else if (ws->flow == CWIZ_SERVICE_3P) {
                if (ws->svcKind == SD_CIM_SVC_SAS_CAL) {
                    panelTitle = (ws->curPage == 2U) ? "CENTER WHEELS & LIVE STEERING ANGLE"
                                                     : "STEERING ANGLE CALIBRATION RESULT";
                } else {
                    panelTitle = (ws->curPage == 2U) ? "GUIDED SERVICE ACTION" : "EXECUTION & VERIFICATION";
                }
            } else if (ws->flow == CWIZ_HITAG2_KEYS) {
                panelTitle = (ws->curPage == 2U) ? "HITAG2 TRANSPONDER PROGRAMMING" : "KEY SESSION SUMMARY";
            } else if (ws->flow == CWIZ_RESTORE_3P) {
                panelTitle = (ws->curPage == 2U) ? "VERIFY BACKUP TARGET & CRC" : "RESTORE TO CIM";
            }
        }

        uint32_t rimCol = p.line;
        if (pw.opWriteActive) rimCol = COL_AMBER;
        else if ((ws->curPage == 1U && pw.pfDone && !pw.pfAllPass) ||
                 (ws->curPage > 1U && pw.opDone && !pw.opSuccess)) rimCol = COL_RED;
        else if ((ws->curPage == 1U && pw.pfDone && pw.pfAllPass) ||
                 (ws->curPage > 1U && pw.opDone && pw.opSuccess)) rimCol = COL_EMERALD;

        uiDrawIcmRecessedPanel(c, kCardX, kCardY, kCardW, kCardH, p, panelTitle, rimCol, 7);

        // ---- Page 1: Live 3-Gate (or 4-Gate w/ Auto EEPROM) Pre-Flight Checklist ----
        if (ws->curPage == 1U && ws->flow != CWIZ_LIVE_EEP_COMMIT) {
            const int gateCnt = pw.pfWithAutoEep ? 4 : 3;
            const int rowStep = (gateCnt == 4) ? 47 : 60;
            const int yStart  = kCardY + 26;

            for (int g = 0; g < gateCnt; ++g) {
                const int ry = yStart + g * rowStep;
                const int rh = rowStep - 4;
                if (!c.intersectsY(ry, rh)) continue;

                const uint8_t stVal = pw.pfStepState[g]; // 0=WAIT, 1=RUN, 2=PASS, 3=FAIL
                const char* badge = "WAIT";
                uint32_t bBg = p.card, bBd = p.line, bFg = uiSubtleTextCol(p);
                if (stVal == 1U)      { badge = "RUN";  bBg = 0x2A1C06UL; bBd = COL_AMBER;   bFg = COL_AMBER; }
                else if (stVal == 2U) { badge = "PASS"; bBg = 0x0A2A16UL; bBd = COL_EMERALD; bFg = COL_EMERALD; }
                else if (stVal == 3U) { badge = "FAIL"; bBg = 0x3C0B0BUL; bBd = COL_RED;     bFg = COL_WHITE; }

                const uint32_t rFill = uiBlendRgb(0x0E141AUL, p.panel, 82U);
                c.fillRoundRect(kCardX + 8, ry, kCardW - 16, rh, 5, rFill);
                c.drawRoundRect(kCardX + 8, ry, kCardW - 16, rh, 5,
                                (stVal == 2U || stVal == 3U || stVal == 1U) ? uiBlendRgb(p.line, bBd, 120U) : p.line);
                if (stVal != 0U) {
                    c.fillRoundRect(kCardX + 10, ry + 4, 3, rh - 8, 1, bBd);
                }

                uiDrawIcmPillBadge(c, kCardX + kCardW - 76, ry + (rh - 22) / 2, 60, 22,
                                   badge, bBg, bBd, bFg, &fonts::Font2, 4);

                static const char* const kDefGateNames[4] = {
                    "1. Wired USB-C & Battery",
                    "2. Key in ISM / Bus Awake",
                    "3. CIM VIN & $27 Security",
                    "4. Fresh 93LC66A Safety Backup"
                };
                const char* titleTxt = pw.pfStepLabel[g][0] ? pw.pfStepLabel[g] : kDefGateNames[g];
                const char* subTxt   = pw.pfStepDetail[g][0] ? pw.pfStepDetail[g] : "Waiting...";

                c.setClipRect(kCardX + 18, ry + 1, kCardW - 100, rh - 2);
                c.setTextDatum(ML_DATUM);
                c.setTextColor(p.bright);
                c.drawString(titleTxt, kCardX + 18, ry + ((gateCnt == 4) ? 13 : 16), &g_font24);
                c.setTextColor((stVal == 3U) ? COL_AMBER : uiSubtleTextCol(p));
                c.drawString(subTxt, kCardX + 18, ry + ((gateCnt == 4) ? 31 : 38), &fonts::Font2);
                c.clearClipRect();
            }
        }
        // ---- Row 5 Steering Angle Calibration Page 2: Center Wheels + Live Angle ----
        else if (ws->flow == CWIZ_SERVICE_3P && ws->svcKind == SD_CIM_SVC_SAS_CAL && ws->curPage == 2U) {
            float liveDeg = 0.0f;
            const bool hasSas = saabDiagGetLiveSteeringAngleDeg(liveDeg);
            const bool centered = hasSas && (fabsf(liveDeg) <= 3.0f);

            c.setClipRect(kCardX + 12, kCardY + 24, kCardW - 24, kCardH - 30);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString("Center Front Wheels Straight Ahead", kCardX + 14, kCardY + 40, &g_font24);

            // Live Angle Readout Pill Box
            const int angY = kCardY + 62;
            const int angH = 54;
            const uint32_t angCol = !hasSas ? p.primary : (centered ? COL_EMERALD : COL_AMBER);
            c.fillRoundRect(kCardX + 14, angY, kCardW - 28, angH, 6, uiBlendRgb(0x0B1015UL, p.card, 96U));
            c.drawRoundRect(kCardX + 14, angY, kCardW - 28, angH, 6, angCol);
            c.fillRoundRect(kCardX + 17, angY + 6, 3, angH - 12, 1, angCol);

            c.setTextDatum(ML_DATUM);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString("LIVE STEERING ANGLE", kCardX + 28, angY + angH / 2, &fonts::Font2);

            char angTxt[32];
            if (hasSas) {
                snprintf(angTxt, sizeof(angTxt), "%+.1f DEG", static_cast<double>(liveDeg));
            } else {
                snprintf(angTxt, sizeof(angTxt), "READY (0x245)");
            }
            c.setTextDatum(MR_DATUM);
            c.setTextColor(angCol);
            c.drawString(angTxt, kCardX + kCardW - 24, angY + angH / 2, &g_font30);

            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.primary);
            c.drawString("1. Park on level ground with front wheels straight ahead.", kCardX + 14, kCardY + 136, &fonts::Font2);
            c.drawString("2. Release steering wheel cleanly at center position.", kCardX + 14, kCardY + 160, &fonts::Font2);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString("3. Tap [ CALIBRATE ] below to zero SAS via CIM $27 + $AE 04/05.", kCardX + 14, kCardY + 184, &fonts::Font2);
            c.clearClipRect();
        }
        // ---- Row 6 Service Wizard Page 2: Guided Operator Action Card ----
        else if (ws->flow == CWIZ_SERVICE_3P && ws->curPage == 2U) {
            const char *head = nullptr, *l1 = nullptr, *l2 = nullptr, *l3 = nullptr, *btn = nullptr;
            cimUiGetServiceGuidance(*ws, head, l1, l2, l3, btn);

            c.setClipRect(kCardX + 12, kCardY + 26, kCardW - 24, kCardH - 34);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString(head, kCardX + 14, kCardY + 42, &g_font24);

            char vinInfo[64];
            snprintf(vinInfo, sizeof(vinInfo), "VIN: %s   |   P/N: %s",
                     pw.pfVin[0] ? pw.pfVin : "BENCH",
                     pw.pfPartNum[0] ? pw.pfPartNum : "CIM");
            c.setTextColor(COL_CYAN);
            c.drawString(vinInfo, kCardX + 14, kCardY + 70, &fonts::Font2);

            c.setTextColor(p.primary);
            c.drawString(l1, kCardX + 14, kCardY + 104, &fonts::Font2);
            c.drawString(l2, kCardX + 14, kCardY + 130, &fonts::Font2);
            c.drawString(l3, kCardX + 14, kCardY + 156, &fonts::Font2);

            if (ws->svcKind == SD_CIM_SVC_WRITE_MASKS) {
                char mline[64];
                snprintf(mline, sizeof(mline), "Staged Masks: 4A=0x%02X  4B=0x%02X  4C=0x%02X",
                         ws->edit4A, ws->edit4B, ws->edit4C);
                c.setTextColor(COL_AMBER);
                c.drawString(mline, kCardX + 14, kCardY + 188, &g_font24);
            } else if (ws->svcKind == SD_CIM_SVC_VERIFY_PIN || ws->svcKind == SD_CIM_SVC_WRITE_PIN_EEP) {
                char pline[48];
                snprintf(pline, sizeof(pline), "Staged PIN: %02X %02X %02X %02X",
                         ws->pinBytes[0], ws->pinBytes[1], ws->pinBytes[2], ws->pinBytes[3]);
                c.setTextColor(COL_AMBER);
                c.drawString(pline, kCardX + 14, kCardY + 188, &g_font24);
            }
            c.clearClipRect();
        }
        // ---- Hitag2 Key Programming Page 2 ----
        else if (ws->flow == CWIZ_HITAG2_KEYS && ws->curPage == 2U) {
            c.setClipRect(kCardX + 12, kCardY + 26, kCardW - 24, kCardH - 34);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            char slotLine[56];
            snprintf(slotLine, sizeof(slotLine), "Active Key Count: %u   |   Slot: %u",
                     static_cast<unsigned>(ws->sdSec.keyCount),
                     static_cast<unsigned>(ws->sdSec.currentKeySlot + 1U));
            c.drawString(slotLine, kCardX + 14, kCardY + 46, &g_font24);

            c.setTextColor(COL_AMBER);
            c.drawString(ws->sdSec.keyPrompt[0] ? ws->sdSec.keyPrompt : "Insert key to program in ISM & turn ON.",
                         kCardX + 14, kCardY + 84, &fonts::Font2);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString("1. Place transponder key in ISM ignition switch (ON).", kCardX + 14, kCardY + 118, &fonts::Font2);
            c.drawString("2. Tap [ PROGRAM KEY ] to bind Hitag2 transponder + remote.", kCardX + 14, kCardY + 142, &fonts::Font2);
            c.drawString("3. Repeat for additional keys, then tap [ FINISH > ].", kCardX + 14, kCardY + 166, &fonts::Font2);
            c.clearClipRect();
        }
        // ---- Console Log + Progress Bar Pages ----
        else {
            c.setClipRect(kCardX + 12, kCardY + 24, kCardW - 24, 156);
            c.setTextDatum(ML_DATUM);

            if (pw.logCount == 0U) {
                if (ws->flow == CWIZ_FW_MOD && ws->curPage == 3U) {
                    const SaabDiagCimFwWizardView& fw = ws->sdSec.fwWiz;
                    const bool isMod = (fw.detectedState == 2U);
                    c.setTextColor(p.bright);
                    c.drawString(isMod ? "Detected State: PATCHED (12842079AA)"
                                       : "Detected State: STOCK 12842079AA",
                                 kCardX + 14, kCardY + 42, &g_font24);
                    char crcLine[72];
                    snprintf(crcLine, sizeof(crcLine), "PSRAM 179,712 B CRC32: 0x%08lX  |  3-Bank CRCs: %s",
                             static_cast<unsigned long>(fw.appCrc32),
                             fw.bankCrcsOk ? "OK" : "CHECK");
                    c.setTextColor(COL_CYAN);
                    c.drawString(crcLine, kCardX + 14, kCardY + 72, &fonts::Font2);
                    c.setTextColor(uiSubtleTextCol(p));
                    c.drawString("Target Offsets: 0x0E0578 (11 B) & 0x0E0A02 (7 B)", kCardX + 14, kCardY + 98, &fonts::Font2);
                    c.drawString("Recalculates 3-bank MCRF4XX flash CRCs in PSRAM.", kCardX + 14, kCardY + 122, &fonts::Font2);
                    c.setTextColor(COL_AMBER);
                    c.drawString("Tap button below to patch PSRAM image and view byte diffs.", kCardX + 14, kCardY + 150, &fonts::Font2);
                } else if (ws->flow == CWIZ_FW_MOD && ws->curPage == 4U) {
                    const SaabDiagCimFwWizardView& fw = ws->sdSec.fwWiz;
                    c.setTextColor(p.bright);
                    c.drawString("Ready to Program CIM via Stock MOD749 Loader", kCardX + 14, kCardY + 42, &g_font24);
                    char crcLine[72];
                    snprintf(crcLine, sizeof(crcLine), "Staged 179,712 B CRC32: 0x%08lX  |  Transport: USB-C ISO-TP",
                             static_cast<unsigned long>(fw.appCrc32));
                    c.setTextColor(COL_CYAN);
                    c.drawString(crcLine, kCardX + 14, kCardY + 72, &fonts::Font2);
                    c.setTextColor(uiSubtleTextCol(p));
                    c.drawString("Keep key in ISM (ON, engine OFF) and battery stable.", kCardX + 14, kCardY + 100, &fonts::Font2);
                    c.drawString("Automatically resets CIM, clears $14 DTCs & frees PSRAM.", kCardX + 14, kCardY + 124, &fonts::Font2);
                } else if (ws->flow == CWIZ_LIVE_EEP_COMMIT) {
                    c.setTextColor(p.bright);
                    c.drawString("Write Staged 93LC66A EEPROM Configuration", kCardX + 14, kCardY + 42, &g_font24);
                    char sLine[72];
                    snprintf(sLine, sizeof(sLine), "PIN %02X%02X%02X%02X  |  SCL:%s  |  Masks %02X/%02X/%02X",
                             pw.nvmEditPin4[0], pw.nvmEditPin4[1], pw.nvmEditPin4[2], pw.nvmEditPin4[3],
                             pw.nvmEditSclEn ? "ON" : "OFF",
                             pw.nvmEdit4A, pw.nvmEdit4B, pw.nvmEdit4C);
                    c.setTextColor(COL_CYAN);
                    c.drawString(sLine, kCardX + 14, kCardY + 72, &fonts::Font2);
                    c.setTextColor(uiSubtleTextCol(p));
                    c.drawString("Uploads g_cim_eeprom_write_loader, writes 512 B + 16-slot CRCs,", kCardX + 14, kCardY + 102, &fonts::Font2);
                    c.drawString("and performs live 512/512 byte-for-byte readback verification.", kCardX + 14, kCardY + 126, &fonts::Font2);
                } else {
                    c.setTextColor(uiSubtleTextCol(p));
                    c.drawString(ws->sdStatus.statusText[0] ? ws->sdStatus.statusText : "Ready.",
                                 kCardX + 14, kCardY + 46, &g_font24);
                }
            } else {
                for (uint8_t i = 0U; i < pw.logCount && i < 8U; ++i) {
                    const int ly = kCardY + 34 + static_cast<int>(i) * 19;
                    const char* ln = pw.logLines[i];
                    uint32_t col = p.primary;
                    if (strstr(ln, "FAIL") || strstr(ln, "ERR") || strstr(ln, "ABORT")) col = COL_RED;
                    else if (strstr(ln, "verified") || strstr(ln, "OK") || strstr(ln, "PASS") ||
                             strstr(ln, "COMPLETE") || strstr(ln, "Saved")) col = COL_EMERALD;
                    else if (strstr(ln, "0x0E0578") || strstr(ln, "0x0E0A02") || strstr(ln, "CRC")) col = COL_CYAN;
                    c.setTextColor(col);
                    c.drawString(ln, kCardX + 14, ly, &fonts::Font2);
                }
                if (ws->flow == CWIZ_SERVICE_3P && ws->svcKind == SD_CIM_SVC_SAS_CAL && pw.opDone) {
                    float postDeg = 0.0f;
                    if (saabDiagGetLiveSteeringAngleDeg(postDeg)) {
                        char angRes[48];
                        snprintf(angRes, sizeof(angRes), "Live Post-Calibration Angle: %+.1f deg",
                                 static_cast<double>(postDeg));
                        c.setTextColor(COL_EMERALD);
                        c.drawString(angRes, kCardX + 14, kCardY + 162, &g_font24);
                    }
                }
            }
            c.clearClipRect();

            // Progress Bar inside bottom of Recessed Panel (y = kCardY + 186, h = 24)
            const int pbX = kCardX + 12;
            const int pbY = kCardY + 186;
            const int pbW = kCardW - 24;
            const int pbH = 24;
            const uint32_t fillCol = (pw.opDone && !pw.opSuccess) ? COL_RED
                                   : ((pw.opDone && pw.opSuccess) ? COL_EMERALD : p.primary);
            const uint8_t pct = (pw.opDone && pw.opSuccess && pw.opPercent == 0U) ? 100U : pw.opPercent;
            const uint8_t sweepPhase = static_cast<uint8_t>((nowMs / 12UL) & 0xFFUL);
            uiDrawIcmProgressBar(c, pbX, pbY, pbW, pbH, pct,
                                 pw.opRunning && pw.opIndeterminate, sweepPhase,
                                 p, fillCol);

            char pctTxt[24];
            if (pw.opRunning && pw.opIndeterminate) snprintf(pctTxt, sizeof(pctTxt), "WORKING...");
            else if (pw.opDone && pw.opSuccess)     snprintf(pctTxt, sizeof(pctTxt), "100%% OK");
            else if (pw.opDone && !pw.opSuccess)    snprintf(pctTxt, sizeof(pctTxt), "FAILED");
            else                                    snprintf(pctTxt, sizeof(pctTxt), "%u%%", static_cast<unsigned>(pct));
            c.setTextDatum(MC_DATUM);
            c.setTextColor(COL_WHITE);
            c.drawString(pctTxt, pbX + pbW / 2, pbY + pbH / 2, &fonts::Font2);
        }
    }

    // 2. Uniform Bottom Action Bar (y = 274..314, h = 40, icm2UiFont24() = &g_font24)
    constexpr int kBtnY = 274;
    constexpr int kBtnH = 40;
    if (c.intersectsY(kBtnY, kBtnH)) {
        const CimWizFooterButtons fb = cimUiComputeWizButtons(*ws);
        uiDrawIcmActionBtn(c, 8, kBtnY, 130, kBtnH,
                           fb.leftLock ? "ABORT?" : fb.leftLbl, nullptr,
                           fb.leftLock ? UI_ACT_STYLE_DANGER : fb.leftSt,
                           false, p, &g_font24, &fonts::Font0, 6);
        if (fb.hasMidBtn) {
            uiDrawIcmActionBtn(c, 146, kBtnY, 152, kBtnH,
                               fb.midLbl, nullptr,
                               fb.midEn ? fb.midSt : UI_ACT_STYLE_DISABLED,
                               false, p, &g_font24, &fonts::Font0, 6);
            uiDrawIcmActionBtn(c, 306, kBtnY, 166, kBtnH,
                               fb.rightLbl, nullptr,
                               fb.rightEn ? fb.rightSt : UI_ACT_STYLE_DISABLED,
                               false, p, &g_font24, &fonts::Font0, 6);
        } else {
            uiDrawIcmActionBtn(c, 146, kBtnY, 326, kBtnH,
                               fb.rightLbl, nullptr,
                               fb.rightEn ? fb.rightSt : UI_ACT_STYLE_DISABLED,
                               false, p, &g_font24, &fonts::Font0, 6);
        }
    }
}

#endif // GUNKDIAG_CIM_ADJUST_UI_FRAGMENT_H_
