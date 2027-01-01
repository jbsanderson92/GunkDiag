// =============================================================================
// flasher_ui.cpp - GunkDiag ICM67 5-Step Guided ECU & TCM Flashing Wizard
// -----------------------------------------------------------------------------
// #included by icm2_ui.cpp inside its anonymous namespace (see flasher_ui.h).
// Organizes Read Backup and Flash Calibration / Tune (Trionic 8 1MB .bin,
// Trionic 7 512KB .bin, SPS .gbf, and AW55-50SN TCM packages) into a clean
// 5-step guided flow:
//   STEP 1/5 : Select Action & File
//   STEP 2/5 : Live Pre-Flight Check [Dongle Link, Ignition ON, 0 RPM, VBAT >= 10.7V]
//   STEP 3/5 : Safety Checkpoint & Backup (2s Hold-to-Flash / 1-Tap Read Backup)
//   STEP 4/5 : Live Stage Progress [Auth -> Erase -> Write % & ETA -> Verify]
//   STEP 5/5 : Transient DTC Clear & Key-Cycle Summary
// =============================================================================

// ---- Tunables ------------------------------------------------------------------------
constexpr uint32_t kFuiArmWindowMs      = 8000UL;
constexpr uint32_t kFuiHoldToStartMs    = 2000UL;   // press & hold 2.0 s in Step 3/5 to start erase/write
constexpr uint32_t kFuiAbortArmMs       = 2500UL;   // second [<] within 2.5 s aborts an unlocked stage
constexpr uint16_t kFuiMinReadSupplyMv  = 10700U;   // 11.5 V minimum for read/verify
constexpr uint16_t kFuiMinWriteSupplyMv = 10700U;   // 11.8 V minimum pre-flight gate for erase/write
constexpr uint16_t kFuiGoodSupplyMv     = 12200U;   // 12.2 V+ strong charger/supply threshold
constexpr int      kFuiStatusLines      = 4;
constexpr int      kFuiLineChars        = 72;

// Shared 480x320 center footer dock between [<] (x=6..82) and [>] (x=398..474)
constexpr int      kFuiDockX            = FOOT_BACK_X + FOOT_BACK_W + 6; // 88
constexpr int      kFuiDockW            = (FOOT_NEXT_X - 6) - kFuiDockX; // 304
constexpr int      kFuiDockY            = FOOT_BTN_Y;                    // 244
constexpr int      kFuiDockH            = (FOOT_BTN_H < 46) ? FOOT_BTN_H : 46;

struct FuiWrapCache {
    int     key   = -1;
    int     width = 0;
    uint8_t count = 0;
    char    lines[4][kFuiLineChars]{};
};

struct FuiPreflightEval {
    bool     linkOk      = false;
    bool     ignOk       = false;
    bool     rpmParkOk   = false;
    bool     vbatOk      = false;
    bool     allPass     = false;
    bool     canBenchOvr = false;
    uint16_t minMv       = kFuiMinWriteSupplyMv;
    char     explain1[72]{};
    char     explain2[72]{};
};

struct FlasherUiState {
    bool            scanned              = false;
    FlashScanStatus scanStatus           = FLASH_SCAN_NO_SD;
    int             pkgIdx               = -1;

    // 5-Step Guided Wizard State (Steps 1..3 on SCR_FLASHER_DETAIL; Steps 4..5 on SCR_FLASHER_PROGRESS)
    uint8_t         wizStep              = 1U;   // 1 = Action & File, 2 = Pre-Flight, 3 = Safety & Backup
    FlashMode       chosenMode           = FLASH_MODE_PROGRAM;
    bool            preferPatchMode      = false;
    bool            benchOverride        = false;
    bool            backupDoneThisPkg    = false;
    char            lastBackupFile[64]{};

    // Step 3/5 inline 2-second hold-to-flash state (+ legacy modal compatibility)
    bool            step3TouchHolding    = false;
    bool            step3PhysHolding     = false;
    uint32_t        step3HoldStartMs     = 0UL;

    bool            modalOpen            = false;
    FlashMode       modalMode            = FLASH_MODE_PROGRAM;
    bool            modalEcmDownloadOnly = false;
    bool            armed                = false;
    uint32_t        armUntilMs           = 0;
    bool            touchHolding         = false;
    bool            physHolding          = false;
    uint32_t        holdStartMs          = 0;
    uint32_t        modalHash            = 0;

    // Step 4/5 & Step 5/5 Progress / Summary state
    FlashProgressSnapshot snap{};
    uint32_t        lastSeq              = 0;
    FlashEngineState lastState           = FES_IDLE;
    char            lastStatus[sizeof(FlashProgressSnapshot::statusText)]{};
    char            lines[kFuiStatusLines][kFuiLineChars]{};
    uint8_t         lineCount            = 0;
    uint32_t        abortArmUntil        = 0;
    uint32_t        progHash             = 0;
    bool            prevLocked           = false;
    bool            prevFinished         = false;
    uint32_t        transferStartMs      = 0UL;
    uint32_t        transferStartBytes   = 0UL;
    bool            step5DtcCleared      = false;
    uint32_t        step5DtcClearMs      = 0UL;

    // Detail screen + silent live $1A auto-probe
    uint32_t        detailHash           = 0;
    uint32_t        detailSettleMs       = 0;
    bool            identProbing         = false;
    int             pendingActionIdx     = -1;

    FuiWrapCache    descWrap{};
    FuiWrapCache    warnWrap{};
    FuiWrapCache    modalWarnWrap{};
};

FlasherUiState* s_fuiPtr = nullptr;
FlasherUiState& fuiState() {
    if (!s_fuiPtr) {
        void* p = heap_caps_malloc(sizeof(FlasherUiState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) p = heap_caps_malloc(sizeof(FlasherUiState), MALLOC_CAP_8BIT);
        if (p) s_fuiPtr = new (p) FlasherUiState();
    }
    static FlasherUiState* s_fuiFb = nullptr;
    if (!s_fuiPtr && !s_fuiFb) s_fuiFb = new FlasherUiState();
    return s_fuiPtr ? *s_fuiPtr : *s_fuiFb;
}
#define s_fui (fuiState())

// ---- Small helpers ---------------------------------------------------------------------------
const FlashManifest* fuiPkg() {
    return (s_fui.pkgIdx >= 0) ? flasherPkgManager().get(static_cast<size_t>(s_fui.pkgIdx)) : nullptr;
}

const char* fuiBaseName(const char* path) {
    if (!path || !*path) return "";
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

void fuiCopy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0U) return;
    strncpy(dst, src ? src : "", cap - 1U);
    dst[cap - 1U] = '\0';
}

bool fuiInRect(int16_t x, int16_t y, int rx, int ry, int rw, int rh) {
    return x >= rx && x <= (rx + rw) && y >= ry && y <= (ry + rh);
}

bool fuiInFooterBack(int16_t x, int16_t y) {
    return y >= (FOOT_BTN_Y - 2) && x <= (FOOT_BACK_X + FOOT_BACK_W + 4);
}

bool fuiInFooterNext(int16_t x, int16_t y) {
    return y >= (FOOT_BTN_Y - 2) && x >= (FOOT_NEXT_X - 4);
}

bool fuiInCenterDock(int16_t x, int16_t y) {
    return fuiInRect(x, y, kFuiDockX, kFuiDockY - 2, kFuiDockW, kFuiDockH + 4);
}

bool fuiIsWriteMode(FlashMode m) {
    return (m == FLASH_MODE_PROGRAM) || (m == FLASH_MODE_PATCH);
}

const lgfx::IFont* fuiFitFont(StripCanvas& c, const char* txt, int maxW) {
    return (c.textWidth(txt, &g_font24) <= maxW) ? static_cast<const lgfx::IFont*>(&g_font24)
                                                 : static_cast<const lgfx::IFont*>(&fonts::Font2);
}

void fuiWrap(StripCanvas& c, const char* text, const lgfx::IFont* font, int width, int maxLines,
             int key, FuiWrapCache& cache) {
    if (cache.key == key && cache.width == width) return;
    cache.key   = key;
    cache.width = width;
    cache.count = 0;
    if (!text) return;
    if (maxLines > 4) maxLines = 4;
    const char* p = text;
    char one[2] = {0, 0};
    while (*p && cache.count < maxLines) {
        while (*p == ' ') p++;
        if (!*p) break;
        int w = 0;
        size_t fit = 0, lastSpace = 0;
        while (p[fit] && fit < static_cast<size_t>(kFuiLineChars - 4)) {
            one[0] = p[fit];
            const int cw = c.textWidth(one, font);
            if (w + cw > width) break;
            w += cw;
            if (p[fit] == ' ') lastSpace = fit;
            fit++;
        }
        size_t take = fit;
        if (p[fit] != '\0' && lastSpace > 0) take = lastSpace;
        if (take == 0) take = (fit > 0) ? fit : 1;
        char* out = cache.lines[cache.count];
        memcpy(out, p, take);
        out[take] = '\0';
        p += take;
        cache.count++;
        if (cache.count == maxLines && *p) {
            size_t n = strlen(out);
            while (n > 0) {
                char tmp[kFuiLineChars + 4];
                memcpy(tmp, out, n);
                memcpy(tmp + n, "...", 4);
                if (c.textWidth(tmp, font) <= width) {
                    memcpy(out, tmp, n + 4);
                    break;
                }
                n--;
            }
        }
    }
}

const char* fuiPlainStageTitle(const FlashProgressSnapshot& s) {
    switch (s.state) {
        case FES_IDLE:
        case FES_PRELOAD:         return "Loading & Checking Image...";
        case FES_BUS_OPEN:
        case FES_IDENT:           return "Connecting to ECU ($1A)...";
        case FES_DISABLE_COMM:
        case FES_PROG_MODE:
        case FES_BITRATE:         return "Entering Flash Session ($28/$A5)...";
        case FES_SECURITY:        return "Unlocking Security Access ($27)...";
        case FES_VERIFY_TARGET:   return "Verifying Hardware Compatibility...";
        case FES_LOADER_DOWNLOAD:
        case FES_LOADER_EXEC:     return "Uploading RAM Bootloader...";
        case FES_APP_ERASE:       return "Erasing Target Flash Sectors...";
        case FES_APP_TRANSFER:    return "Writing Calibration Data ($36)...";
        case FES_FINALIZE:
        case FES_RESTORE:         return "Verifying Checksums & Restoring Bus...";
        case FES_READ_MEMORY:     return "Reading Live ECU Flash Memory...";
        case FES_SAVE_DUMP:       return "Saving Backup File to MicroSD...";
        case FES_DONE:            return "Completed Successfully";
        case FES_FAILED:          return "Operation Stopped with Error";
        case FES_ABORTED:         return "Cancelled by User";
        default:                  return "Working...";
    }
}

// Returns active pipeline stage index 0..3: 0=AUTH, 1=ERASE, 2=WRITE/READ, 3=VERIFY
uint8_t fuiPipelineStageIdx(const FlashProgressSnapshot& s) {
    switch (s.state) {
        case FES_IDLE:
        case FES_PRELOAD:
        case FES_BUS_OPEN:
        case FES_IDENT:
        case FES_SECURITY:
        case FES_VERIFY_TARGET:
        case FES_DISABLE_COMM:
        case FES_PROG_MODE:
        case FES_BITRATE:
            return 0U; // 1. AUTH
        case FES_LOADER_DOWNLOAD:
        case FES_LOADER_EXEC:
        case FES_APP_ERASE:
            return 1U; // 2. ERASE
        case FES_APP_TRANSFER:
        case FES_READ_MEMORY:
            return 2U; // 3. WRITE / READ
        case FES_SAVE_DUMP:
        case FES_FINALIZE:
        case FES_RESTORE:
        case FES_DONE:
            return 3U; // 4. VERIFY
        default:
            return 0U;
    }
}

const char* fuiModeLabel(FlashMode m) {
    switch (m) {
        case FLASH_MODE_READ_BACKUP: return "READ BACKUP";
        case FLASH_MODE_DOWNLOAD:    return "READ BACKUP";
        case FLASH_MODE_IDENT:       return "IDENT $1A";
        case FLASH_MODE_DRY_RUN:     return "DRY-RUN VERIFY";
        case FLASH_MODE_PATCH:       return "LIVE PATCH";
        case FLASH_MODE_PROGRAM:     return "FLASH TUNE / CAL";
        default:                     return "FLASHER";
    }
}

uint32_t fuiModeColor(FlashMode m) {
    if (m == FLASH_MODE_PROGRAM) return COL_RED;
    if (m == FLASH_MODE_PATCH)   return COL_AMBER;
    if (m == FLASH_MODE_DRY_RUN) return COL_CYAN;
    return COL_EMERALD;
}

bool fuiStateLocked(const FlashProgressSnapshot& s) {
    return s.running && (s.state == FES_APP_ERASE || s.state == FES_APP_TRANSFER ||
                         s.state == FES_LOADER_DOWNLOAD || s.state == FES_LOADER_EXEC);
}

void fuiPushLine(const char* txt) {
    if (!txt || !*txt) return;
    if (s_fui.lineCount > 0 && strncmp(s_fui.lines[s_fui.lineCount - 1], txt, kFuiLineChars - 1) == 0) return;
    if (s_fui.lineCount == kFuiStatusLines) {
        for (int i = 1; i < kFuiStatusLines; i++) memcpy(s_fui.lines[i - 1], s_fui.lines[i], kFuiLineChars);
        s_fui.lineCount--;
    }
    strncpy(s_fui.lines[s_fui.lineCount], txt, kFuiLineChars - 1);
    s_fui.lines[s_fui.lineCount][kFuiLineChars - 1] = '\0';
    s_fui.lineCount++;
}

void fuiSetWizStep(uint8_t step) {
    if (step < 1U) step = 1U;
    if (step > 3U) step = 3U;
    s_fui.wizStep           = step;
    s_fui.step3TouchHolding = false;
    s_fui.step3PhysHolding  = false;
    s_fui.step3HoldStartMs  = 0UL;
    s_fui.detailHash        = 0;
    markDirtySubHeader();
    markDirtyYRange(UI_SUB_BODY_TOP, ICM_LCD_HEIGHT);
}

void fuiSeedPackageWizardDefaults(const FlashManifest* m) {
    s_fui.wizStep           = 1U;
    s_fui.step3TouchHolding = false;
    s_fui.step3PhysHolding  = false;
    s_fui.step3HoldStartMs  = 0UL;
    s_fui.preferPatchMode   = false;
    if (!m || m->previewOnly || !m->programSupported) {
        s_fui.chosenMode = FLASH_MODE_DOWNLOAD;
        curFrame().selectedIdx = 0;
    } else {
        s_fui.chosenMode = FLASH_MODE_PROGRAM;
        curFrame().selectedIdx = 1;
    }
}

FuiPreflightEval fuiEvaluatePreflight(const FlashManifest* m, const VehicleStateSnapshot& st) {
    FuiPreflightEval ev{};
    const bool writeJob = fuiIsWriteMode(s_fui.chosenMode) && (g_ux.flDryRun == 0U);
    const uint16_t uxMin = uxFlasherMinMv();
    ev.minMv = writeJob ? ((uxMin > kFuiMinWriteSupplyMv) ? uxMin : kFuiMinWriteSupplyMv)
                        : kFuiMinReadSupplyMv;

    const uint8_t busId = m ? flasherBusIdFromName(m->transport.bus) : ICM_BUS_PBUS;
    GunkDongLiveState dls{};
    g_dongle.getLiveState(dls);
    const bool dongleConn = dls.usbAttached && dls.protoReady;
    const bool busLinkOk  = (busId == ICM_BUS_IBUS) ? st.c2LinkOk : st.c1LinkOk;
    ev.linkOk = isGaugeTestMode() || dongleConn || busLinkOk;

    const bool carActiveMotion = (st.rpm > 0U) || (st.speedKph10 > 0U);
    if (carActiveMotion) {
        s_fui.benchOverride = false;
    }
    ev.canBenchOvr = !carActiveMotion;
    ev.rpmParkOk   = isGaugeTestMode() || !carActiveMotion;

    const bool ignSeen = (st.powerMode == ICM_PWR_IGN_ON) ||
                         (st.powerMode == ICM_PWR_RUN_CRANK) ||
                         (st.ign060Word != 0U) ||
                         dls.ignKeyOn ||
                         st.pbusOk ||
                         dls.pbusActive;
    ev.ignOk = isGaugeTestMode() || (!carActiveMotion && (ignSeen || s_fui.benchOverride));

    if (isGaugeTestMode()) {
        ev.vbatOk = true;
    } else if (st.batteryMv >= ev.minMv) {
        ev.vbatOk = true;
    } else if (st.batteryMv == 0U && (s_fui.benchOverride || ignSeen)) {
        ev.vbatOk = true;
    } else {
        ev.vbatOk = false;
    }

    ev.allPass = ev.linkOk && ev.ignOk && ev.rpmParkOk && ev.vbatOk;

    if (!ev.linkOk) {
        fuiCopy(ev.explain1, sizeof(ev.explain1), "CONNECT GUNKDONG USB-C");
        fuiCopy(ev.explain2, sizeof(ev.explain2), "Connect GunkDong to OBD-II port and wired USB-C.");
    } else if (!ev.rpmParkOk) {
        if (st.rpm > 0U) {
            snprintf(ev.explain1, sizeof(ev.explain1), "Engine is running (%u RPM) — turn engine OFF!",
                     static_cast<unsigned>(st.rpm));
        } else {
            fuiCopy(ev.explain1, sizeof(ev.explain1), "Vehicle motion detected — shift to PARK (0 MPH)!");
        }
        fuiCopy(ev.explain2, sizeof(ev.explain2), "Key must be ON with engine stopped (0 RPM).");
    } else if (!ev.vbatOk) {
        if (st.batteryMv > 0U) {
            snprintf(ev.explain1, sizeof(ev.explain1), "Supply voltage %.2fV is below %.1fV minimum gate.",
                     static_cast<double>(st.batteryMv) / 1000.0,
                     static_cast<double>(ev.minMv) / 1000.0);
            fuiCopy(ev.explain2, sizeof(ev.explain2), "Attach a 12V battery charger/maintainer to continue.");
        } else {
            fuiCopy(ev.explain1, sizeof(ev.explain1), "No +12V OBD supply voltage detected yet.");
            fuiCopy(ev.explain2, sizeof(ev.explain2), "Turn Ignition ON, or tap [IGNITION] card for Bench Mode.");
        }
    } else if (!ev.ignOk) {
        fuiCopy(ev.explain1, sizeof(ev.explain1), "Turn Ignition key to ON (engine OFF, 0 RPM).");
        fuiCopy(ev.explain2, sizeof(ev.explain2), "On a desk harness? Tap [2. IGNITION] above for Bench Mode.");
    } else {
        fuiCopy(ev.explain1, sizeof(ev.explain1), "All 4 pre-flight checks PASSED — bus & voltage stable.");
        fuiCopy(ev.explain2, sizeof(ev.explain2), "Tap [NEXT: SAFETY & BACKUP >] below to continue.");
    }
    return ev;
}

void fuiDoScan() {
    if (flasherEngine().isRunning()) {
        showToast("FLASHER BUSY");
        return;
    }
    flasherEngine().clearIdentCache();
    s_fui.identProbing     = false;
    s_fui.pendingActionIdx = -1;
    {
        UiBusyLockScope busyLock("SCANNING ECU FILES...", "Checking /FLASHER/, /ECU_TUNES/, /ECU_DUMPS/ & /FIRMWARE/");
        s_fui.scanStatus = flasherPkgManager().scan();
    }
    s_fui.scanned    = true;
    s_fui.pkgIdx     = -1;
    s_fui.wizStep    = 1U;
    s_fui.descWrap.key = s_fui.warnWrap.key = s_fui.modalWarnWrap.key = -1;
    char msg[36];
    if (s_fui.scanStatus == FLASH_SCAN_NO_SD) {
        snprintf(msg, sizeof(msg), "SD CARD NOT MOUNTED");
    } else if (s_fui.scanStatus == FLASH_SCAN_NO_MEMORY) {
        snprintf(msg, sizeof(msg), "SCAN: OUT OF MEMORY");
    } else {
        snprintf(msg, sizeof(msg), "%u ECU TARGET%s READY", static_cast<unsigned>(flasherPkgManager().count()),
                 flasherPkgManager().count() == 1U ? "" : "S");
    }
    showToast(msg);
    curFrame().selectedIdx = 0;
    curFrame().scrollPx    = 0.0f;
    g_ui.rowsNeedCheck     = true;
    markDirtyAll();
}

void fuiStartJob(FlashMode mode) {
    if (flasherEngine().isRunning()) {
        if (s_fui.identProbing) {
            flasherEngine().requestAbort();
            vTaskDelay(pdMS_TO_TICKS(35));
            s_fui.identProbing = false;
        } else {
            showToast("FLASHER BUSY");
            return;
        }
    }
    FlashMode effMode = mode;
    if (fuiIsWriteMode(effMode) && g_ux.flDryRun != 0U) {
        showToast("SETTINGS DRY-RUN ACTIVE: VERIFY ONLY", 2000UL);
        effMode = FLASH_MODE_DRY_RUN;
    }
    String err;
    const int8_t enfOvr = (g_ux.flEnforcePart != 0U) ? 1 : 0;
    if (!flasherEngine().start(effMode, static_cast<size_t>(s_fui.pkgIdx), err, enfOvr)) {
        char msg[44];
        fuiCopy(msg, sizeof(msg), err.c_str());
        showToast(msg, 2600UL);
        return;
    }
    s_fui.step3TouchHolding  = false;
    s_fui.step3PhysHolding   = false;
    s_fui.step3HoldStartMs   = 0UL;
    s_fui.lineCount          = 0;
    s_fui.lastSeq            = 0;
    s_fui.lastState          = FES_IDLE;
    s_fui.lastStatus[0]      = '\0';
    s_fui.abortArmUntil      = 0;
    s_fui.progHash           = 0;
    s_fui.prevFinished       = false;
    s_fui.transferStartMs    = 0UL;
    s_fui.transferStartBytes = 0UL;
    s_fui.step5DtcCleared    = false;
    s_fui.step5DtcClearMs    = 0UL;
    flasherEngine().getSnapshot(s_fui.snap);
    pushScreen(SCR_FLASHER_PROGRESS);
}

void fuiOpenModal(FlashMode mode, bool ecmDownloadOnly = false) {
    s_fui.chosenMode = ecmDownloadOnly ? FLASH_MODE_DOWNLOAD : mode;
    fuiSetWizStep(2U);
}

void fuiCloseModal() {
    s_fui.modalOpen            = false;
    s_fui.modalEcmDownloadOnly = false;
    s_fui.armed                = false;
    s_fui.touchHolding         = false;
    s_fui.physHolding          = false;
    syncTouchModeForCurrentScreen();
    markDirtyAll();
}

// =============================================================================
// Routing / queries
// =============================================================================
bool flasherUiIsFlasherScreen(ScreenId scr) {
    return scr == SCR_FLASHER_BROWSER || scr == SCR_FLASHER_DETAIL || scr == SCR_FLASHER_PROGRESS;
}

bool flasherUiCapturesNav(ScreenId scr) {
    return s_fui.modalOpen || scr == SCR_FLASHER_DETAIL || scr == SCR_FLASHER_PROGRESS;
}

bool flasherUiModalActive() {
    return s_fui.modalOpen;
}

bool flasherUiBackLocked(ScreenId scr) {
    return scr == SCR_FLASHER_PROGRESS && fuiStateLocked(s_fui.snap);
}

bool flasherUiKeepAwake() {
    return s_fui.modalOpen || s_fui.step3TouchHolding || s_fui.step3PhysHolding || flasherEngine().isRunning();
}

const char* flasherUiTitle(ScreenId scr) {
    if (scr == SCR_FLASHER_BROWSER) {
        return "FLASHER \xC2\xB7 SELECT ECU / FILE";
    }
    if (scr == SCR_FLASHER_DETAIL) {
        if (s_fui.wizStep == 2U) return "STEP 2/5 \xC2\xB7 PRE-FLIGHT CHECK";
        if (s_fui.wizStep == 3U) return "STEP 3/5 \xC2\xB7 SAFETY & BACKUP";
        return "STEP 1/5 \xC2\xB7 ACTION & FILE";
    }
    if (scr == SCR_FLASHER_PROGRESS) {
        return s_fui.snap.finished ? "STEP 5/5 \xC2\xB7 DTC CLEAR & SUMMARY"
                                   : "STEP 4/5 \xC2\xB7 LIVE PROGRESS";
    }
    return "MODULE FLASHER";
}

// =============================================================================
// Browser (menu list)
// =============================================================================
[[maybe_unused]] void flasherUiEnterBrowser() {
    pushScreen(SCR_FLASHER_BROWSER);
    fuiDoScan();
}

int flasherUiBuildBrowserRows(MenuRow* rows, int maxRows) {
    int n = 0;
    FlashPackageManager& pm = flasherPkgManager();
    if (maxRows <= 0) return 0;
    MenuRow& r0 = rows[n++];
    fuiCopy(r0.label, sizeof(r0.label), "Rescan SD ECU & Tune Files");
    if (!s_fui.scanned) {
        snprintf(r0.value, sizeof(r0.value), "SCAN SD");
    } else if (s_fui.scanStatus == FLASH_SCAN_NO_SD) {
        snprintf(r0.value, sizeof(r0.value), "NO SD CARD");
    } else if (pm.skippedCount() > 0U) {
        const uint8_t nPkg  = static_cast<uint8_t>(pm.count() > 99U ? 99U : pm.count());
        const uint8_t nSkip = static_cast<uint8_t>(pm.skippedCount() > 99U ? 99U : pm.skippedCount());
        snprintf(r0.value, sizeof(r0.value), "%u OK %u SKIP", static_cast<unsigned>(nPkg), static_cast<unsigned>(nSkip));
    } else {
        snprintf(r0.value, sizeof(r0.value), "%u FILES", static_cast<unsigned>(pm.count()));
    }
    r0.hasSubmenu  = false;
    r0.placeholder = true;
    for (size_t i = 0; i < pm.count() && n < maxRows; i++) {
        const FlashManifest* m = pm.get(i);
        MenuRow& r = rows[n++];
        fuiCopy(r.label, sizeof(r.label), m->title);
        snprintf(r.value, sizeof(r.value), "[%.4s|%.5s] v%.4s", m->module[0] ? m->module : "ECU", m->transport.bus,
                 m->version[0] ? m->version : "-");
        r.hasSubmenu  = true;
        r.placeholder = false;
    }
    return n;
}

void flasherUiActivateBrowserRow(int idx) {
    if (idx <= 0) {
        fuiDoScan();
        return;
    }
    const int pkg = idx - 1;
    if (pkg >= static_cast<int>(flasherPkgManager().count())) return;
    s_fui.pkgIdx            = pkg;
    s_fui.backupDoneThisPkg = false;
    s_fui.lastBackupFile[0] = '\0';
    s_fui.descWrap.key      = s_fui.warnWrap.key = s_fui.modalWarnWrap.key = -1;
    s_fui.detailHash        = 0;
    s_fui.detailSettleMs    = millis() + 220UL;
    s_fui.pendingActionIdx  = -1;
    pushScreen(SCR_FLASHER_DETAIL);
    fuiSeedPackageWizardDefaults(fuiPkg());
}

void flasherUiDrawBrowserOverlay(StripCanvas& c, int rowCount) {
    if (rowCount > 1) return;
    const UiThemePalette& p = g_ui.pal;
    const int rowH = rowHeightForScreen(SCR_FLASHER_BROWSER);
    const int x    = 8;
    const int w    = ICM_LCD_WIDTH - SCROLLBAR_W - 14;
    const int y    = listStartY(SCR_FLASHER_BROWSER) + rowH + 6;
    const int h    = 104;
    if (!c.intersectsY(y, h)) return;

    const bool errState = s_fui.scanned && (s_fui.scanStatus == FLASH_SCAN_NO_SD || s_fui.scanStatus == FLASH_SCAN_NO_MEMORY);
    uiDrawIcmRecessedPanel(c, x, y, w, h, p, "ECU / TCM FILE FOLDERS", errState ? COL_AMBER : 0U, 8);
    c.setTextDatum(MC_DATUM);
    c.setTextColor(errState ? COL_AMBER : p.primary);
    c.drawString(errState ? "INSERT MICROSD CARD" : "NO TUNE FILES FOUND", x + w / 2, y + 44, &g_font24);

    c.setTextColor(uiSubtleTextCol(p));
    const char* sub = !s_fui.scanned ? "Tap Rescan above to discover T8 / T7 / TCM files"
                    : (s_fui.scanStatus == FLASH_SCAN_NO_SD) ? "Insert MicroSD with /ECU_TUNES/ or /FLASHER/"
                    : "Place T8 1MB .bin, T7 512KB .bin, or /FLASHER/ pkg on SD";
    c.drawString(sub, x + w / 2, y + 76, &fonts::Font2);
}

// =============================================================================
// Step 1/5 -> Step 3/5 Navigation & Action Helpers
// =============================================================================
void flasherUiSwipeDetail(int16_t deltaX) {
    if (s_fui.modalOpen || s_fui.wizStep != 1U) return;
    const size_t cnt = flasherPkgManager().count();
    if (cnt == 0U) return;
    if (cnt == 1U) {
        showToast("1/1 TARGET FILE", 900UL);
        return;
    }
    const int c = static_cast<int>(cnt);
    int idx = (s_fui.pkgIdx >= 0 && s_fui.pkgIdx < c) ? s_fui.pkgIdx : 0;
    if (deltaX < 0)      idx = (idx + 1) % c;
    else if (deltaX > 0) idx = (idx + c - 1) % c;
    else return;

    s_fui.pkgIdx            = idx;
    s_fui.backupDoneThisPkg = false;
    s_fui.lastBackupFile[0] = '\0';
    s_fui.descWrap.key      = -1;
    s_fui.warnWrap.key      = -1;
    s_fui.modalWarnWrap.key = -1;
    s_fui.detailHash        = 0;
    s_fui.detailSettleMs    = millis() + 250UL;
    s_fui.pendingActionIdx  = -1;
    fuiSeedPackageWizardDefaults(fuiPkg());
    if (g_ui.depth >= 2U && g_ui.stack[g_ui.depth - 2U].screen == SCR_FLASHER_BROWSER) {
        g_ui.stack[g_ui.depth - 2U].selectedIdx = idx + 1;
    }
    g_displayHw.armPageTransition((deltaX < 0) ? -1 : +1,
                                  UI_SUB_BODY_TOP, UI_BODY_BOT,
                                  g_ux.transStyle, g_ui.pal.primary);
    markDirtyYRange(UI_CONTENT_TOP, ICM_LCD_HEIGHT);
}

bool fuiSelectModeAndAdvanceStep2(FlashMode wantedMode, const VehicleStateSnapshot& st) {
    (void)st;
    const FlashManifest* m = fuiPkg();
    if (!m) {
        showToast("SELECT A FILE FIRST");
        return false;
    }
    if (fuiIsWriteMode(wantedMode)) {
        const uint8_t busId = flasherBusIdFromName(m->transport.bus);
        FlashLiveIdent liveId{};
        const bool hasLive = flasherEngine().getCachedIdent(busId, static_cast<uint16_t>(m->transport.txId), liveId);
        if (flasherHwMismatch(*m, hasLive && liveId.hasEndModelPn, liveId.endModelPn)) {
            showToast("BLOCKED: ECU PART NUMBER MISMATCH", 2600UL);
            return false;
        }
        if (m->previewOnly || !m->programSupported) {
            showToast("READ-ONLY TARGET: USE READ BACKUP", 2400UL);
            return false;
        }
    }
    s_fui.chosenMode = wantedMode;
    curFrame().selectedIdx = fuiIsWriteMode(wantedMode) ? 1 : 0;
    fuiSetWizStep(2U);
    return true;
}

void flasherUiActivateDetail(int idx, const VehicleStateSnapshot& st) {
    const FlashManifest* m = fuiPkg();
    if (!m) return;
    if (idx == 0) {
        (void)fuiSelectModeAndAdvanceStep2(FLASH_MODE_DOWNLOAD, st);
    } else {
        const FlashMode wm = (s_fui.preferPatchMode && m->patchSigCount > 0U) ? FLASH_MODE_PATCH : FLASH_MODE_PROGRAM;
        (void)fuiSelectModeAndAdvanceStep2(wm, st);
    }
}

void flasherUiTapDetail(int16_t x, int16_t y, const VehicleStateSnapshot& st) {
    // Handled directly in flasherUiHandleNav (flasherUiCapturesNav == true on SCR_FLASHER_DETAIL);
    // kept as clean delegation fallback.
    NavEvent tapEv{};
    tapEv.type = NAV_TAP;
    tapEv.x    = x;
    tapEv.y    = y;
    flasherUiHandleNav(tapEv, millis(), st);
}

// =============================================================================
// STEP 1/5, STEP 2/5 & STEP 3/5 Drawing (SCR_FLASHER_DETAIL)
// =============================================================================
void fuiDrawStep1SelectAction(StripCanvas& c, const FlashManifest* m, const UiThemePalette& p) {
    const uint32_t hairline = uiBlendRgb(0x2D3843UL, p.line, 110U);
    const uint8_t  busId    = flasherBusIdFromName(m->transport.bus);
    FlashLiveIdent liveId{};
    const bool hasLive = flasherEngine().getCachedIdent(busId, static_cast<uint16_t>(m->transport.txId), liveId);
    const bool hwBad   = flasherHwMismatch(*m, hasLive && liveId.hasEndModelPn, liveId.endModelPn);
    const bool isT8Bin = (strcasecmp(m->protocol.type, FLASHER_PROTO_TRIONIC8_BIN) == 0);
    const bool isT7Bin = (strcasecmp(m->protocol.type, FLASHER_PROTO_TRIONIC7_BIN) == 0);
    const bool canProg = !m->previewOnly && m->programSupported && !hwBad;

    // 0. v2.4.6 Step-1 Amber Pre-Car Verification Banner (y = 44..61, h = 17)
    if (c.intersectsY(44, 18)) {
        c.fillRoundRect(8, 44, 464, 17, 4, 0x2A1C06UL);
        c.drawRoundRect(8, 44, 464, 17, 4, COL_AMBER);
        c.setTextDatum(MC_DATUM);
        c.setTextColor(COL_AMBER);
        c.drawString("v3.0.0 SAFETY: 12.5-14.2V Battery Charger + Staged USB/BLE + Backup Req",
                     240, 52, &fonts::Font0);
    }

    // 1. Selected File & Live ECU Summary Card (y = 63..121, h = 58)
    const int cardX = 8, cardY = 63, cardW = 464, cardH = 58;
    if (c.intersectsY(cardY, cardH)) {
        const uint32_t barCol   = hwBad ? COL_RED : (m->previewOnly ? COL_CYAN : p.primary);
        const uint32_t cardFill = uiBlendRgb(0x10161CUL, p.panel, 88U);
        c.fillRoundRect(cardX, cardY, cardW, cardH, 5, cardFill);
        c.drawRoundRect(cardX, cardY, cardW, cardH, 5, uiBlendRgb(hairline, barCol, 96U));
        c.fillRoundRect(cardX + 3, cardY + 5, 3, cardH - 10, 1, barCol);

        int rightEdge = cardX + cardW - 8;
        const size_t totalPkgs = flasherPkgManager().count();
        if (totalPkgs > 0U) {
            char pgBuf[24];
            snprintf(pgBuf, sizeof(pgBuf), "%d/%u >", s_fui.pkgIdx + 1, static_cast<unsigned>(totalPkgs));
            uiDrawIcmPillBadge(c, rightEdge - 60, cardY + 3, 60, 18, pgBuf,
                               uiRecessedWellCol(p), hairline, p.primary, &fonts::Font2, 4);
            rightEdge -= 66;
        }

        char modPill[24];
        snprintf(modPill, sizeof(modPill), "%.4s \xC2\xB7 %.5s",
                 m->module[0] ? m->module : "ECU", m->transport.bus);
        const int mpW = min(98, static_cast<int>(c.textWidth(modPill, &fonts::Font2)) + 14);
        uiDrawIcmPillBadge(c, rightEdge - mpW, cardY + 3, mpW, 18, modPill,
                           uiRecessedWellCol(p), uiBlendRgb(hairline, p.primary, 110U), p.bright, &fonts::Font2, 4);
        rightEdge -= (mpW + 8);

        const int titleX = cardX + 13;
        const int titleW = rightEdge - titleX;
        if (titleW > 16) {
            c.setClipRect(titleX, cardY + 1, titleW, 21);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString(m->title, titleX, cardY + 11, fuiFitFont(c, m->title, titleW));
            c.clearClipRect();
        }

        // Recessed metadata + live $1A match well
        const int wellX = cardX + 10, wellY = cardY + 22, wellW = cardW - 18, wellH = 33;
        c.fillRoundRect(wellX, wellY, wellW, wellH, 4, uiRecessedWellCol(p));
        c.drawRoundRect(wellX, wellY, wellW, wellH, 4, hairline);

        char l1[108], l2[108];
        const uint32_t flashKb = (flasherManifestFlashBytes(*m) + 512UL) / 1024UL;
        TrionicBinMeta tMeta{};
        if ((isT8Bin || isT7Bin) && !m->previewOnly && trionicGetCachedMeta(m->id, tMeta)) {
            snprintf(l1, sizeof(l1), "P/N %s  \xC2\xB7  SW %s  \xC2\xB7  %lu KB%s%s",
                     tMeta.partNumber[0] ? tMeta.partNumber : "--",
                     tMeta.swId[0] ? tMeta.swId : "-",
                     static_cast<unsigned long>(flashKb),
                     tMeta.embeddedVin[0] ? "  \xC2\xB7  VIN " : "",
                     tMeta.embeddedVin[0] ? tMeta.embeddedVin : "");
        } else {
            snprintf(l1, sizeof(l1), "P/N %s  \xC2\xB7  v%s  \xC2\xB7  %lu KB  \xC2\xB7  TX 0x%03lX / RX 0x%03lX",
                     m->partNumber[0] ? m->partNumber : "--",
                     m->version[0] ? m->version : "-",
                     static_cast<unsigned long>(flashKb),
                     static_cast<unsigned long>(m->transport.txId),
                     static_cast<unsigned long>(m->transport.rxId));
        }

        const char* idState = (s_fui.identProbing && flasherEngine().isRunning()) ? "Probing Live ECU ($1A)..."
                            : hwBad ? "WARNING: ECU Part # Mismatch!"
                            : (hasLive && liveId.responded) ? "Live ECU Detected & Compatible"
                            : (m->previewOnly ? "Live ECU Backup Target Ready" : "Ready (Swipe L/R to switch file)");
        if (hasLive && (liveId.hasEndModelPn || liveId.hasCalPn)) {
            snprintf(l2, sizeof(l2), "LIVE ECU: PN %lu   |   %s",
                     static_cast<unsigned long>(liveId.hasEndModelPn ? liveId.endModelPn : liveId.calPn),
                     idState);
        } else {
            snprintf(l2, sizeof(l2), "%s", idState);
        }

        c.setClipRect(wellX + 6, wellY + 2, wellW - 12, 17);
        c.setTextDatum(TL_DATUM);
        c.setTextColor(p.bright);
        c.drawString(l1, wellX + 7, wellY + 3, &fonts::Font2);
        c.clearClipRect();

        c.setClipRect(wellX + 6, wellY + 20, wellW - 12, 17);
        c.setTextColor(hwBad ? COL_RED : ((hasLive && liveId.responded) ? COL_EMERALD : p.primary));
        c.drawString(l2, wellX + 7, wellY + 21, &fonts::Font2);
        c.clearClipRect();
    }

    // 2. Option / Protection Mode Bar (y = 123..157, h = 34)
    if (c.intersectsY(123, 35)) {
        if (isT8Bin && !m->previewOnly) {
            const bool fullClone = trionicIsFullCloneUnlocked();
            uiDrawIcmActionBtn(c, 8, 124, 464, 33,
                               fullClone ? "T8 MODE: FULL 1MB CLONE (WRITES BOOT + VIN/IMMO)"
                                         : "T8 MODE: SAFE TUNE + OS (BOOT & VIN/IMMO PROTECTED)",
                               nullptr,
                               fullClone ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_SUCCESS,
                               false, p, &fonts::Font2, &fonts::Font0, 5);
        } else if (m->patchSigCount > 0U && canProg) {
            uiDrawIcmActionBtn(c, 8, 124, 464, 33,
                               s_fui.preferPatchMode ? "WRITE MODE: FAST LIVE PATCH (TAP FOR FULL FLASH)"
                                                     : "WRITE MODE: FULL CALIBRATION FLASH (TAP FOR PATCH)",
                               nullptr,
                               s_fui.preferPatchMode ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_ACCENT,
                               false, p, &fonts::Font2, &fonts::Font0, 5);
        } else {
            uiDrawIcmActionBtn(c, 8, 124, 464, 33,
                               "NON-DESTRUCTIVE CHECK: RUN DRY-RUN VERIFY ($10 / $27 ONLY)",
                               nullptr,
                               (s_fui.chosenMode == FLASH_MODE_DRY_RUN) ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_NEUTRAL,
                               s_fui.chosenMode == FLASH_MODE_DRY_RUN, p, &fonts::Font2, &fonts::Font0, 5);
        }
    }

    // 3. Two Large ICM67 Action Selection Cards (y = 161..238, h = 77)
    if (c.intersectsY(161, 78)) {
        const bool selRead  = !fuiIsWriteMode(s_fui.chosenMode) && (s_fui.chosenMode != FLASH_MODE_DRY_RUN);
        const bool selWrite = fuiIsWriteMode(s_fui.chosenMode);
        const char* readSub = isT8Bin ? "Save 1 MB .BIN to SD"
                            : isT7Bin ? "Save 512 KB .BIN to SD"
                                      : "Save Live ECU Dump";
        const char* writeTitle = (s_fui.preferPatchMode && m->patchSigCount > 0U) ? "LIVE PATCH" : "FLASH TUNE";
        const char* writeSub   = hwBad ? "Blocked: HW Mismatch"
                               : (!canProg ? "Read-Only Target"
                               : (isT8Bin && trionicIsFullCloneUnlocked() ? "Clone Full 1 MB .BIN"
                                                                          : "Write & Verify Cal"));

        uiDrawIcmActionBtn(c, 8, 161, 228, 76,
                           "READ BACKUP", readSub,
                           selRead ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_ACCENT,
                           selRead, p, &g_font24, &fonts::Font2, 7);

        uiDrawIcmActionBtn(c, 244, 161, 228, 76,
                           writeTitle, writeSub,
                           !canProg ? UI_ACT_STYLE_DISABLED
                                    : (selWrite ? UI_ACT_STYLE_DANGER : UI_ACT_STYLE_WARN),
                           selWrite && canProg, p, &g_font24, &fonts::Font2, 7);
    }

    // 4. Center Footer Dock CTA (x = 88..392, y = 244..290)
    if (c.intersectsY(kFuiDockY, kFuiDockH)) {
        const char* dockLbl = fuiIsWriteMode(s_fui.chosenMode) ? "FLASH: PRE-FLIGHT >"
                            : (s_fui.chosenMode == FLASH_MODE_DRY_RUN ? "VERIFY: PRE-FLIGHT >"
                                                                      : "BACKUP: PRE-FLIGHT >");
        uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                           dockLbl, nullptr, UI_ACT_STYLE_PRIMARY, false, p,
                           fuiFitFont(c, dockLbl, kFuiDockW - 14), &fonts::Font0, 7);
    }
}

void fuiDrawStep2Preflight(StripCanvas& c, const FlashManifest* m, const VehicleStateSnapshot& st,
                           const UiThemePalette& p) {
    const FuiPreflightEval ev = fuiEvaluatePreflight(m, st);
    const uint32_t hairline   = uiBlendRgb(0x2D3843UL, p.line, 110U);
    const uint8_t  busId      = m ? flasherBusIdFromName(m->transport.bus) : ICM_BUS_PBUS;

    struct GateBox {
        int         x, y, w, h;
        const char* title;
        char        status[26];
        bool        ok;
        bool        warnMode;
    };
    GateBox g[4]{};
    g[0] = { 8,   45, 228, 53, "1. DONGLE LINK", "", ev.linkOk, false };
    snprintf(g[0].status, sizeof(g[0].status), ev.linkOk
                 ? ((busId == ICM_BUS_IBUS) ? "PASS \xC2\xB7 I-BUS READY" : "PASS \xC2\xB7 P-BUS READY")
                 : "WAIT \xC2\xB7 PLUG DONGLE");

    g[1] = { 244, 45, 228, 53, "2. IGNITION ON", "", ev.ignOk, s_fui.benchOverride };
    snprintf(g[1].status, sizeof(g[1].status), s_fui.benchOverride ? "PASS \xC2\xB7 BENCH MODE"
                 : (ev.ignOk ? "PASS \xC2\xB7 KEY ON" : "WAIT \xC2\xB7 TAP=BENCH"));

    g[2] = { 8,  102, 228, 53, "3. ENGINE 0 RPM", "", ev.rpmParkOk, false };
    if (ev.rpmParkOk) {
        snprintf(g[2].status, sizeof(g[2].status), "PASS \xC2\xB7 0 RPM PARK");
    } else if (st.rpm > 0U) {
        snprintf(g[2].status, sizeof(g[2].status), "STOP! %u RPM", static_cast<unsigned>(st.rpm));
    } else {
        snprintf(g[2].status, sizeof(g[2].status), "STOP! MOVING");
    }

    g[3] = { 244, 102, 228, 53, "4. BATTERY >= 10.7V", "", ev.vbatOk, false };
    if (st.batteryMv > 0U) {
        snprintf(g[3].status, sizeof(g[3].status), "%s \xC2\xB7 %.2f V",
                 ev.vbatOk ? "PASS" : "LOW!", static_cast<double>(st.batteryMv) / 1000.0);
    } else {
        snprintf(g[3].status, sizeof(g[3].status), ev.vbatOk ? "PASS \xC2\xB7 BENCH 12V" : "WAIT \xC2\xB7 --.-- V");
    }

    for (int i = 0; i < 4; ++i) {
        if (!c.intersectsY(g[i].y, g[i].h)) continue;
        const uint32_t acc = g[i].ok ? (g[i].warnMode ? COL_AMBER : COL_EMERALD) : COL_RED;
        const uint32_t bg  = g[i].ok ? (g[i].warnMode ? 0x221805UL : 0x0A2214UL) : 0x280B0EUL;
        c.fillRoundRect(g[i].x, g[i].y, g[i].w, g[i].h, 5, bg);
        c.drawRoundRect(g[i].x, g[i].y, g[i].w, g[i].h, 5, acc);
        c.fillRoundRect(g[i].x + 3, g[i].y + 6, 3, g[i].h - 12, 1, acc);

        c.setTextDatum(TL_DATUM);
        c.setTextColor(uiSubtleTextCol(p));
        c.drawString(g[i].title, g[i].x + 12, g[i].y + 6, &fonts::Font2);

        c.setTextColor(g[i].ok ? (g[i].warnMode ? COL_AMBER : COL_EMERALD) : COL_WHITE);
        c.drawString(g[i].status, g[i].x + 12, g[i].y + 26, &fonts::Font2);
    }

    // Plain-English Diagnostic Guidance Panel (y = 160..238, h = 78)
    if (c.intersectsY(160, 78)) {
        const uint32_t bd = ev.allPass ? COL_EMERALD : COL_AMBER;
        c.fillRoundRect(8, 160, 464, 78, 5, uiBlendRgb(0x10161CUL, p.panel, 92U));
        c.drawRoundRect(8, 160, 464, 78, 5, uiBlendRgb(hairline, bd, 140U));

        char hdr[64];
        snprintf(hdr, sizeof(hdr), "SELECTED: %s  \xC2\xB7  %s",
                 fuiModeLabel(s_fui.chosenMode), m ? m->module : "ECU");
        c.setTextDatum(TL_DATUM);
        c.setTextColor(ev.allPass ? COL_EMERALD : COL_AMBER);
        c.drawString(hdr, 18, 167, &fonts::Font2);

        c.setTextColor(p.bright);
        c.setClipRect(16, 187, 448, 18);
        c.drawString(ev.explain1, 18, 188, &fonts::Font2);
        c.clearClipRect();

        c.setTextColor(uiSubtleTextCol(p));
        c.setClipRect(16, 208, 448, 18);
        c.drawString(ev.explain2, 18, 209, &fonts::Font2);
        c.clearClipRect();
    }

    // Center Footer Dock CTA
    if (c.intersectsY(kFuiDockY, kFuiDockH)) {
        const char* lbl = ev.allPass ? "NEXT: SAFETY CHECK >" : "WAITING ON PRE-FLIGHT";
        uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                           lbl, nullptr,
                           ev.allPass ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED,
                           false, p, fuiFitFont(c, lbl, kFuiDockW - 14), &fonts::Font0, 7);
    }
}

void fuiDrawStep3SafetyCheckpoint(StripCanvas& c, const FlashManifest* m, const VehicleStateSnapshot& st,
                                  const UiThemePalette& p, uint32_t nowMs) {
    (void)st;
    const uint32_t hairline = uiBlendRgb(0x2D3843UL, p.line, 110U);
    const bool writeJob     = fuiIsWriteMode(s_fui.chosenMode);
    const bool isT8Bin      = m && (strcasecmp(m->protocol.type, FLASHER_PROTO_TRIONIC8_BIN) == 0);
    const bool isTcm        = m && (strcasecmp(m->module, "TCM") == 0);
    const bool fullClone    = isT8Bin && trionicIsFullCloneUnlocked();

    // 1. 3-Layer Safety Checkpoint Summary Card (y = 45..156, h = 111)
    if (c.intersectsY(45, 112)) {
        const uint32_t bd = writeJob ? (fullClone ? COL_AMBER : p.primary) : COL_EMERALD;
        c.fillRoundRect(8, 45, 464, 111, 5, uiBlendRgb(0x10161CUL, p.panel, 88U));
        c.drawRoundRect(8, 45, 464, 111, 5, uiBlendRgb(hairline, bd, 130U));
        c.fillRoundRect(11, 51, 3, 99, 1, bd);

        char topLine[80];
        snprintf(topLine, sizeof(topLine), "%s  \xC2\xB7  %s",
                 fuiModeLabel(s_fui.chosenMode), m ? m->title : "ECU");
        c.setClipRect(18, 49, 444, 20);
        c.setTextDatum(TL_DATUM);
        c.setTextColor(p.bright);
        c.drawString(topLine, 20, 51, &fonts::Font2);
        c.clearClipRect();

        c.drawFastHLine(18, 72, 442, hairline);

        c.setTextColor(COL_EMERALD);
        c.drawString("[ARMED] Power-Loss Guardian: WAL + Dongle +12V $3E Session Hold", 20, 78, &fonts::Font2);

        if (!writeJob) {
            c.setTextColor(COL_CYAN);
            c.drawString("[SAFE]  Read-Only Operation: Zero flash erase or write commands", 20, 99, &fonts::Font2);
        } else if (isT8Bin && !fullClone) {
            c.setTextColor(COL_EMERALD);
            c.drawString("[SAFE]  T8 Guard: Bootblock & VIN/Immo NVRAM (0x00000-0x1FFFF) Kept", 20, 99, &fonts::Font2);
        } else if (isT8Bin && fullClone) {
            c.setTextColor(COL_AMBER);
            c.drawString("[CLONE] Full 1MB Clone: Overwrites Boot + VIN/Immobilizer NVRAM!", 20, 99, &fonts::Font2);
        } else if (isTcm) {
            c.setTextColor(COL_EMERALD);
            c.drawString("[SAFE]  AW55 TCM Guard: Calibration Sector Only (OS Untouched)", 20, 99, &fonts::Font2);
        } else {
            c.setTextColor(COL_EMERALD);
            c.drawString("[SAFE]  Integrity Guard: CRC-32 & Part Number Verified Pre-Erase", 20, 99, &fonts::Font2);
        }

        char bakLine[88];
        if (s_fui.backupDoneThisPkg && s_fui.lastBackupFile[0]) {
            snprintf(bakLine, sizeof(bakLine), "[READY] Session Backup Saved: %s", s_fui.lastBackupFile);
            c.setTextColor(COL_EMERALD);
        } else if (writeJob) {
            snprintf(bakLine, sizeof(bakLine), "[TIP]   Need a stock backup first? Tap [READ BACKUP FIRST] below.");
            c.setTextColor(uiSubtleTextCol(p));
        } else {
            snprintf(bakLine, sizeof(bakLine), "[DEST]  Saves verified binary dump directly to MicroSD.");
            c.setTextColor(uiSubtleTextCol(p));
        }
        c.setClipRect(18, 120, 444, 20);
        c.drawString(bakLine, 20, 121, &fonts::Font2);
        c.clearClipRect();
    }

    // 2. Step 3/5 Action & 2-Second Hold Bar (y = 160..238)
    const bool holding = writeJob && (s_fui.step3TouchHolding || s_fui.step3PhysHolding);
    uint8_t holdPct = 0U;
    if (holding) {
        const uint32_t el = nowMs - s_fui.step3HoldStartMs;
        holdPct = static_cast<uint8_t>((min<uint32_t>(el, kFuiHoldToStartMs) * 100UL) / kFuiHoldToStartMs);
    }

    if (c.intersectsY(160, 79)) {
        if (writeJob) {
            uiDrawIcmActionBtn(c, 8, 161, 228, 36, "READ BACKUP FIRST", nullptr,
                               UI_ACT_STYLE_ACCENT, false, p, &fonts::Font2, &fonts::Font0, 6);
            uiDrawIcmActionBtn(c, 244, 161, 228, 36, "DRY-RUN VERIFY", nullptr,
                               UI_ACT_STYLE_NEUTRAL, false, p, &fonts::Font2, &fonts::Font0, 6);

            c.fillRoundRect(8, 202, 464, 36, 5, uiRecessedWellCol(p));
            c.drawRoundRect(8, 202, 464, 36, 5, holding ? COL_RED : hairline);
            if (holding) {
                uiDrawIcmProgressBar(c, 16, 207, 448, 10, holdPct, false, 0U, p, COL_RED);
                c.setTextDatum(MC_DATUM);
                c.setTextColor(p.bright);
                c.drawString("KEEP HOLDING 2 SECONDS TO BEGIN ERASE & WRITE...", 240, 227, &fonts::Font2);
            } else {
                c.setTextDatum(MC_DATUM);
                c.setTextColor(COL_AMBER);
                c.drawString("Press & hold [HOLD 2s TO START FLASH] below to begin", 240, 220, &fonts::Font2);
            }
        } else {
            c.fillRoundRect(8, 162, 464, 74, 5, 0x0A2014UL);
            c.drawRoundRect(8, 162, 464, 74, 5, COL_EMERALD);
            c.setTextDatum(MC_DATUM);
            c.setTextColor(COL_EMERALD);
            c.drawString(s_fui.chosenMode == FLASH_MODE_DRY_RUN
                             ? "READY FOR NON-DESTRUCTIVE $10 / $27 VERIFY"
                             : "READY TO READ LIVE ECU BACKUP TO MICROSD",
                         240, 188, &g_font24);
            c.setTextColor(p.bright);
            c.drawString("Tap [START] below — ECU flash memory will not be altered.", 240, 216, &fonts::Font2);
        }
    }

    // 3. Center Footer Dock Primary Trigger
    if (c.intersectsY(kFuiDockY, kFuiDockH)) {
        if (writeJob) {
            const char* lbl = holding ? "HOLDING... KEEP PRESSED" : "HOLD 2s TO START FLASH";
            uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                               lbl, nullptr, UI_ACT_STYLE_DANGER, holding, p,
                               fuiFitFont(c, lbl, kFuiDockW - 14), &fonts::Font0, 7);
        } else {
            const char* lbl = (s_fui.chosenMode == FLASH_MODE_DRY_RUN) ? "START DRY-RUN VERIFY >"
                                                                       : "START READ BACKUP >";
            uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                               lbl, nullptr, UI_ACT_STYLE_SUCCESS, false, p,
                               fuiFitFont(c, lbl, kFuiDockW - 14), &fonts::Font0, 7);
        }
    }
}

void flasherUiDrawDetail(StripCanvas& c, const VehicleStateSnapshot& st) {
    const UiThemePalette& p = g_ui.pal;
    const FlashManifest* m  = fuiPkg();
    c.setTextSize(1.0f, 1.0f);

    if (!m) {
        uiDrawIcmRecessedPanel(c, 10, UI_SUB_BODY_TOP + 24, ICM_LCD_WIDTH - 20, 84, p, "FLASHER STATUS", COL_AMBER, 8);
        c.setTextDatum(MC_DATUM);
        c.setTextColor(COL_AMBER);
        c.drawString("NO TARGET SELECTED", ICM_LCD_WIDTH / 2, UI_SUB_BODY_TOP + 58, &g_font24);
        c.setTextColor(uiSubtleTextCol(p));
        c.drawString("TAP < BACK AND SELECT AN ECU / TUNE FILE", ICM_LCD_WIDTH / 2, UI_SUB_BODY_TOP + 86, &fonts::Font2);
        return;
    }

    if (s_fui.wizStep == 2U) {
        fuiDrawStep2Preflight(c, m, st, p);
    } else if (s_fui.wizStep == 3U) {
        fuiDrawStep3SafetyCheckpoint(c, m, st, p, millis());
    } else {
        fuiDrawStep1SelectAction(c, m, p);
    }
}

void flasherUiDrawConfirmModal(StripCanvas& c, const VehicleStateSnapshot& st, uint32_t nowMs) {
    (void)nowMs;
    flasherUiDrawDetail(c, st);
}

// =============================================================================
// STEP 4/5 (Live Stage Progress) & STEP 5/5 (Transient DTC Clear & Summary)
// =============================================================================
void flasherUiDrawProgress(StripCanvas& c, const VehicleStateSnapshot& st) {
    (void)st;
    const UiThemePalette& p = g_ui.pal;
    const FlashProgressSnapshot& s = s_fui.snap;
    const uint32_t nowMs    = millis();
    const uint32_t hairline = uiBlendRgb(0x2D3843UL, p.line, 110U);
    c.setTextSize(1.0f, 1.0f);
    char buf[160];

    if (!s.finished) {
        // ---- STEP 4/5: 4-Stage Pipeline Bar [1.AUTH -> 2.ERASE -> 3.WRITE -> 4.VERIFY] ----
        const bool isReadJob = (s.mode == FLASH_MODE_DOWNLOAD || s.mode == FLASH_MODE_READ_BACKUP);
        static const char* const kWriteStages[4] = { "1. AUTH", "2. ERASE", "3. WRITE", "4. VERIFY" };
        static const char* const kReadStages[4]  = { "1. AUTH", "2. PREP",  "3. READ",  "4. SAVE"   };
        const char* const* stgNames = isReadJob ? kReadStages : kWriteStages;
        const uint8_t activeStg = fuiPipelineStageIdx(s);

        if (c.intersectsY(45, 23)) {
            for (uint8_t i = 0U; i < 4U; ++i) {
                const int sx = 8 + static_cast<int>(i) * 118;
                const int sw = 110;
                const bool done = (i < activeStg);
                const bool cur  = (i == activeStg);
                const uint32_t bg = cur  ? ((i == 1U && !isReadJob) ? 0x2B1D05UL : 0x0E2A1AUL)
                                  : done ? 0x081C11UL
                                         : uiRecessedWellCol(p);
                const uint32_t bd = cur  ? ((i == 1U && !isReadJob) ? COL_AMBER : p.primary)
                                  : done ? COL_EMERALD
                                         : hairline;
                const uint32_t fg = cur  ? p.bright
                                  : done ? COL_EMERALD
                                         : uiSubtleTextCol(p);
                uiDrawIcmPillBadge(c, sx, 45, sw, 22, stgNames[i], bg, bd, fg, &fonts::Font2, 4);
            }
        }

        // ---- Hero Stage, %, Progress Bar, KB/s & Live ETA Card (y = 71..161, h = 90) ----
        if (c.intersectsY(71, 91)) {
            c.fillRoundRect(8, 71, 464, 90, 5, uiBlendRgb(0x10161CUL, p.panel, 88U));
            c.drawRoundRect(8, 71, 464, 90, 5, uiBlendRgb(hairline, p.primary, 96U));

            const char* plainTitle = fuiPlainStageTitle(s);
            c.setClipRect(16, 75, 366, 28);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(s.state == FES_APP_ERASE ? COL_AMBER : p.bright);
            c.drawString(plainTitle, 18, 89, fuiFitFont(c, plainTitle, 360));
            c.clearClipRect();

            snprintf(buf, sizeof(buf), "%u%%", static_cast<unsigned>(s.percent));
            c.setTextDatum(MR_DATUM);
            c.setTextColor(p.primary);
            c.drawString(buf, 462, 89, &g_font30);

            const bool eraseSweep = (s.state == FES_APP_ERASE && s.bytesDone == 0U);
            const uint8_t sweepPh = static_cast<uint8_t>((nowMs / 12UL) & 0xFFUL);
            uiDrawIcmProgressBar(c, 18, 108, 444, 16, s.percent, eraseSweep, sweepPh, p,
                                 eraseSweep ? COL_AMBER : p.primary);

            // Transfer KB + KB/s on left, ETA / Elapsed on right
            float kbs = 0.0f;
            uint32_t etaSec = 0UL;
            bool haveEta = false;
            if (s_fui.transferStartMs != 0UL && s.bytesDone > (s_fui.transferStartBytes + 2048UL) &&
                s.bytesTotal > s.bytesDone) {
                const uint32_t dtMs = nowMs - s_fui.transferStartMs;
                if (dtMs >= 400UL) {
                    const float movedBytes = static_cast<float>(s.bytesDone - s_fui.transferStartBytes);
                    const float bps = (movedBytes * 1000.0f) / static_cast<float>(dtMs);
                    if (bps > 64.0f) {
                        kbs     = bps / 1024.0f;
                        etaSec  = static_cast<uint32_t>(static_cast<float>(s.bytesTotal - s.bytesDone) / bps + 0.5f);
                        haveEta = true;
                    }
                }
            }

            if (kbs > 0.1f) {
                snprintf(buf, sizeof(buf), "%.1f / %.1f KB  (%.1f KB/s)",
                         static_cast<double>(s.bytesDone) / 1024.0,
                         static_cast<double>(s.bytesTotal) / 1024.0,
                         static_cast<double>(kbs));
            } else if (s.bytesTotal > 0U) {
                snprintf(buf, sizeof(buf), "%.1f / %.1f KB",
                         static_cast<double>(s.bytesDone) / 1024.0,
                         static_cast<double>(s.bytesTotal) / 1024.0);
            } else {
                snprintf(buf, sizeof(buf), "%s \xC2\xB7 %s", fuiModeLabel(s.mode), s.pkgId);
            }
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString(buf, 18, 144, &fonts::Font2);

            const uint32_t elSec = s.elapsedMs / 1000UL;
            if (haveEta) {
                snprintf(buf, sizeof(buf), "ETA %02lu:%02lu  (ELAP %02lu:%02lu)",
                         static_cast<unsigned long>(etaSec / 60UL), static_cast<unsigned long>(etaSec % 60UL),
                         static_cast<unsigned long>(elSec / 60UL), static_cast<unsigned long>(elSec % 60UL));
                c.setTextColor(COL_EMERALD);
            } else {
                snprintf(buf, sizeof(buf), "ELAPSED %02lu:%02lu",
                         static_cast<unsigned long>(elSec / 60UL), static_cast<unsigned long>(elSec % 60UL));
                c.setTextColor(uiSubtleTextCol(p));
            }
            c.setTextDatum(MR_DATUM);
            c.drawString(buf, 462, 144, &fonts::Font2);
        }

        // ---- Live Plain-English Status & Power-Loss Guardian Strip (y = 165..238, h = 73) ----
        if (c.intersectsY(165, 74)) {
            uiDrawIcmRecessedPanel(c, 8, 165, 464, 73, p, nullptr, 0U, 6);
            const char* latest1 = (s_fui.lineCount >= 2) ? s_fui.lines[s_fui.lineCount - 2]
                                : ((s_fui.lineCount == 1) ? s_fui.lines[0] : s.statusText);
            const char* latest2 = (s_fui.lineCount >= 2) ? s_fui.lines[s_fui.lineCount - 1] : "";

            c.setClipRect(16, 170, 448, 18);
            c.setTextDatum(TL_DATUM);
            c.setTextColor(s_fui.lineCount >= 2 ? uiSubtleTextCol(p) : p.bright);
            c.drawString(latest1, 18, 171, &fonts::Font2);
            c.clearClipRect();

            if (latest2[0]) {
                c.setClipRect(16, 190, 448, 18);
                c.setTextColor(p.bright);
                c.drawString(latest2, 18, 191, &fonts::Font2);
                c.clearClipRect();
            }

            if (fuiStateLocked(s)) {
                c.setTextColor(COL_AMBER);
                c.drawString("DO NOT UNPLUG — Dongle +12V $3E Power-Loss Guardian Active", 18, 215, &fonts::Font2);
            } else if (s_fui.abortArmUntil != 0U && static_cast<int32_t>(nowMs - s_fui.abortArmUntil) < 0) {
                c.setTextColor(COL_AMBER);
                c.drawString("TAP [ < ] OR [ ABORT ] AGAIN TO CANCEL BEFORE ERASE", 18, 215, &fonts::Font2);
            } else {
                c.setTextColor(uiSubtleTextCol(p));
                c.drawString("Keep Ignition ON until Step 5/5 verification completes.", 18, 215, &fonts::Font2);
            }
        }

        // Center Footer Dock
        if (c.intersectsY(kFuiDockY, kFuiDockH)) {
            if (fuiStateLocked(s)) {
                uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                                   "FLASHING — NAV LOCKED", nullptr,
                                   UI_ACT_STYLE_DISABLED, false, p, &fonts::Font2, &fonts::Font0, 7);
            } else {
                const bool arm = (s_fui.abortArmUntil != 0U) && (static_cast<int32_t>(nowMs - s_fui.abortArmUntil) < 0);
                uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                                   arm ? "TAP AGAIN TO ABORT" : "SAFE ABORT", nullptr,
                                   arm ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_NEUTRAL, arm, p,
                                   &g_font24, &fonts::Font0, 7);
            }
        }
        return;
    }

    // =========================================================================
    // STEP 5/5: Transient DTC Clear & Key-Cycle Summary
    // =========================================================================
    const bool isReadDone  = (s.mode == FLASH_MODE_DOWNLOAD || s.mode == FLASH_MODE_READ_BACKUP);
    const bool isDryDone   = (s.mode == FLASH_MODE_DRY_RUN);
    const FlashManifest* m = fuiPkg();
    const bool canChainFlash = isReadDone && s.success && m && !m->previewOnly && m->programSupported;

    if (c.intersectsY(45, 37)) {
        uint32_t accent = COL_EMERALD;
        uint32_t fill   = 0x0A2416UL;
        if (s.success) {
            const char* okBanner = isDryDone  ? "VERIFY PASSED \xC2\xB7 READY TO FLASH"
                                 : isReadDone ? "BACKUP SAVED TO MICROSD"
                                              : "FLASH VERIFIED COMPLETE";
            snprintf(buf, sizeof(buf), "%s", okBanner);
        } else if (s.state == FES_ABORTED) {
            accent = COL_AMBER;
            fill   = 0x221706UL;
            snprintf(buf, sizeof(buf), "OPERATION CANCELLED SAFELY");
        } else {
            accent = COL_RED;
            fill   = 0x280A0CUL;
            if (s.lastNrc) snprintf(buf, sizeof(buf), "STOPPED (ECU NRC 0x%02X)", static_cast<unsigned>(s.lastNrc));
            else           snprintf(buf, sizeof(buf), "OPERATION STOPPED — CHECK BUS");
        }
        c.fillRoundRect(8, 45, 464, 36, 6, fill);
        c.drawRoundRect(8, 45, 464, 36, 6, accent);
        c.fillRoundRect(11, 50, 4, 26, 2, accent);
        c.setTextDatum(MC_DATUM);
        c.setTextColor(s.success ? COL_EMERALD : (s.state == FES_ABORTED ? COL_AMBER : COL_WHITE));
        c.drawString(buf, 240, 63, fuiFitFont(c, buf, 438));
    }

    // Checklist & Key-Cycle Summary Card (y = 85..193, h = 108)
    if (c.intersectsY(85, 109)) {
        uiDrawIcmRecessedPanel(c, 8, 85, 464, 108, p, nullptr, 0U, 6);
        int ly = 91;
        auto drawSummaryLine = [&](const char* txt, uint32_t col) {
            if (!txt || !*txt || (ly + 17) > 190) return;
            if (c.intersectsY(ly, 18)) {
                c.setClipRect(16, ly, 448, 18);
                c.setTextDatum(TL_DATUM);
                c.setTextColor(col);
                c.drawString(txt, 18, ly + 1, &fonts::Font2);
                c.clearClipRect();
            }
            ly += 20;
        };

        if (isReadDone && s.success && s.outputPath[0]) {
            snprintf(buf, sizeof(buf), "SAVED: %s", s.outputPath);
            drawSummaryLine(buf, COL_EMERALD);
        } else {
            drawSummaryLine(s.statusText, p.bright);
        }

        if (s.ecuMayBeInBoot) {
            drawSummaryLine("KEEP POWER ON: Re-run Flash Tune to complete programming!", COL_AMBER);
        } else if (s_fui.step5DtcCleared) {
            drawSummaryLine("1. Transient U21xx Comm DTCs: Cleared Across Vehicle ($04 Sent)", COL_EMERALD);
        } else if (s.success && !isReadDone && !isDryDone) {
            drawSummaryLine("1. Transient U21xx DTCs: Auto-cleaned (tap CLEAR DTCs to sweep all)", p.primary);
        } else {
            drawSummaryLine("1. Vehicle Bus Restored: Normal CAN communication active", p.primary);
        }

        if (s.success && !isReadDone && !isDryDone) {
            drawSummaryLine("2. KEY-CYCLE: Turn Ignition OFF for 10s, then ON before cranking.", COL_AMBER);
        } else if (canChainFlash) {
            drawSummaryLine("2. NEXT: Stock backup verified! Tap [FLASH TUNE NOW >] below.", COL_CYAN);
        } else {
            drawSummaryLine("2. Safe to turn Ignition OFF or return to menu.", uiSubtleTextCol(p));
        }

        const uint32_t sec = s.elapsedMs / 1000UL;
        if (s.logPath[0]) {
            snprintf(buf, sizeof(buf), "Elapsed %02lu:%02lu  \xC2\xB7  Log: %s",
                     static_cast<unsigned long>(sec / 60UL), static_cast<unsigned long>(sec % 60UL),
                     fuiBaseName(s.logPath));
        } else {
            snprintf(buf, sizeof(buf), "Elapsed %02lu:%02lu",
                     static_cast<unsigned long>(sec / 60UL), static_cast<unsigned long>(sec % 60UL));
        }
        drawSummaryLine(buf, uiSubtleTextCol(p));
    }

    // Post-Operation Action Buttons (y = 197..237, h = 40)
    if (c.intersectsY(197, 41)) {
        const char* dtcLbl = s_fui.step5DtcCleared ? "TRANSIENT DTCs CLEARED OK" : "CLEAR TRANSIENT DTCs ($04)";
        const UiActionStyle dtcStyle = s_fui.step5DtcCleared ? UI_ACT_STYLE_SUCCESS : UI_ACT_STYLE_ACCENT;
        if (canChainFlash) {
            uiDrawIcmActionBtn(c, 8, 197, 228, 40,
                               s_fui.step5DtcCleared ? "DTCs CLEARED" : "CLEAR DTCs ($04)", nullptr,
                               dtcStyle, s_fui.step5DtcCleared, p, &fonts::Font2, &fonts::Font0, 6);
            uiDrawIcmActionBtn(c, 244, 197, 228, 40,
                               "FLASH TUNE NOW >", nullptr,
                               UI_ACT_STYLE_WARN, false, p, &fonts::Font2, &fonts::Font0, 6);
        } else {
            uiDrawIcmActionBtn(c, 8, 197, 464, 40,
                               dtcLbl, nullptr,
                               dtcStyle, s_fui.step5DtcCleared, p, &g_font24, &fonts::Font0, 6);
        }
    }

    // Center Footer Dock: FINISH & DONE
    if (c.intersectsY(kFuiDockY, kFuiDockH)) {
        uiDrawIcmActionBtn(c, kFuiDockX, kFuiDockY, kFuiDockW, kFuiDockH,
                           "FINISH & DONE", nullptr, UI_ACT_STYLE_PRIMARY, false, p,
                           &g_font24, &fonts::Font0, 7);
    }
}

// =============================================================================
// Input routing (Steps 1/5..3/5 on SCR_FLASHER_DETAIL + Steps 4/5..5/5 on SCR_FLASHER_PROGRESS)
// =============================================================================
void fuiProgressBack(uint32_t nowMs) {
    const FlashProgressSnapshot& s = s_fui.snap;
    if (s.finished || !flasherEngine().isRunning()) {
        fuiSetWizStep(1U);
        popScreen();
        return;
    }
    if (fuiStateLocked(s)) {
        showToast("LOCKED: DO NOT INTERRUPT FLASH", 2000UL);
        return;
    }
    if (s_fui.abortArmUntil != 0U && static_cast<int32_t>(nowMs - s_fui.abortArmUntil) < 0) {
        s_fui.abortArmUntil = 0;
        flasherEngine().requestAbort();
        showToast("ABORTING SAFELY...");
    } else {
        s_fui.abortArmUntil = nowMs + kFuiAbortArmMs;
        showToast("TAP < AGAIN TO ABORT");
    }
    markDirtyBody();
    markDirtyFooter();
}

void fuiTriggerStep5DtcClear(const VehicleStateSnapshot& st, uint32_t nowMs) {
    if (st.rpm != 0U) {
        showToast("STOP ENGINE (0 RPM) TO CLEAR DTCs", 2400UL);
        return;
    }
    audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
    sendDiagCmd(ICM_DIAG_CLEAR_ALL, 0x03U, 0x00U);
    s_fui.step5DtcCleared = true;
    s_fui.step5DtcClearMs = nowMs;
    s_fui.progHash        = 0;
    showToast("CLEARING TRANSIENT U21xx DTCs ($04)", 2000UL);
    markDirtyYRange(84, UI_BODY_BOT);
}

void flasherUiHandleNav(const NavEvent& ev, uint32_t nowMs, const VehicleStateSnapshot& st) {
    const ScreenId scr     = curFrame().screen;
    const FlashManifest* m = fuiPkg();

    // ---- Steps 1/5, 2/5, 3/5 on SCR_FLASHER_DETAIL ----
    if (scr == SCR_FLASHER_DETAIL) {
        const bool inBackBtn = fuiInFooterBack(ev.x, ev.y) || hitSubHeaderBack(SCR_FLASHER_DETAIL, st, ev.x, ev.y);
        const bool inNextBtn = fuiInFooterNext(ev.x, ev.y) || fuiInCenterDock(ev.x, ev.y);
        const bool writeStep3 = (s_fui.wizStep == 3U) && fuiIsWriteMode(s_fui.chosenMode);

        switch (ev.type) {
            case NAV_CAROUSEL_SWIPE:
                if (s_fui.wizStep == 1U) flasherUiSwipeDetail(ev.deltaX);
                return;

            case NAV_BACK:
            case NAV_BACK_LONG:
                audioEnginePlayUiEvent(UI_AUDIO_BACK);
                triggerClearHighlightFlash(nowMs);
                if (s_fui.wizStep > 1U) fuiSetWizStep(static_cast<uint8_t>(s_fui.wizStep - 1U));
                else                    popScreen();
                return;

            case NAV_ENTER:
                audioEnginePlayUiEvent(UI_AUDIO_TAP);
                triggerSelectHighlightFlash(nowMs);
                if (s_fui.wizStep == 1U) {
                    (void)fuiSelectModeAndAdvanceStep2(s_fui.chosenMode, st);
                } else if (s_fui.wizStep == 2U) {
                    const FuiPreflightEval pf = fuiEvaluatePreflight(m, st);
                    if (pf.allPass) fuiSetWizStep(3U);
                    else            showToast(pf.explain1, 2400UL);
                } else if (!writeStep3) {
                    fuiStartJob(s_fui.chosenMode);
                }
                return;

            case NAV_TOUCH_DOWN:
                if (inBackBtn) triggerClearHighlightFlash(nowMs);
                if (inNextBtn) {
                    triggerSelectHighlightFlash(nowMs);
                    if (writeStep3) {
                        const FuiPreflightEval pf = fuiEvaluatePreflight(m, st);
                        if (!pf.allPass) {
                            showToast(pf.explain1, 2400UL);
                        } else {
                            audioEnginePlayUiEvent(UI_AUDIO_TAP);
                            s_fui.step3TouchHolding = true;
                            s_fui.step3HoldStartMs  = nowMs;
                            markDirtyYRange(200, ICM_LCD_HEIGHT);
                        }
                    }
                }
                return;

            case NAV_TOUCH_MOVE:
                if (s_fui.step3TouchHolding && !inNextBtn) {
                    s_fui.step3TouchHolding = false;
                    markDirtyYRange(200, ICM_LCD_HEIGHT);
                }
                return;

            case NAV_TOUCH_UP:
                if (s_fui.step3TouchHolding) {
                    s_fui.step3TouchHolding = false;
                    markDirtyYRange(200, ICM_LCD_HEIGHT);
                }
                return;

            case NAV_TAP:
                if (inBackBtn) {
                    audioEnginePlayUiEvent(UI_AUDIO_BACK);
                    triggerClearHighlightFlash(nowMs);
                    if (s_fui.wizStep > 1U) fuiSetWizStep(static_cast<uint8_t>(s_fui.wizStep - 1U));
                    else                    popScreen();
                    return;
                }

                if (s_fui.wizStep == 1U && m) {
                    // Top-right [X/N >] file switcher pill
                    if (fuiInRect(ev.x, ev.y, 388, 45, 86, 28) && flasherPkgManager().count() > 1U) {
                        audioEnginePlayUiEvent(UI_AUDIO_STEP);
                        flasherUiSwipeDetail(-40);
                        return;
                    }
                    // Option bar (y = 122..158)
                    if (fuiInRect(ev.x, ev.y, 8, 122, 464, 36)) {
                        const bool isT8Bin = (strcasecmp(m->protocol.type, FLASHER_PROTO_TRIONIC8_BIN) == 0);
                        if (isT8Bin && !m->previewOnly) {
                            audioEnginePlayUiEvent(UI_AUDIO_TOGGLE);
                            const bool nextClone = !trionicIsFullCloneUnlocked();
                            trionicSetFullCloneUnlocked(nextClone);
                            showToast(nextClone ? "FULL 1MB CLONE UNLOCKED" : "SAFE TUNE+OS (NVRAM PROTECTED)", 2200UL);
                            markDirtyYRange(120, 240);
                        } else if (m->patchSigCount > 0U && !m->previewOnly && m->programSupported) {
                            audioEnginePlayUiEvent(UI_AUDIO_TOGGLE);
                            s_fui.preferPatchMode = !s_fui.preferPatchMode;
                            if (fuiIsWriteMode(s_fui.chosenMode)) {
                                s_fui.chosenMode = s_fui.preferPatchMode ? FLASH_MODE_PATCH : FLASH_MODE_PROGRAM;
                            }
                            markDirtyYRange(120, 292);
                        } else {
                            audioEnginePlayUiEvent(UI_AUDIO_TAP);
                            (void)fuiSelectModeAndAdvanceStep2(FLASH_MODE_DRY_RUN, st);
                        }
                        return;
                    }
                    // Left large button: READ BACKUP (x = 8..236, y = 160..239)
                    if (fuiInRect(ev.x, ev.y, 8, 160, 228, 79)) {
                        audioEnginePlayUiEvent(UI_AUDIO_TAP);
                        (void)fuiSelectModeAndAdvanceStep2(FLASH_MODE_DOWNLOAD, st);
                        return;
                    }
                    // Right large button: FLASH TUNE / CAL (x = 244..472, y = 160..239)
                    if (fuiInRect(ev.x, ev.y, 244, 160, 228, 79)) {
                        audioEnginePlayUiEvent(UI_AUDIO_TAP);
                        const FlashMode wm = (s_fui.preferPatchMode && m->patchSigCount > 0U)
                                                 ? FLASH_MODE_PATCH : FLASH_MODE_PROGRAM;
                        (void)fuiSelectModeAndAdvanceStep2(wm, st);
                        return;
                    }
                    if (inNextBtn) {
                        audioEnginePlayUiEvent(UI_AUDIO_TAP);
                        (void)fuiSelectModeAndAdvanceStep2(s_fui.chosenMode, st);
                        return;
                    }
                } else if (s_fui.wizStep == 2U) {
                    // Tap Gate #2 (Ignition card: x = 244..472, y = 44..100) -> toggle Bench Harness Mode when parked/0 RPM
                    if (fuiInRect(ev.x, ev.y, 244, 44, 228, 56)) {
                        if (st.rpm == 0U && st.speedKph10 == 0U) {
                            audioEnginePlayUiEvent(UI_AUDIO_TOGGLE);
                            s_fui.benchOverride = !s_fui.benchOverride;
                            showToast(s_fui.benchOverride ? "BENCH HARNESS MODE: ON" : "BENCH HARNESS MODE: OFF", 1800UL);
                            s_fui.detailHash = 0;
                            markDirtyYRange(44, 292);
                        } else {
                            showToast("BENCH MODE BLOCKED WHILE ENGINE RUNNING", 2200UL);
                        }
                        return;
                    }
                    if (inNextBtn) {
                        const FuiPreflightEval pf = fuiEvaluatePreflight(m, st);
                        if (pf.allPass) {
                            audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                            fuiSetWizStep(3U);
                        } else {
                            audioEnginePlayUiEvent(UI_AUDIO_TAP);
                            showToast(pf.explain1, 2500UL);
                        }
                        return;
                    }
                } else if (s_fui.wizStep == 3U) {
                    if (writeStep3) {
                        // Secondary shortcuts: [READ BACKUP FIRST] | [DRY-RUN VERIFY]
                        if (fuiInRect(ev.x, ev.y, 8, 160, 228, 38)) {
                            audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                            fuiStartJob(FLASH_MODE_DOWNLOAD);
                            return;
                        }
                        if (fuiInRect(ev.x, ev.y, 244, 160, 228, 38)) {
                            audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                            fuiStartJob(FLASH_MODE_DRY_RUN);
                            return;
                        }
                        if (inNextBtn) {
                            showToast("PRESS & HOLD BUTTON FOR 2 SECONDS", 1800UL);
                            return;
                        }
                    } else if (inNextBtn) {
                        audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                        fuiStartJob(s_fui.chosenMode);
                        return;
                    }
                }
                return;

            default:
                return;
        }
    }

    // ---- Steps 4/5 & 5/5 on SCR_FLASHER_PROGRESS ----
    const FlashProgressSnapshot& s = s_fui.snap;
    const bool isReadDone = (s.mode == FLASH_MODE_DOWNLOAD || s.mode == FLASH_MODE_READ_BACKUP);
    const bool canChainFlash = s.finished && isReadDone && s.success && m && !m->previewOnly && m->programSupported;

    switch (ev.type) {
        case NAV_BACK:
        case NAV_BACK_LONG:
            audioEnginePlayUiEvent(UI_AUDIO_BACK);
            triggerClearHighlightFlash(nowMs);
            fuiProgressBack(nowMs);
            break;

        case NAV_ENTER:
            triggerSelectHighlightFlash(nowMs);
            if (s.finished) {
                audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                fuiSetWizStep(1U);
                popScreen();
            }
            break;

        case NAV_TOUCH_DOWN:
            if (fuiInFooterBack(ev.x, ev.y) || hitSubHeaderBack(SCR_FLASHER_PROGRESS, st, ev.x, ev.y)) {
                triggerClearHighlightFlash(nowMs);
            }
            if (fuiInFooterNext(ev.x, ev.y) || fuiInCenterDock(ev.x, ev.y)) {
                triggerSelectHighlightFlash(nowMs);
            }
            break;

        case NAV_TAP:
            if (fuiInFooterBack(ev.x, ev.y) || hitSubHeaderBack(SCR_FLASHER_PROGRESS, st, ev.x, ev.y)) {
                audioEnginePlayUiEvent(UI_AUDIO_BACK);
                triggerClearHighlightFlash(nowMs);
                fuiProgressBack(nowMs);
                return;
            }
            if (!s.finished) {
                if (fuiInCenterDock(ev.x, ev.y)) {
                    audioEnginePlayUiEvent(UI_AUDIO_TAP);
                    fuiProgressBack(nowMs);
                }
                return;
            }
            // Step 5/5 post-flash buttons (y = 195..239)
            if (fuiInRect(ev.x, ev.y, 8, 195, canChainFlash ? 228 : 464, 44)) {
                fuiTriggerStep5DtcClear(st, nowMs);
                return;
            }
            if (canChainFlash && fuiInRect(ev.x, ev.y, 244, 195, 228, 44)) {
                audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                s_fui.chosenMode = (s_fui.preferPatchMode && m->patchSigCount > 0U)
                                       ? FLASH_MODE_PATCH : FLASH_MODE_PROGRAM;
                popScreen();
                fuiSetWizStep(3U);
                return;
            }
            if (fuiInCenterDock(ev.x, ev.y) || fuiInFooterNext(ev.x, ev.y)) {
                audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                triggerSelectHighlightFlash(nowMs);
                fuiSetWizStep(1U);
                popScreen();
                return;
            }
            break;

        default:
            break;
    }
}

// =============================================================================
// Per-loop tick: Step 3/5 2s hold-to-flash, engine ETA tracking, dirty marking
// =============================================================================
void flasherUiTick(uint32_t nowMs, const VehicleStateSnapshot& st) {
    const ScreenId scr = curFrame().screen;
    if (s_fui.identProbing && (scr != SCR_FLASHER_DETAIL || s_fui.wizStep != 1U || s_fui.modalOpen)) {
        if (flasherEngine().isRunning()) flasherEngine().requestAbort();
        s_fui.identProbing     = false;
        s_fui.pendingActionIdx = -1;
    }
    if (!s_fui.modalOpen && !flasherUiIsFlasherScreen(scr) && !flasherEngine().isRunning()) return;

    // Step 3/5 inline 2.0-second press-and-hold timer (touch dock or physical right button)
    if (scr == SCR_FLASHER_DETAIL && s_fui.wizStep == 3U && fuiIsWriteMode(s_fui.chosenMode)) {
        const bool physNow = isPhysRightButtonHeld();
        if (physNow && !s_fui.step3PhysHolding) {
            const FuiPreflightEval pf = fuiEvaluatePreflight(fuiPkg(), st);
            if (pf.allPass) {
                s_fui.step3PhysHolding = true;
                if (!s_fui.step3TouchHolding) s_fui.step3HoldStartMs = nowMs;
            }
        } else if (!physNow) {
            s_fui.step3PhysHolding = false;
        }

        const bool holding = s_fui.step3TouchHolding || s_fui.step3PhysHolding;
        if (holding) {
            markDirtyYRange(200, ICM_LCD_HEIGHT);
            if ((nowMs - s_fui.step3HoldStartMs) >= kFuiHoldToStartMs) {
                s_fui.step3TouchHolding = false;
                s_fui.step3PhysHolding  = false;
                audioEnginePlayUiEvent(UI_AUDIO_CONFIRM);
                fuiStartJob(s_fui.chosenMode);
                return;
            }
        }
    }

    // Engine snapshot -> Step 4/5 & Step 5/5 progress model
    if (scr == SCR_FLASHER_PROGRESS || flasherEngine().isRunning()) {
        FlashProgressSnapshot cur;
        flasherEngine().getSnapshot(cur);
        if (cur.seq != s_fui.lastSeq) {
            s_fui.lastSeq = cur.seq;
            if (cur.state != s_fui.lastState) {
                s_fui.lastState = cur.state;
                if (cur.state == FES_APP_TRANSFER || cur.state == FES_READ_MEMORY) {
                    s_fui.transferStartMs    = nowMs;
                    s_fui.transferStartBytes = cur.bytesDone;
                } else if (cur.state != FES_SAVE_DUMP && cur.state != FES_FINALIZE && cur.state != FES_RESTORE) {
                    s_fui.transferStartMs    = 0UL;
                    s_fui.transferStartBytes = 0UL;
                }
                char t[kFuiLineChars];
                snprintf(t, sizeof(t), "> %s", cur.stageLabel);
                fuiPushLine(t);
            } else if ((cur.state == FES_APP_TRANSFER || cur.state == FES_READ_MEMORY) &&
                       s_fui.transferStartMs == 0UL && cur.bytesDone > 0U) {
                s_fui.transferStartMs    = nowMs;
                s_fui.transferStartBytes = cur.bytesDone;
            }
            if (strcmp(cur.statusText, s_fui.lastStatus) != 0) {
                memcpy(s_fui.lastStatus, cur.statusText, sizeof(s_fui.lastStatus));
                fuiPushLine(cur.statusText);
            }
        }
        s_fui.snap = cur;

        if (cur.finished && !s_fui.prevFinished) {
            s_fui.prevFinished = true;
            if (cur.success && (cur.mode == FLASH_MODE_DOWNLOAD || cur.mode == FLASH_MODE_READ_BACKUP)) {
                s_fui.backupDoneThisPkg = true;
                fuiCopy(s_fui.lastBackupFile, sizeof(s_fui.lastBackupFile), fuiBaseName(cur.outputPath));
            }
            markDirtySubHeader();
            markDirtyFooter();
            markDirtyYRange(UI_SUB_BODY_TOP, ICM_LCD_HEIGHT);
        }

        static uint32_t s_lastLogCleanSeq = 0U;
        if (cur.finished && g_ux.flSaveLog == 0U && cur.logPath[0] != '\0' && cur.seq != s_lastLogCleanSeq) {
            s_lastLogCleanSeq = cur.seq;
            Spi2Guard guard(true);
            if (SD.exists(cur.logPath)) SD.remove(cur.logPath);
        }
    }

    if (scr == SCR_FLASHER_PROGRESS) {
        const FlashProgressSnapshot& s = s_fui.snap;
        const bool locked = fuiStateLocked(s);
        if (locked != s_fui.prevLocked) {
            s_fui.prevLocked = locked;
            markDirtyFooter();
        }
        if (s_fui.abortArmUntil != 0U && static_cast<int32_t>(nowMs - s_fui.abortArmUntil) >= 0) {
            s_fui.abortArmUntil = 0;
        }
        uint32_t h = 2166136261UL;
        h = fnvHash(h, s.seq);
        h = fnvHash(h, s.elapsedMs / 500UL);
        h = fnvHash(h, s.finished ? 1U : 0U);
        h = fnvHash(h, s_fui.abortArmUntil != 0U ? 1U : 0U);
        h = fnvHash(h, s_fui.step5DtcCleared ? 1U : 0U);
        h = fnvHash(h, g_ui.themeSeq);
        if (s.state == FES_APP_ERASE && s.bytesDone == 0U) h = fnvHash(h, nowMs / 50UL);
        if (h != s_fui.progHash) {
            s_fui.progHash = h;
            markDirtyYRange(UI_SUB_BODY_TOP, ICM_LCD_HEIGHT);
        }
    } else if (scr == SCR_FLASHER_DETAIL && !s_fui.modalOpen) {
        if (s_fui.identProbing && !flasherEngine().isRunning()) {
            s_fui.identProbing = false;
            g_ui.rowsNeedCheck = true;
            if (s_fui.pendingActionIdx >= 0) {
                const int act = s_fui.pendingActionIdx;
                s_fui.pendingActionIdx = -1;
                flasherUiActivateDetail(act, st);
                return;
            }
        }
        const FlashManifest* dm = fuiPkg();
        uint8_t  busId = 0U;
        uint16_t txId  = 0U;
        FlashLiveIdent liveId{};
        bool hasLive = false;
        if (dm) {
            busId   = flasherBusIdFromName(dm->transport.bus);
            txId    = static_cast<uint16_t>(dm->transport.txId);
            hasLive = flasherEngine().getCachedIdent(busId, txId, liveId);
            const bool linkOk = (busId == ICM_BUS_IBUS) ? st.c2LinkOk : st.c1LinkOk;
            const char* blockReason = nullptr;
            if (s_fui.wizStep == 1U && g_ui.shellApp == UI_SHELL_FLASHER && !hasLive && !s_fui.identProbing &&
                !flasherEngine().isRunning() && !flasherBusSessionActive() && linkOk &&
                static_cast<int32_t>(nowMs - s_fui.detailSettleMs) >= 0 &&
                icm2CheckFlasherLaunchAllowed(st, nowMs, blockReason)) {
                String probeErr;
                if (flasherEngine().start(FLASH_MODE_IDENT, static_cast<size_t>(s_fui.pkgIdx), probeErr)) {
                    s_fui.identProbing = true;
                }
            }
        }
        GunkDongLiveState dls{};
        g_dongle.getLiveState(dls);
        uint32_t h = 2166136261UL;
        h = fnvHash(h, static_cast<uint32_t>(s_fui.pkgIdx + 1));
        h = fnvHash(h, static_cast<uint32_t>(s_fui.wizStep));
        h = fnvHash(h, static_cast<uint32_t>(s_fui.chosenMode));
        h = fnvHash(h, s_fui.preferPatchMode ? 1U : 0U);
        h = fnvHash(h, s_fui.benchOverride ? 1U : 0U);
        h = fnvHash(h, trionicIsFullCloneUnlocked() ? 1U : 0U);
        h = fnvHash(h, g_ui.themeSeq);
        h = fnvHash(h, s_fui.identProbing ? 1U : 0U);
        h = fnvHash(h, hasLive ? (liveId.updatedMs ^ liveId.endModelPn ^ liveId.calPn) : 0U);
        if (s_fui.wizStep == 2U) {
            h = fnvHash(h, st.batteryMv / 20U);
            h = fnvHash(h, st.rpm);
            h = fnvHash(h, st.speedKph10);
            h = fnvHash(h, st.powerMode);
            h = fnvHash(h, dls.usbAttached ? 1U : 0U);
            h = fnvHash(h, st.c1LinkOk ? 1U : 0U);
        }
        if (h != s_fui.detailHash) {
            s_fui.detailHash = h;
            markDirtyYRange(UI_SUB_BODY_TOP, ICM_LCD_HEIGHT);
        }
    }
}

void flasherUiCloseInProcess() {
    flasherEngine().clearIdentCache();
    flasherPkgManager().releaseAll();
    if (s_fuiPtr) {
        s_fuiPtr->~FlasherUiState();
        heap_caps_free(s_fuiPtr);
        s_fuiPtr = nullptr;
    }
}

#undef s_fui
