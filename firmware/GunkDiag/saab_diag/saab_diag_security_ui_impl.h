// =============================================================================
// saab_diag_security_ui_impl.h - Headerless CIM Adjustments (100% In-PSRAM
// -----------------------------------------------------------------------------
// #included inside saab_diag_ui.cpp (inside icm2_ui.cpp's anonymous namespace).
//   - SAAB_ROLE_MARRIAGE / SAAB_ROLE_KEYS -> Consolidated Headerless CIM Adjustments
//       * Strict y = 15..319 viewport (y = 0..14 solid black bezel, zero top banner,
//         zero bottom 78 px < / > dock, distinct matte [ EXIT ] at bottom of Home
//         and [ < BACK ] inside sub-views).
//       * 1. Module Marriage & Divorce (plain-English + live 93LC66A PSRAM applets)
//       * 2. Keys & Remotes (live 93LC66A count, PIN check/write, Add Key, Erase, Sync T8)
//       * 3. CIM Firmware Mod (4-Step In-PSRAM Guided Firmware Wizard — zero SD files)
//       * 4. Steering Zero & Live NVM (0 deg SAS cal, live 93LC66A PSRAM read/heal & 544B NVS rollback)
//       * [ EXIT ]
// =============================================================================

enum SduiCimAdjustView : uint8_t {
    SDUI_CIM_HOME        = 6U,  // 4 primary cards + bottom [ EXIT ]
    SDUI_CIM_MARRIAGE    = 7U,  // 1. Module Marriage & Divorce hub
    SDUI_CIM_VIN_SYNC    = 8U,  //    -> Sync Chassis VIN Across Modules
    SDUI_CIM_BUS_MODS    = 9U,  //    -> Configured Bus Modules (Add / Remove)
    SDUI_CIM_KEYS        = 10U, // 2. Keys & Remotes
    SDUI_CIM_PIN_EDIT    = 11U, //    -> Check / Enter Security PIN
    SDUI_CIM_SCL_BUILDER = 12U, // 3. CIM Firmware Mod (SCL Delete Builder)
    SDUI_CIM_SAS_BACKUP  = 13U, // 4. Steering Zero & CIM Backup
    SDUI_CIM_EEP_INSPECT = 14U  //    -> 93LC66A Saved Backup Inspector
};

static inline bool sduiIsCimAdjustMode(uint8_t mode) {
    return mode >= SDUI_CIM_HOME && mode <= SDUI_CIM_EEP_INSPECT;
}

static inline const lgfx::IFont* sduiRowTitleFont(StripCanvas& c, const char* txt, int maxW) {
    return (txt && c.textWidth(txt, &g_font30) <= maxW)
               ? static_cast<const lgfx::IFont*>(&g_font30)
               : static_cast<const lgfx::IFont*>(&g_font24);
}

static const char* sduiPlainBusModuleName(uint8_t didOffset, uint8_t bit) {
    static constexpr const char* kPlain4A[8] = {
        "CIM  Column Integration Module",
        "ECM  Trionic 8 Engine Control",
        "TCM  Automatic Transmission",
        "ESP  Stability / ABS Control",
        "EHPS Power Steering Pump",
        "AHL  Xenon Headlamp Leveling",
        "BCM  Body Control Module",
        "MIU  Main Instrument Cluster"
    };
    static constexpr const char* kPlain4B[8] = {
        "ICM  Infotainment Display",
        "EHU  Audio Head Unit / Radio",
        "ACC  Climate Control Panel",
        "DDM  Driver Door Module",
        "PDM  Passenger Door Module",
        "RLDM Rear Left Door Module",
        "RRDM Rear Right Door Module",
        "DSM  Driver Memory Seat"
    };
    static constexpr const char* kPlain4C[8] = {
        "REC  Rear Electrical Center",
        "UEC  Underhood Electrical Ctr",
        "ACM  Airbag / Restraint Module",
        "SPA  Rear Parking Assist",
        "SRM  Sunroof Controller",
        "STC  Convertible Soft Top",
        "UHP  Bluetooth Handsfree Phone",
        "TPM  Tire Pressure Monitor"
    };
    bit &= 7U;
    if (didOffset == 0U) return kPlain4A[bit];
    if (didOffset == 1U) return kPlain4B[bit];
    return kPlain4C[bit];
}

// =============================================================================
// Lifecycle & Hardware Readiness Hash Helpers (Zero SD Card Files)
// =============================================================================
void sduiSecOnModeExit(uint8_t prevMode, uint8_t nextMode) {
    if (prevMode == SDUI_CIM_SCL_BUILDER && nextMode != SDUI_CIM_SCL_BUILDER) {
        (void)saabDiagCimFwWizardReset(true); // Frees 179,712-byte PSRAM buffer on exit
    }
}

uint32_t sduiSecExtraUiHash() {
    return g_dongle.isFlashTransportReady() ? 1UL : 0UL;
}

// Navigation helper inside headerless CIM Adjustments (pushes onto g_ui.stack so
// both on-screen [ < BACK ] cards and physical < button pop cleanly).
void sduiCimPushView(uint8_t nextView, ScreenId targetScr = SCR_SAAB_DIAG_CFG3B) {
    s_sdui.secArmAction = 0U;
    s_sdui.secArmUntil  = 0U;
    if (g_ui.depth < 8U) {
        s_sdui.secModeAtDepth[g_ui.depth - 1U] = s_sdui.secWizMode;
        s_sdui.secModeAtDepth[g_ui.depth]      = nextView;
    }
    s_sdui.secWizMode = nextView;
    pushScreen(targetScr);
    curFrame().selectedIdx = 0;
    curFrame().scrollPx    = 0.0f;
}

void sduiCimPopView() {
    if (s_sdui.cache && (s_sdui.cache->sec.fwWiz.running || s_sdui.cache->status.busy)) {
        showToast("WAIT FOR ACTIVE OPERATION");
        return;
    }
    s_sdui.secArmAction = 0U;
    s_sdui.secArmUntil  = 0U;
    if (g_ui.depth > 1U) {
        popScreen();
    } else if (s_sdui.secWizMode != SDUI_CIM_HOME) {
        const uint8_t prev = s_sdui.secWizMode;
        s_sdui.secWizMode  = SDUI_CIM_HOME;
        s_sdui.secModeAtDepth[0] = SDUI_CIM_HOME;
        sduiSecOnModeExit(prev, SDUI_CIM_HOME);
        curFrame().selectedIdx = 0;
        curFrame().scrollPx    = 0.0f;
        markDirtyAll();
    }
}

void sduiCimDirectExitToApps() {
    if (s_sdui.cache && (s_sdui.cache->sec.fwWiz.running || s_sdui.cache->status.busy)) {
        showToast("WAIT FOR ACTIVE OPERATION");
        return;
    }
    icmHandoffPrepareVisual(g_ux.transStyle, g_ui.manualBrt, g_ui.pal.primary);
    if (s_shellExitHandler) {
        s_shellExitHandler();   // saabDiagExitSession + Flash-Safe release + icmPrepareUart1ForAppRestart + esp_restart
    }
    icmExitStandaloneToIcm67();
}

void sduiDrawBackOrExitRow(StripCanvas& c, int ry, int rowW, int rowH, bool sel, bool isExit,
                           int clipTop, int clipBot) {
    const UiThemePalette& p = g_ui.pal;
    const uint32_t matteBg  = uiBlendRgb(0x0E1318UL, p.panel, 86U);
    const uint32_t accent   = isExit ? COL_AMBER : p.primary;
    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                     isExit ? "[ EXIT ]" : "[ < BACK ]",
                     isExit ? "Return to APPS menu" : "Return to previous menu",
                     &g_font24, &fonts::Font2,
                     isExit ? "APPS" : "BACK",
                     isExit ? 0x221706UL : matteBg,
                     accent, accent,
                     false, accent, clipTop, clipBot);
}

// =============================================================================
// Title / Geometry / Row Counts
// =============================================================================
const char* sduiSecTitle(ScreenId scr) {
    if (sduiIsCimAdjustMode(s_sdui.secWizMode)) {
        return CIM_UI_APP_TITLE;
    }
    (void)scr;
    return saabDiagUiShellHeaderTitle();
}

int sduiSecListTop(ScreenId scr) {
    switch (s_sdui.secWizMode) {
        case SDUI_CIM_HOME:        return UI_CONTENT_TOP + 2;  // 17 (headerless full-height home cards!)
        case SDUI_CIM_MARRIAGE:    return UI_CONTENT_TOP + 48; // 63 (under 44 px status card @ y=16..60)
        case SDUI_CIM_VIN_SYNC:    return UI_CONTENT_TOP + 40; // 55 (under 36 px VIN summary @ y=16..52)
        case SDUI_CIM_BUS_MODS:    return UI_CONTENT_TOP + 40; // 55 (under 36 px mask summary @ y=16..52)
        case SDUI_CIM_KEYS:        return UI_CONTENT_TOP + 52; // 67 (under 48 px key/prompt card @ y=16..64)
        case SDUI_CIM_PIN_EDIT:    return UI_CONTENT_TOP + 48; // 63 (under 44 px PIN card @ y=16..60)
        case SDUI_CIM_SCL_BUILDER: return UI_CONTENT_TOP + 68; // 83 (under 64 px wizard banner + progress bar @ y=16..80)
        case SDUI_CIM_SAS_BACKUP:  return UI_CONTENT_TOP + 52; // 67 (under 48 px SAS/NVM card @ y=16..64)
        case SDUI_CIM_EEP_INSPECT: return UI_CONTENT_TOP + 64; // 79 (under 60 px 93LC66A header @ y=16..76)
        default: break;
    }
    (void)scr;
    return UI_SUB_BODY_TOP + 4;
}

int sduiSecRowHeight(ScreenId scr) {
    (void)scr;
    if (s_sdui.secWizMode == SDUI_CIM_HOME) return 58;
    return 50;
}

int sduiSecItemCount(ScreenId scr, const SaabDiagUiCache* c) {
    if (!c) return 0;
    switch (s_sdui.secWizMode) {
        case SDUI_CIM_HOME:
            return 5; // 4 plain-English workflow cards + bottom [ EXIT ]
        case SDUI_CIM_MARRIAGE:
            return 11; // [ < BACK ] + 8 workflows/switches + Tech Hex toggle + [ < BACK ]
        case SDUI_CIM_VIN_SYNC:
            return 4 + static_cast<int>(saabDiagVinSyncTargetCount()) + 1;
        case SDUI_CIM_BUS_MODS:
            return 3 + 24 + 1; // [ < BACK ], Read, Save, 24 modules, [ < BACK ]
        case SDUI_CIM_KEYS:
            return 16; // [ < BACK ], Read, PIN, 4 wizard steps, Sync T8, Erase, 5 slots, Tech Hex, [ < BACK ]
        case SDUI_CIM_PIN_EDIT:
            return 8;  // [ < BACK ], 4 byte steppers, Verify PIN, Write PIN to 93LC66A, [ < BACK ]
        case SDUI_CIM_SCL_BUILDER:
            return s_sdui.secShowTechHex
                       ? (7 + static_cast<int>(CIM_FW_PATCH_HUNK_COUNT) + 1)
                       : 7; // [ < BACK ], Step 1..4, Tech toggle, (optional hunks + 3-bank CRC), [ < BACK ]
        case SDUI_CIM_SAS_BACKUP:
            return 7;  // [ < BACK ], 0 deg SAS cal, Read Live 93LC66A, Inspect 16-Slot NVM, Heal CRCs, NVS Rollback, [ < BACK ]
        case SDUI_CIM_EEP_INSPECT:
            return 24; // [ < BACK ] + 22 93LC66A items + [ < BACK ]
        default:
            break;
    }
    (void)scr;
    return 0;
}

void sduiSecArm(uint8_t actionId, const char* toastMsg) {
    s_sdui.secArmAction = actionId;
    s_sdui.secArmUntil  = millis() + 3200UL;
    showToast(toastMsg, 2600UL);
    markDirtyBody();
    if (!isHeaderlessShellScreen(curFrame().screen)) markDirtyFooter();
}

bool sduiSecIsArmed(uint8_t actionId, uint32_t nowMs) {
    return (s_sdui.secArmAction == actionId) &&
           (s_sdui.secArmUntil != 0U) &&
           (static_cast<int32_t>(nowMs - s_sdui.secArmUntil) < 0);
}

// =============================================================================
// Shared 93LC66A Inspector Renderer (supports both Headerless CIM Adjustment
// and Headered BENCH TOOLBOX)
// =============================================================================
void sduiDraw93Lc66Inspector(StripCanvas& c, const SaabDiagUiCache& d, int topCardY,
                             int listTop, int visH, int rowH, int scrollY, int rowW,
                             uint32_t matteBg, uint32_t nowMs, bool headerlessMode) {
    const UiThemePalette& p = g_ui.pal;
    const SaabDiagSecurityView& s = d.sec;
    const int hdrH = headerlessMode ? 60 : 66;
    if (c.intersectsY(topCardY, hdrH + 2)) {
        const bool allOk = (s.eepValidCrcs24 == 24U);
        uiDrawIcmRecessedPanel(c, 8, topCardY, ICM_LCD_WIDTH - 16, hdrH, p, nullptr,
                               allOk ? p.primary : COL_AMBER, 6);
        char l1[56], l2[68], badge[18];
        snprintf(l1, sizeof(l1), "%s [%s%s]",
                 s.loadedEepName,
                 s.eepXorMasked ? "XOR-32" : "PLAIN",
                 s.eepWordSwapped ? "+SWAP" : "");
        snprintf(l2, sizeof(l2), "VIN:%s  Keys:%u/5  PIN:%02X%02X%02X%02X",
                 s.eepVin, s.eepKeyCount,
                 s.eepPin4[0], s.eepPin4[1], s.eepPin4[2], s.eepPin4[3]);
        snprintf(badge, sizeof(badge), "%u/24 CRC", s.eepValidCrcs24);
        c.setClipRect(14, topCardY + 4, 344, 22);
        c.setTextDatum(ML_DATUM);
        c.setTextColor(p.bright);
        c.drawString(l1, 14, topCardY + 14, &g_font24);
        c.clearClipRect();
        uiDrawIcmPillBadge(c, ICM_LCD_WIDTH - 96, topCardY + 5, 82, 20, badge,
                           allOk ? uiBlendRgb(0x0E141AUL, p.primary, 40U) : 0x221706UL,
                           allOk ? p.primary : COL_AMBER, allOk ? p.primary : COL_AMBER, &fonts::Font2, 4);
        c.setTextDatum(ML_DATUM);
        c.setTextColor(p.primary);
        c.drawString(l2, 14, topCardY + 34, &fonts::Font2);
        c.setClipRect(14, topCardY + 45, ICM_LCD_WIDTH - 28, 14);
        c.setTextColor(uiSubtleTextCol(p));
        const char* line3 = headerlessMode
                                ? (s.inCarReleaseStatus[0] ? s.inCarReleaseStatus : d.status.statusText)
                                : (s.lastVirginSavedPath[0] ? s.lastVirginSavedPath : d.status.statusText);
        c.drawString(line3, 14, topCardY + 52, &fonts::Font0);
        c.clearClipRect();
    }

    const int totalRows = headerlessMode ? 24 : 22;
    if (c.intersectsY(listTop, visH)) {
        c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
        for (int row = 0; row < totalRows; ++row) {
            const int ry = listTop + row * rowH - scrollY;
            if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
            if (!c.intersectsY(ry, rowH)) continue;
            const bool sel = (row == curFrame().selectedIdx);

            if (headerlessMode && (row == 0 || row == (totalRows - 1))) {
                sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                continue;
            }
            const int i = headerlessMode ? (row - 1) : row;
            char t[44], sub[56], bdTxt[18];
            uint32_t bdC = p.primary;
            if (i == 0) {
                snprintf(t, sizeof(t), "Security PIN (4-Byte Code)");
                snprintf(sub, sizeof(sub), "ASCII: %c%c%c%c  |  rec_04",
                         (s.eepPin4[0] >= 32 && s.eepPin4[0] < 127) ? s.eepPin4[0] : '.',
                         (s.eepPin4[1] >= 32 && s.eepPin4[1] < 127) ? s.eepPin4[1] : '.',
                         (s.eepPin4[2] >= 32 && s.eepPin4[2] < 127) ? s.eepPin4[2] : '.',
                         (s.eepPin4[3] >= 32 && s.eepPin4[3] < 127) ? s.eepPin4[3] : '.');
                snprintf(bdTxt, sizeof(bdTxt), "%02X%02X%02X%02X", s.eepPin4[0], s.eepPin4[1], s.eepPin4[2], s.eepPin4[3]);
            } else if (i < 6) {
                const int kIdx = i - 1;
                const uint8_t* k = s.eepKeyIds[kIdx];
                snprintf(t, sizeof(t), "Transponder Key Slot %d", kIdx + 1);
                snprintf(sub, sizeof(sub), "rec_08 +0x%02X (4-Byte Slot)", static_cast<unsigned>(4U + kIdx * 4U));
                snprintf(bdTxt, sizeof(bdTxt), "%02X%02X%02X%02X", k[0], k[1], k[2], k[3]);
            } else {
                const SaabDiag93Lc66BlockView& b = s.blocks[i - 6];
                if (headerlessMode) {
                    snprintf(t, sizeof(t), "rec_%02X  %s", b.blockId, b.label);
                    snprintf(sub, sizeof(sub), "Len %u B @ 0x%03X  |  %s",
                             b.len, static_cast<unsigned>(b.ee1),
                             b.dualCopy ? "Primary + Mirror CRC16" : "Primary CRC16");
                } else {
                    const bool clr = b.clearedOnVirgin && !(b.blockId == 0x0D && s_sdui.secOptKeepScl);
                    snprintf(t, sizeof(t), "Block %02X  %s", b.blockId, b.label);
                    snprintf(sub, sizeof(sub), "Len %u B  |  %s",
                             b.len, b.dualCopy ? "Dual Redundant Copy" : (clr ? "Single Copy" : "Factory Cal"));
                }
                const bool ok = b.crc1Ok && (!b.dualCopy || b.crc2Ok);
                snprintf(bdTxt, sizeof(bdTxt), ok ? "CRC OK" : (b.crc1Ok || b.crc2Ok ? "1/2 OK" : "CRC ERR"));
                bdC = ok ? p.primary : (b.crc1Ok || b.crc2Ok ? COL_AMBER : COL_RED);
            }
            uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                             t, sub, sduiRowTitleFont(c, t, 300), &fonts::Font2, bdTxt, matteBg, bdC, bdC,
                             false, 0U, listTop, listTop + visH);
        }
        c.clearClipRect();
        sduiDrawScrollbar(c, listTop, visH, totalRows * rowH, curFrame().scrollPx);
    }

    if (!headerlessMode) {
        const bool armed = sduiSecIsArmed(30U, nowMs);
        sduiDrawFooterButtons(c, "Back to List", UI_ACT_STYLE_NEUTRAL, false,
                              armed ? "Confirm Default" : (s.eepXorMasked ? "Save ChipDef" : "Save Virgin"),
                              armed ? UI_ACT_STYLE_DANGER : UI_ACT_STYLE_SUCCESS, armed);
    }
}

// =============================================================================
// Headerless CIM Adjustment & BENCH TOOLBOX Renderer
// =============================================================================
void sduiDrawTopStatusBanner(StripCanvas& c, int y, int h, const char* line1, const char* line2,
                             uint32_t borderCol, const char* optPill = nullptr, uint32_t pillCol = 0U) {
    if (!c.intersectsY(y, h + 2)) return;
    const UiThemePalette& p = g_ui.pal;
    uiDrawIcmRecessedPanel(c, 8, y, ICM_LCD_WIDTH - 16, h, p, nullptr, borderCol, 6);
    c.fillRoundRect(11, y + 5, 3, h - 10, 1, borderCol);

    int maxL1W = ICM_LCD_WIDTH - 34;
    if (optPill && optPill[0]) {
        const uint32_t pc = pillCol ? pillCol : borderCol;
        const int pw = min(118, static_cast<int>(c.textWidth(optPill, &fonts::Font2)) + 14);
        uiDrawIcmPillBadge(c, ICM_LCD_WIDTH - 14 - pw, y + 5, pw, 18, optPill,
                           uiRecessedWellCol(p), pc, pc, &fonts::Font2, 4);
        maxL1W = (ICM_LCD_WIDTH - 14 - pw) - 22;
    }

    if (line1 && line1[0]) {
        c.setClipRect(18, y + 2, maxL1W, (line2 && line2[0]) ? (h / 2) : (h - 4));
        c.setTextDatum(ML_DATUM);
        c.setTextColor(p.bright);
        c.drawString(line1, 18, (line2 && line2[0]) ? (y + 13) : (y + h / 2), &fonts::Font2);
        c.clearClipRect();
    }
    if (line2 && line2[0]) {
        c.setClipRect(18, y + h / 2 - 1, ICM_LCD_WIDTH - 32, h - (h / 2));
        c.setTextDatum(ML_DATUM);
        c.setTextColor(p.primary);
        c.drawString(line2, 18, y + h - 12, &fonts::Font2);
        c.clearClipRect();
    }
}

void sduiDrawSecSub(StripCanvas& c, ScreenId scr, const SaabDiagUiCache& d, const VehicleStateSnapshot& st, uint32_t nowMs) {
    (void)st;
    const UiThemePalette& p = g_ui.pal;
    const SaabDiagSecurityView& s = d.sec;
    const int listTop = sduiSecListTop(scr);
    const int visH    = saabDiagUiListVisH(scr);
    const int rowH    = sduiSecRowHeight(scr);
    const int scrollY = static_cast<int>(lroundf(curFrame().scrollPx));
    const int rowW    = ICM_LCD_WIDTH - SCROLLBAR_W - 14;
    const uint32_t matteBg = uiBlendRgb(0x0E1318UL, p.panel, 80U);
    const bool showHex = s_sdui.secShowTechHex;

    // ---- CIM Adjustments Home (Headerless y = 15..319, 4 Cards + Bottom [ EXIT ]) ----
    if (s_sdui.secWizMode == SDUI_CIM_HOME) {
        char keyBadge[16];
        if (s.keysValid) {
            snprintf(keyBadge, sizeof(keyBadge), "%u/5 KEYS", static_cast<unsigned>(s.keyCount));
        } else {
            strcpy(keyBadge, "OPEN >");
        }
        const char* titles[4] = {
            "1. Module Marriage & Divorce",
            "2. Keys & Remotes",
            CIM_UI_OPT3_MENU_LABEL,
            "4. Steering Zero & Live NVM"
        };
        const char* subs[4] = {
            "Pair ECM/CIM, sync VIN, edit 93LC66A modules & divorce",
            "Live 93LC66A key count, PIN check/write, add keys & sync T8",
            "4-Step live PSRAM read, patch & flash wizard (zero SD files)",
            "0 deg SAS cal, live 93LC66A PSRAM read, CRC heal & NVS rollback"
        };
        const char* badges[4] = {
            "OPEN >",
            keyBadge,
            "WIZARD >",
            s.nvsSnapshotValid ? "NVS BKP" : "OPEN >"
        };

        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < 5; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);
                if (i == 4) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, true, listTop, listTop + visH);
                } else {
                    const uint32_t bdC = (i == 2) ? COL_AMBER : p.primary;
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     titles[i], subs[i],
                                     sduiRowTitleFont(c, titles[i], 316), &fonts::Font2,
                                     badges[i],
                                     (i == 2) ? 0x221706UL : matteBg,
                                     bdC, bdC,
                                     true, (i == 2) ? COL_AMBER : 0U,
                                     listTop, listTop + visH);
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, 5 * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 1: 1. Module Marriage & Divorce -------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_MARRIAGE) {
        char l1[76], l2[76];
        if (s.immoProbed) {
            snprintf(l1, sizeof(l1), "%s  |  CIM VIN: %s",
                     s.cimIsVirgin ? "Virgin / Released CIM" : "CIM Paired (Has Keys)",
                     s.cimVin[0] ? s.cimVin : "?");
        } else {
            snprintf(l1, sizeof(l1), "Chassis VIN: %s",
                     s.chassisVin[0] ? s.chassisVin : (d.status.detectedVin[0] ? d.status.detectedVin : "Tap Check Status"));
        }
        const char* latestLog = s.inCarReleaseStatus[0] ? s.inCarReleaseStatus
                              : (s.immoStepLog[3][0] ? s.immoStepLog[3] : d.status.statusText);
        snprintf(l2, sizeof(l2), "%s", latestLog[0] ? latestLog : "Turn ignition ON (engine OFF) before pairing");
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 44, l1, l2,
                                d.status.busy ? COL_AMBER : p.primary,
                                d.status.busy ? "WORKING" : "MARRIAGE",
                                d.status.busy ? COL_AMBER : p.primary);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                    continue;
                }
                if (i == 8) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Keep Factory SCL Paired on Divorce",
                                     "Leave physical column lock married during CIM divorce",
                                     &g_font24, &fonts::Font2,
                                     s_sdui.secOptKeepScl ? "ON" : "OFF",
                                     0U, 0U, 0U, false, 0U, listTop, listTop + visH);
                    continue;
                }
                if (i == 9) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Show Technical Hex Details",
                                     "Reveal GMLAN DIDs & service codes",
                                     &g_font24, &fonts::Font2,
                                     showHex ? "ON" : "OFF",
                                     0U, 0U, 0U, false, 0U, listTop, listTop + visH);
                    continue;
                }

                const char* title = "";
                const char* sub   = "";
                const char* badge = "RUN";
                uint32_t bdC      = p.primary;
                bool hasArrow     = false;

                if (i == 1) {
                    title = "Check CIM & Engine Status";
                    sub   = showHex ? "Reads CIM $1A 90/44 & T8 ECM 0x7E0 pairing state"
                                    : "Checks whether CIM & Engine ECU are paired";
                    badge = "CHECK";
                } else if (i == 2) {
                    const bool armed = sduiSecIsArmed(11U, nowMs);
                    title = "Pair Replacement Engine ECU (Add ECM)";
                    sub   = showHex ? "0x7E0 $27/$3B90/$AE60 -> CIM $3B61/$66"
                                    : "Marries a replacement Trionic 8 ECM to your CIM";
                    badge = armed ? "TAP CONFIRM" : "ADD ECM";
                    bdC   = armed ? COL_RED : COL_AMBER;
                } else if (i == 3) {
                    const bool armed = sduiSecIsArmed(12U, nowMs);
                    title = "Pair Replacement CIM (Add CIM)";
                    sub   = showHex ? "$3B90 + $3B4A..4C + $3B6C/$63/$66 key rescue"
                                    : "Marries a virgin/released CIM & rescues keys from ECM";
                    badge = armed ? "TAP CONFIRM" : "ADD CIM";
                    bdC   = armed ? COL_RED : COL_AMBER;
                } else if (i == 4) {
                    title    = "Sync Chassis VIN Across Modules";
                    sub      = showHex ? "Writes 17-byte VIN ($3B 90) to selected ECUs"
                                       : "Updates replaced body, audio or cluster modules with VIN";
                    badge    = "OPEN >";
                    hasArrow = true;
                } else if (i == 5) {
                    title    = "Configured Bus Modules (Add / Remove)";
                    sub      = showHex ? "Edit CIM DIDs $1A/$3B 4A, 4B & 4C bitmasks"
                                       : "Toggle which modules are installed in this car";
                    badge    = "OPEN >";
                    hasArrow = true;
                } else if (i == 6) {
                    const bool armed = sduiSecIsArmed(14U, nowMs);
                    title = "Pair Stock Column Lock (Factory SCL)";
                    sub   = showHex ? "$AE EC/EE 01 · Working physical SCL (Card 3 = Delete)"
                                    : "For working physical SCL only — Card 3 deletes SCL";
                    badge = armed ? "TAP CONFIRM" : "PAIR SCL";
                    bdC   = armed ? COL_RED : p.primary;
                } else if (i == 7) {
                    const bool armed = sduiSecIsArmed(31U, nowMs);
                    title = "In-Car CIM Divorce / Release";
                    sub   = showHex ? "544B NVS snapshot -> 93LC66A RAM applet divorce & 24/24 CRC"
                                    : "Saves 544B NVS snapshot, then divorces 93LC66A via RAM applet";
                    badge = armed ? "TAP CONFIRM" : "DIVORCE";
                    bdC   = armed ? COL_RED : COL_AMBER;
                }

                uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                 title, sub, sduiRowTitleFont(c, title, 304), &fonts::Font2,
                                 badge, (bdC == COL_RED) ? 0x260A0CUL : matteBg, bdC, bdC,
                                 hasArrow, 0U, listTop, listTop + visH);
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 1A: Sync Chassis VIN Across Modules ---------------------------
    if (s_sdui.secWizMode == SDUI_CIM_VIN_SYNC) {
        const int tCnt = static_cast<int>(saabDiagVinSyncTargetCount());
        uint8_t selCnt = 0U;
        for (int k = 0; k < tCnt; ++k) {
            if ((s_sdui.secVinSelMask & (1UL << k)) != 0UL) selCnt++;
        }
        char hdr1[76];
        snprintf(hdr1, sizeof(hdr1), "Car VIN: %s  |  %s",
                 s.chassisVin[0] ? s.chassisVin : "Tap Scan Online Modules",
                 s.lastVinSyncSummary[0] ? s.lastVinSyncSummary : d.status.statusText);
        char pill[16];
        snprintf(pill, sizeof(pill), "%u SELECTED", static_cast<unsigned>(selCnt));
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 36, hdr1, nullptr,
                                d.status.busy ? COL_AMBER : p.primary, pill, p.primary);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                } else if (i == 1) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Scan Online Modules",
                                     "Checks all modules on P-Bus & I-Bus for VIN mismatches",
                                     &g_font24, &fonts::Font2, "SCAN",
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                } else if (i == 2) {
                    const bool armed = sduiSecIsArmed(2U, nowMs);
                    char bTxt[18];
                    if (armed) strcpy(bTxt, "TAP CONFIRM");
                    else snprintf(bTxt, sizeof(bTxt), "SYNC (%u)", static_cast<unsigned>(selCnt));
                    const uint32_t bc = armed ? COL_RED : ((selCnt > 0U) ? COL_EMERALD : COL_AMBER);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Write Car VIN to Checked Modules",
                                     showHex ? "Sends GMLAN $3B 90 VIN write to [X] modules"
                                             : "Syncs Chassis VIN into every [X] checked module",
                                     &g_font24, &fonts::Font2, bTxt,
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                } else if (i == 3) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     (selCnt > 0U) ? "Clear Module Selection" : "Select All Mismatched Modules",
                                     "Tap any module row below to toggle [X]",
                                     &g_font24, &fonts::Font2, (selCnt > 0U) ? "CLEAR" : "AUTO",
                                     matteBg, p.line, p.bright, false, 0U, listTop, listTop + visH);
                } else {
                    const int tIdx = i - 4;
                    SaabDiagVinSyncTargetInfo t{};
                    saabDiagGetVinSyncTarget(static_cast<size_t>(tIdx), t);
                    const bool checked = (s_sdui.secVinSelMask & (1UL << tIdx)) != 0UL;
                    const bool online  = (s.liveTargetOnline[tIdx] != 0U);
                    const uint8_t vst  = s.liveTargetVinState[tIdx];
                    char title[52], sub[56];
                    snprintf(title, sizeof(title), "[%c] %s  %s", checked ? 'X' : ' ', t.code, t.name);
                    if (showHex) {
                        snprintf(sub, sizeof(sub), "%s 0x%03X/0x%03X", saabDiagBusShortLabel(t.bus), t.reqId, t.respId);
                    } else {
                        snprintf(sub, sizeof(sub), "%s module",
                                 (t.bus == SaabDiag::BusType::PBUS_500K) ? "Powertrain / Chassis Bus" : "Body / Cabin Bus");
                    }
                    const char* bTxt = (vst == 1U) ? "VIN OK"
                                     : (vst == 2U) ? "MISMATCH"
                                     : (vst == 3U) ? "SYNC ERR"
                                     : (online ? "ONLINE" : "OFFLINE");
                    const uint32_t bCol = (vst == 3U) ? COL_RED
                                        : (vst == 2U || checked) ? COL_AMBER
                                        : (online ? p.primary : uiSubtleTextCol(p));
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     title, sub, sduiRowTitleFont(c, title, 306), &fonts::Font2,
                                     bTxt,
                                     checked ? 0x221706UL : (online ? uiBlendRgb(0x0E141AUL, p.primary, 40U) : matteBg),
                                     checked ? COL_AMBER : (online ? p.primary : p.line),
                                     bCol, false, 0U, listTop, listTop + visH);
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 1B: Configured Bus Modules (Add / Remove) ---------------------
    if (s_sdui.secWizMode == SDUI_CIM_BUS_MODS) {
        char hdr1[80];
        if (showHex) {
            snprintf(hdr1, sizeof(hdr1), "Masks 4A:%02X 4B:%02X 4C:%02X  |  %s",
                     s_sdui.secMaskDirty ? s_sdui.secEdit4A : s.edit4A,
                     s_sdui.secMaskDirty ? s_sdui.secEdit4B : s.edit4B,
                     s_sdui.secMaskDirty ? s_sdui.secEdit4C : s.edit4C,
                     d.status.statusText);
        } else {
            snprintf(hdr1, sizeof(hdr1), "%s",
                     s.masksValid ? (s_sdui.secMaskDirty ? "Unsaved module changes — tap Save Module List"
                                                         : "Tap a module to add or remove it from CIM")
                                  : "Tap Read Equipped Modules to load car config");
        }
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 36, hdr1, nullptr,
                                s_sdui.secMaskDirty ? COL_AMBER : p.primary,
                                s_sdui.secMaskDirty ? "EDITED" : (s.masksValid ? "LOADED" : "READ"),
                                s_sdui.secMaskDirty ? COL_AMBER : p.primary);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                } else if (i == 1) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Read Equipped Modules from CIM",
                                     "Reads current CIM module list & checks online presence",
                                     &g_font24, &fonts::Font2, "READ",
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                } else if (i == 2) {
                    const bool armed = sduiSecIsArmed(1U, nowMs);
                    const uint32_t bc = armed ? COL_RED : (s_sdui.secMaskDirty ? COL_EMERALD : p.primary);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Save Module List to CIM",
                                     showHex ? "Writes 93LC66A rec_13 + Primary/Mirror CRCs via RAM applet"
                                             : "Saves your added/removed module changes to CIM 93LC66A",
                                     &g_font24, &fonts::Font2, armed ? "TAP CONFIRM" : "SAVE",
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                } else {
                    const uint8_t idx    = static_cast<uint8_t>(i - 3);
                    const uint8_t didOff = idx / 8U;
                    const uint8_t bit    = idx & 7U;
                    const uint8_t orig   = (didOff == 0U) ? s.mask4A : ((didOff == 1U) ? s.mask4B : s.mask4C);
                    const uint8_t cur    = s_sdui.secMaskDirty
                        ? ((didOff == 0U) ? s_sdui.secEdit4A : ((didOff == 1U) ? s_sdui.secEdit4B : s_sdui.secEdit4C))
                        : ((didOff == 0U) ? s.edit4A : ((didOff == 1U) ? s.edit4B : s.edit4C));
                    const bool isSet   = ((cur >> bit) & 1U) != 0U;
                    const bool changed = (((orig ^ cur) >> bit) & 1U) != 0U;
                    const bool online  = (idx < SAAB_DIAG_MAX_VIN_SYNC) && (s.liveTargetOnline[idx] != 0U);

                    const char* plainState = isSet
                        ? (online ? "Configured & Online" : "Configured in CIM (Not responding)")
                        : (online ? "Detected on bus (Not configured)" : "Not configured in car");
                    const char* badgeTxt = changed
                        ? (isSet ? "+ADD *" : "-REM *")
                        : (isSet ? (online ? "EQUIPPED" : "MISSING") : (online ? "UNMARRIED" : "OFF"));
                    const uint32_t stCol = changed ? COL_AMBER
                        : (isSet ? (online ? p.primary : COL_RED)
                                 : (online ? COL_AMBER : uiSubtleTextCol(p)));
                    const uint32_t stBd  = changed ? COL_AMBER
                        : (isSet ? (online ? p.primary : COL_RED)
                                 : (online ? COL_AMBER : p.line));
                    const uint32_t stFill = (isSet && online) ? uiBlendRgb(0x0E141AUL, p.primary, 40U)
                        : ((isSet && !online) ? 0x260A0CUL : ((!isSet && online) ? 0x221706UL : matteBg));

                    char sub[64];
                    if (showHex) {
                        snprintf(sub, sizeof(sub), "%s  |  $%02X.%u", plainState, 0x4AU + didOff, bit);
                    } else {
                        snprintf(sub, sizeof(sub), "%s", plainState);
                    }
                    const char* lbl = sduiPlainBusModuleName(didOff, bit);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     lbl, sub, sduiRowTitleFont(c, lbl, 304), &fonts::Font2,
                                     badgeTxt, stFill, stBd, stCol, false, 0U, listTop, listTop + visH);
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 2: 2. Keys & Remotes ------------------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_KEYS) {
        const uint32_t bd = (s.keyStage == SD_KWIZ_ERROR) ? COL_RED
                          : (s.keyStage == SD_KWIZ_WAIT_REMOTE || s.keyStage == SD_KWIZ_WAIT_KEY_ON) ? COL_AMBER
                          : p.primary;
        char l1[72];
        if (showHex) {
            snprintf(l1, sizeof(l1), "Keys: %u/5  |  PIN: %02X %02X %02X %02X%s",
                     s.keyCount,
                     s_sdui.secPinDirty ? s_sdui.secPinBytes[0] : s.pinBytes[0],
                     s_sdui.secPinDirty ? s_sdui.secPinBytes[1] : s.pinBytes[1],
                     s_sdui.secPinDirty ? s_sdui.secPinBytes[2] : s.pinBytes[2],
                     s_sdui.secPinDirty ? s_sdui.secPinBytes[3] : s.pinBytes[3],
                     s.pinFromSas ? " (Vault)" : "");
        } else {
            snprintf(l1, sizeof(l1), "Programmed Keys: %u / 5   |   PIN: %s",
                     s.keyCount,
                     s.pinAuthed ? "Verified" : (s.pinFromSas ? "Auto-Loaded (Vault)" : "Tap PIN Row"));
        }
        const char* l2 = s.keyPrompt[0] ? s.keyPrompt : d.status.statusText;
        char kPill[16];
        snprintf(kPill, sizeof(kPill), "%u/5 KEYS", static_cast<unsigned>(s.keyCount));
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 48, l1, l2, bd, kPill, bd);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                    continue;
                }
                if (i == 14) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Show Technical Hex Details",
                                     "Show transponder IDs & GMLAN command codes",
                                     &g_font24, &fonts::Font2,
                                     showHex ? "ON" : "OFF",
                                     0U, 0U, 0U, false, 0U, listTop, listTop + visH);
                    continue;
                }

                char t[48], sub[64], bdTxt[16];
                uint32_t bdC  = p.primary;
                bool hasArrow = false;

                if (i == 1) {
                    strcpy(t, "Read Live Key & Remote Count");
                    strcpy(sub, showHex ? "Reads live 93LC66A rec_08/rec_09 into PSRAM via RAM applet"
                                        : "Reads programmed keys & remotes straight from CIM 93LC66A");
                    strcpy(bdTxt, "READ");
                } else if (i == 2) {
                    strcpy(t, "Check / Enter Security PIN");
                    strcpy(sub, showHex ? "Edit, verify ($3B 60) or write rec_04 PIN via RAM applet"
                                        : "Verify or update 4-byte immobilizer security PIN");
                    strcpy(bdTxt, s.pinAuthed ? "VERIFIED" : "PIN >");
                    hasArrow = true;
                } else if (i == 3) {
                    strcpy(t, "Add Key / Sync Remote");
                    strcpy(sub, showHex ? "Step 1: Enter $AE 03 00/05 key-learn mode" : "Step 1: Start key-learn wizard with working key ON");
                    strcpy(bdTxt, "STEP 1");
                    bdC = (s.keyStage == SD_KWIZ_IDLE) ? COL_EMERALD : p.primary;
                } else if (i == 4) {
                    snprintf(t, sizeof(t), "Program Key #%u & Sync Remote",
                             static_cast<unsigned>(s.currentKeySlot ? s.currentKeySlot : 1U));
                    strcpy(sub, showHex ? "Step 2: $AE 03 11/12/17 + $3B 67 commit" : "Step 2: Learn inserted key, then press UNLOCK 1/sec");
                    strcpy(bdTxt, "STEP 2");
                    bdC = (s.keyStage == SD_KWIZ_WAIT_KEY_ON) ? COL_AMBER : p.primary;
                } else if (i == 5) {
                    strcpy(t, "Advance to Next Key Slot");
                    strcpy(sub, showHex ? "Step 3 (optional): $AE 03 13 next slot" : "Step 3 (optional): Prepare slot for another key");
                    strcpy(bdTxt, "NEXT");
                    bdC = (s.keyStage == SD_KWIZ_WAIT_REMOTE) ? COL_AMBER : p.primary;
                } else if (i == 6) {
                    strcpy(t, "Finish Wizard & Sync T8");
                    strcpy(sub, showHex ? "Step 4: $AE 03 14 exit + $3B 61 T8 sync" : "Step 4: Save learned keys & update Engine ECU");
                    strcpy(bdTxt, "FINISH");
                    bdC = (s.keyStage == SD_KWIZ_WAIT_REMOTE) ? COL_EMERALD : p.primary;
                } else if (i == 7) {
                    strcpy(t, "Sync Keys to T8 ECM");
                    strcpy(sub, showHex ? "Sends CIM $3B 61 transponder table sync" : "Copies current CIM key list to Trionic 8 Engine ECU");
                    strcpy(bdTxt, "SYNC T8");
                } else if (i == 8) {
                    const bool armed = sduiSecIsArmed(20U, nowMs);
                    strcpy(t, "Erase Lost Keys");
                    strcpy(sub, showHex ? "544B NVS snapshot -> clears 93LC66A rec_08/rec_09 via applet"
                                        : "Clears all 5 key slots in 93LC66A (saves NVS rollback)");
                    strcpy(bdTxt, armed ? "TAP CONFIRM" : "ERASE");
                    bdC = COL_RED;
                } else {
                    const int slotIdx = i - 9; // 0..4
                    const uint8_t* k = s.keyIds[slotIdx];
                    const uint8_t* r = s.remoteSlots[slotIdx];
                    const bool empty = ((k[0] | k[1] | k[2] | k[3]) == 0U) ||
                                       (k[0] == 0xFF && k[1] == 0xFF && k[2] == 0xFF && k[3] == 0xFF);
                    snprintf(t, sizeof(t), "Key Slot %d", slotIdx + 1);
                    if (showHex) {
                        snprintf(sub, sizeof(sub), "ID:%02X%02X%02X%02X  REM:%02X%02X%02X%02X",
                                 k[0], k[1], k[2], k[3], r[0], r[1], r[2], r[3]);
                    } else {
                        const bool hasRem = ((r[0] | r[1] | r[2] | r[3]) != 0U) &&
                                            !(r[0] == 0xFF && r[1] == 0xFF && r[2] == 0xFF && r[3] == 0xFF);
                        snprintf(sub, sizeof(sub), empty ? "Open key slot"
                                                         : (hasRem ? "Key & remote paired" : "Transponder paired"));
                    }
                    strcpy(bdTxt, empty ? "EMPTY" : "ACTIVE");
                    if (empty) bdC = p.dim;
                }

                uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                 t, sub, sduiRowTitleFont(c, t, 304), &fonts::Font2,
                                 bdTxt, (bdC == COL_RED) ? 0x260A0CUL : matteBg, bdC, bdC,
                                 hasArrow, 0U, listTop, listTop + visH);
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 2A: Check / Enter Security PIN --------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_PIN_EDIT) {
        if (!s_sdui.secPinDirty) {
            memcpy(s_sdui.secPinBytes, s.pinBytes, 4U);
            s_sdui.secPinDirty = true;
        }
        char l1[64];
        snprintf(l1, sizeof(l1), "Security PIN: %02X %02X %02X %02X   (%c%c%c%c)",
                 s_sdui.secPinBytes[0], s_sdui.secPinBytes[1],
                 s_sdui.secPinBytes[2], s_sdui.secPinBytes[3],
                 (s_sdui.secPinBytes[0] >= 32 && s_sdui.secPinBytes[0] < 127) ? s_sdui.secPinBytes[0] : '.',
                 (s_sdui.secPinBytes[1] >= 32 && s_sdui.secPinBytes[1] < 127) ? s_sdui.secPinBytes[1] : '.',
                 (s_sdui.secPinBytes[2] >= 32 && s_sdui.secPinBytes[2] < 127) ? s_sdui.secPinBytes[2] : '.',
                 (s_sdui.secPinBytes[3] >= 32 && s_sdui.secPinBytes[3] < 127) ? s_sdui.secPinBytes[3] : '.');
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 44, l1,
                                "Tap left half of a byte row for -1, right half for +1",
                                s.pinAuthed ? COL_EMERALD : p.primary,
                                s.pinAuthed ? "AUTH OK" : (s.pinFromSas ? "VAULT" : "EDIT"),
                                s.pinAuthed ? COL_EMERALD : p.primary);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                } else if (i >= 1 && i <= 4) {
                    const int bIdx = i - 1;
                    char t[28], v[20];
                    snprintf(t, sizeof(t), "PIN Byte %d", bIdx + 1);
                    snprintf(v, sizeof(v), "-  0x%02X (%c)  +",
                             s_sdui.secPinBytes[bIdx],
                             (s_sdui.secPinBytes[bIdx] >= 32 && s_sdui.secPinBytes[bIdx] < 127)
                                 ? s_sdui.secPinBytes[bIdx] : '.');
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     t, "Left side: -1   |   Right side: +1",
                                     &g_font24, &fonts::Font2, v,
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                } else if (i == 5) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Verify PIN with Vehicle CIM",
                                     showHex ? "Sends GMLAN $3B 60 PIN check" : "Checks whether CIM accepts this 4-byte PIN",
                                     &g_font24, &fonts::Font2, "VERIFY",
                                     matteBg, COL_EMERALD, COL_EMERALD, false, 0U, listTop, listTop + visH);
                } else if (i == 6) {
                    const bool armed = sduiSecIsArmed(25U, nowMs);
                    const uint32_t bc = armed ? COL_RED : COL_AMBER;
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Write PIN to CIM 93LC66A",
                                     showHex ? "544B NVS snapshot -> writes rec_04 PIN + CRCs via RAM applet"
                                             : "Commits this 4-byte PIN into CIM 93LC66A via RAM applet",
                                     &g_font24, &fonts::Font2, armed ? "TAP CONFIRM" : "WRITE PIN",
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 3: Option 3 — 4-Step In-PSRAM Guided Firmware Wizard ----------
    if (s_sdui.secWizMode == SDUI_CIM_SCL_BUILDER) {
        const SaabDiagCimFwWizardView& fw = s.fwWiz;
        char usbErr[48] = {0};
        const bool usbOk = g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr));
        const bool isModDetected = (fw.detectedState == static_cast<uint8_t>(CIM_FW_STATE_MODIFIED));
        const bool isStockDetected = (fw.detectedState == static_cast<uint8_t>(CIM_FW_STATE_STOCK));

        const uint32_t banCol = (!usbOk && !fw.running) ? COL_RED
                              : (fw.stage == SD_CIM_FW_ERROR) ? COL_RED
                              : (fw.running) ? COL_AMBER
                              : (fw.stage == SD_CIM_FW_DONE || fw.stage == SD_CIM_FW_STEP4_FLASH) ? COL_EMERALD
                              : p.primary;

        char pill[16];
        if (!usbOk && !fw.running) {
            strcpy(pill, "USB-C REQ");
        } else if (fw.running) {
            snprintf(pill, sizeof(pill), "%u%%", static_cast<unsigned>(fw.percent));
        } else if (fw.stage == SD_CIM_FW_DONE) {
            strcpy(pill, "COMPLETE");
        } else if (fw.stage == SD_CIM_FW_ERROR) {
            strcpy(pill, "ABORTED");
        } else if (fw.stage == SD_CIM_FW_STEP4_FLASH) {
            strcpy(pill, "STEP 4/4");
        } else if (fw.stage == SD_CIM_FW_STEP3_PATCH) {
            strcpy(pill, isModDetected ? "MODIFIED" : "STEP 3/4");
        } else if (fw.stage == SD_CIM_FW_STEP2_DOWNLOAD) {
            strcpy(pill, "STEP 2/4");
        } else {
            strcpy(pill, "STEP 1/4");
        }

        const char* l1 = (!usbOk && !fw.running)
                             ? "CONNECT GUNKDONG USB-C"
                             : (fw.headline[0] ? fw.headline : "Step 1/4: Connect Wired USB-C & Turn Ignition ON");
        const char* l2 = (!usbOk && !fw.running)
                             ? (usbErr[0] ? usbErr : "Connect handheld directly to diagnostic dongle via USB-C")
                             : (fw.detail[0] ? fw.detail : "Tap 1. Connect to Car to check voltage & query $1A");

        const int banY = UI_CONTENT_TOP + 1;
        const int banH = 64;
        if (c.intersectsY(banY, banH + 2)) {
            uiDrawIcmRecessedPanel(c, 8, banY, ICM_LCD_WIDTH - 16, banH, p, nullptr, banCol, 6);
            c.fillRoundRect(11, banY + 5, 3, banH - 10, 1, banCol);
            const int pw = min(116, static_cast<int>(c.textWidth(pill, &fonts::Font2)) + 14);
            uiDrawIcmPillBadge(c, ICM_LCD_WIDTH - 14 - pw, banY + 5, pw, 18, pill,
                               uiRecessedWellCol(p), banCol, banCol, &fonts::Font2, 4);

            const int maxL1W = (ICM_LCD_WIDTH - 14 - pw) - 22;
            c.setClipRect(18, banY + 3, maxL1W, 20);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString(l1, 18, banY + 13, &fonts::Font2);
            c.clearClipRect();

            c.setClipRect(18, banY + 23, ICM_LCD_WIDTH - 32, 18);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.primary);
            c.drawString(l2, 18, banY + 32, &fonts::Font2);
            c.clearClipRect();

            const uint8_t barPct = (fw.stage == SD_CIM_FW_DONE) ? 100U : fw.percent;
            const bool indet = fw.running && (barPct == 0U);
            const uint8_t phase = static_cast<uint8_t>((nowMs / 8UL) & 0xFFU);
            uiDrawIcmProgressBar(c, 18, banY + 47, ICM_LCD_WIDTH - 36, 10,
                                 barPct, indet, phase, p, banCol);
        }

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                    continue;
                }

                if (i == 1) {
                    char s1Sub[68];
                    if (!usbOk) {
                        snprintf(s1Sub, sizeof(s1Sub), "%s",
                                 usbErr[0] ? usbErr : "Plug in wired USB-C cable to diagnostic dongle");
                    } else if (fw.compatOk) {
                        snprintf(s1Sub, sizeof(s1Sub), "USB-C OK · %.2fV · PN %s (%s) · VIN %s",
                                 static_cast<double>(fw.vbatMv) / 1000.0,
                                 fw.endModelPn[0] ? fw.endModelPn : "CIM",
                                 fw.swCalPn[0] ? fw.swCalPn : "12842079AA",
                                 fw.vin[0] ? fw.vin : "-");
                    } else {
                        strcpy(s1Sub, "Checks wired USB-C, battery voltage & $1A 12842079AA ID");
                    }
                    const char* s1Bdg = !usbOk ? "USB-C"
                                      : (fw.running && fw.stage == SD_CIM_FW_STEP1_CONNECT) ? "PROBING"
                                      : (fw.compatOk ? "LINK OK" : "STEP 1");
                    const uint32_t s1Col = !usbOk ? COL_RED : (fw.compatOk ? COL_EMERALD : p.primary);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "1. Connect to Car", s1Sub,
                                     &g_font24, &fonts::Font2, s1Bdg,
                                     matteBg, s1Col, s1Col, false, 0U, listTop, listTop + visH);
                    continue;
                }

                if (i == 2) {
                    char s2Sub[68];
                    if (fw.running && fw.stage == SD_CIM_FW_STEP2_DOWNLOAD) {
                        snprintf(s2Sub, sizeof(s2Sub), "Window %u/%u (%lu / 179,712 B) · Retries: %u",
                                 static_cast<unsigned>(fw.winDone),
                                 static_cast<unsigned>(fw.winTotal),
                                 static_cast<unsigned long>(fw.bytesDone),
                                 static_cast<unsigned>(fw.winRetries));
                    } else if (fw.bankCrcsOk && (isStockDetected || isModDetected)) {
                        snprintf(s2Sub, sizeof(s2Sub), "%s · Banks %04X/%04X/%04X (Retries: %u)",
                                 isModDetected ? "Already Modified in CIM" : "Stock 12842079AA Verified",
                                 fw.calcBankCrcs[0], fw.calcBankCrcs[1], fw.calcBankCrcs[2],
                                 static_cast<unsigned>(fw.winRetries));
                    } else {
                        strcpy(s2Sub, "Live 179,712 B read (175x1KB + 512B) into PSRAM via 0x646");
                    }
                    const bool canStep2 = usbOk && fw.compatOk && !fw.running;
                    const char* s2Bdg = (fw.running && fw.stage == SD_CIM_FW_STEP2_DOWNLOAD) ? "READING"
                                      : isModDetected ? "MODIFIED"
                                      : isStockDetected ? "STOCK OK"
                                      : (canStep2 ? "STEP 2" : "WAIT 1");
                    const uint32_t s2Col = isModDetected ? COL_AMBER
                                         : isStockDetected ? COL_EMERALD
                                         : (canStep2 ? p.primary : p.dim);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "2. Download Current CIM Binary", s2Sub,
                                     &g_font24, &fonts::Font2, s2Bdg,
                                     matteBg, s2Col, s2Col, false, 0U, listTop, listTop + visH);
                    continue;
                }

                if (i == 3) {
                    const bool step3Ready = !fw.running && fw.bankCrcsOk &&
                                            (fw.stage == SD_CIM_FW_STEP3_PATCH || fw.stage == SD_CIM_FW_STEP4_FLASH);
                    const bool patchedInPsram = (fw.stage == SD_CIM_FW_STEP4_FLASH);
                    const char* s3Title = isModDetected ? "3. RESTORE STOCK FIRMWARE"
                                                        : "3. " CIM_UI_WIZ_STEP3_BTN;
                    const char* s3Sub = isModDetected
                        ? "Already Modified — revert hunks & update 3-bank CRCs in PSRAM"
                        : "Applies patch hunks & recalculates 3-bank MCRF4XX CRCs in PSRAM";
                    const char* s3Bdg = patchedInPsram ? "CRC OK"
                                      : (step3Ready ? (isModDetected ? "RESTORE" : "PATCH")
                                                    : (fw.stage == SD_CIM_FW_DONE ? "DONE" : "WAIT 2"));
                    const uint32_t s3Col = patchedInPsram ? COL_EMERALD
                                         : (step3Ready ? COL_AMBER : p.dim);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     s3Title, s3Sub,
                                     sduiRowTitleFont(c, s3Title, 304), &fonts::Font2, s3Bdg,
                                     step3Ready && !patchedInPsram ? 0x221706UL : matteBg,
                                     s3Col, s3Col, false, 0U, listTop, listTop + visH);
                    continue;
                }

                if (i == 4) {
                    const bool readyToFlash = usbOk && !fw.running && (fw.stage == SD_CIM_FW_STEP4_FLASH);
                    const bool isFlashing   = fw.running && (fw.stage == SD_CIM_FW_STEP4_FLASH);
                    char s4Sub[68];
                    if (isFlashing) {
                        snprintf(s4Sub, sizeof(s4Sub), "Programming chunk %u/%u (%u%%) — keep ignition ON",
                                 static_cast<unsigned>(fw.winDone),
                                 static_cast<unsigned>(fw.winTotal),
                                 static_cast<unsigned>(fw.percent));
                    } else if (readyToFlash) {
                        snprintf(s4Sub, sizeof(s4Sub), "%s",
                                 fw.targetApplyMod
                                     ? "Tap once to confirm & flash modified PSRAM image (256B $36)"
                                     : "Tap once to confirm & flash restored stock PSRAM image");
                    } else if (fw.stage == SD_CIM_FW_DONE) {
                        strcpy(s4Sub, "NOR programmed, CIM rebooted, $14 DTCs cleared & PSRAM freed");
                    } else {
                        strcpy(s4Sub, "Complete Steps 1-3 in PSRAM to unlock MOD749 flashing");
                    }
                    const char* s4Bdg = isFlashing ? "FLASHING"
                                      : (fw.stage == SD_CIM_FW_DONE) ? "COMPLETE"
                                      : (readyToFlash ? "CONFIRM" : "LOCKED");
                    const uint32_t s4Col = isFlashing ? COL_AMBER
                                         : (fw.stage == SD_CIM_FW_DONE || readyToFlash) ? COL_EMERALD
                                         : p.dim;
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "4. Flash Updated Module", s4Sub,
                                     &g_font24, &fonts::Font2, s4Bdg,
                                     readyToFlash ? 0x092416UL : matteBg, s4Col, s4Col,
                                     false, readyToFlash ? COL_EMERALD : 0U, listTop, listTop + visH);
                    continue;
                }

                if (i == 5) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Show Technical Bank CRC & Hunk Details",
                                     "Inspect 3-bank CIM_3BANK_MCRF4XX CRCs & hunk addresses",
                                     &g_font24, &fonts::Font2,
                                     showHex ? "ON" : "OFF",
                                     0U, 0U, 0U, false, 0U, listTop, listTop + visH);
                    continue;
                }

                if (showHex && i >= 6 && (i - 6) < static_cast<int>(CIM_FW_PATCH_HUNK_COUNT)) {
                    const size_t hIdx = static_cast<size_t>(i - 6);
                    const cim_fw_patch_hunk_t& hk = g_cim_12842079_patch_hunks[hIdx];
                    char hTitle[48], hSub[64];
                    snprintf(hTitle, sizeof(hTitle), "Patch Hunk #%u @ 0x%06lX (%u B)",
                             static_cast<unsigned>(hIdx + 1U),
                             static_cast<unsigned long>(hk.flash_addr),
                             static_cast<unsigned>(hk.length));
                    snprintf(hSub, sizeof(hSub), "App offset +0x%05lX · Reversible opaque calibration hunk",
                             static_cast<unsigned long>(hk.file_offset));
                    const bool activeMod = (fw.stage == SD_CIM_FW_STEP4_FLASH || fw.stage == SD_CIM_FW_DONE)
                                               ? fw.targetApplyMod
                                               : isModDetected;
                    const char* hBdg = (fw.bankCrcsOk || fw.stage == SD_CIM_FW_DONE)
                                           ? (activeMod ? "MOD" : "STOCK")
                                           : "HUNK";
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     hTitle, hSub, &g_font24, &fonts::Font2, hBdg,
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                    continue;
                }

                if (showHex && i == (6 + static_cast<int>(CIM_FW_PATCH_HUNK_COUNT))) {
                    char crcLine[68];
                    if (fw.appCrc32 != 0UL) {
                        snprintf(crcLine, sizeof(crcLine), "Banks %04X / %04X / %04X  |  CRC32 0x%08lX",
                                 fw.calcBankCrcs[0], fw.calcBankCrcs[1], fw.calcBankCrcs[2],
                                 static_cast<unsigned long>(fw.appCrc32));
                    } else {
                        strcpy(crcLine, "Run Step 2 Download to verify 3-bank CIM_3BANK_MCRF4XX");
                    }
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "3-Bank MCRF4XX & App Integrity", crcLine,
                                     &g_font24, &fonts::Font2,
                                     fw.bankCrcsOk ? "3/3 OK" : "--",
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                    continue;
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 4: 4. Steering Zero & Live NVM (Zero SD Card Files) -----------
    if (s_sdui.secWizMode == SDUI_CIM_SAS_BACKUP) {
        const char* l1 = s.eepLoaded
                             ? "Live 93LC66A (512B + 32B XOR) Loaded in PSRAM"
                             : "Park on level ground with front wheels straight ahead (0 deg)";
        const char* l2 = s.inCarReleaseStatus[0] ? s.inCarReleaseStatus : d.status.statusText;
        const uint32_t bCol = d.status.busy ? COL_AMBER : (s.eepLoaded ? COL_EMERALD : p.primary);
        const char* pill = s.nvsSnapshotValid ? "NVS 544B" : (s.eepLoaded ? "PSRAM OK" : "READY");
        sduiDrawTopStatusBanner(c, UI_CONTENT_TOP + 1, 48, l1, l2, bCol, pill, bCol);

        const int cnt = sduiSecItemCount(scr, &d);
        if (c.intersectsY(listTop, visH)) {
            c.setClipRect(0, listTop, ICM_LCD_WIDTH, visH);
            for (int i = 0; i < cnt; ++i) {
                const int ry = listTop + i * rowH - scrollY;
                if ((ry + rowH) <= listTop || ry >= (listTop + visH)) continue;
                if (!c.intersectsY(ry, rowH)) continue;
                const bool sel = (i == curFrame().selectedIdx);

                if (i == 0 || i == (cnt - 1)) {
                    sduiDrawBackOrExitRow(c, ry, rowW, rowH, sel, false, listTop, listTop + visH);
                } else if (i == 1) {
                    const bool armed = sduiSecIsArmed(15U, nowMs);
                    const uint32_t bc = armed ? COL_RED : COL_AMBER;
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Calibrate Steering Zero (0 deg)",
                                     showHex ? "Sends CIM $AE 04 01 & $AE 05 01 zero-point cal"
                                             : "Straighten steering wheel dead-ahead, then tap twice",
                                     &g_font24, &fonts::Font2,
                                     armed ? "TAP CONFIRM" : "0 DEG CAL",
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                } else if (i == 2) {
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Read Live CIM 93LC66A to PSRAM",
                                     showHex ? "Uploads eeprom_read_loader (867B) -> 80x 0x646 burst -> PSRAM"
                                             : "Loads live 512B NVM + 32B XOR mask into PSRAM (zero SD files)",
                                     &g_font24, &fonts::Font2, s.eepLoaded ? "RELOAD" : "READ",
                                     matteBg, p.primary, p.primary, false, 0U, listTop, listTop + visH);
                } else if (i == 3) {
                    char bdg[16];
                    if (s.eepLoaded) {
                        snprintf(bdg, sizeof(bdg), "%u/24 CRC", static_cast<unsigned>(s.eepValidCrcs24));
                    } else {
                        strcpy(bdg, "INSPECT >");
                    }
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Inspect Live 16-Slot NVM & CRCs",
                                     "View unmasked rec_01..rec_13 Primary + Mirror CRC16 status",
                                     &g_font24, &fonts::Font2, bdg,
                                     matteBg, p.primary, p.primary, true, 0U, listTop, listTop + visH);
                } else if (i == 4) {
                    const bool armed = sduiSecIsArmed(16U, nowMs);
                    const uint32_t bc = armed ? COL_RED : COL_EMERALD;
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Heal & Sync All 16 NVM Slot CRCs",
                                     showHex ? "Repacks 16 Primary+Mirror MCRF4XX CRCs -> eeprom_write_loader"
                                             : "Repairs degraded mirror CRCs & commits changed bytes to CIM",
                                     &g_font24, &fonts::Font2, armed ? "TAP CONFIRM" : "HEAL CRC",
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                } else if (i == 5) {
                    const bool armed = sduiSecIsArmed(17U, nowMs);
                    const uint32_t bc = armed ? COL_RED : (s.nvsSnapshotValid ? COL_AMBER : p.dim);
                    uiDrawIcmCardRow(c, 8, ry + 2, rowW, rowH - 4, p, g_ux.borderStyle, sel,
                                     "Restore Pre-Write NVS Snapshot (544B)",
                                     s.nvsSnapshotValid
                                         ? "Emergency rollback of last pre-write raw512 + xor32 state"
                                         : "Saved automatically in internal NVS before any 93LC66A write",
                                     &g_font24, &fonts::Font2,
                                     armed ? "TAP CONFIRM" : (s.nvsSnapshotValid ? "ROLLBACK" : "EMPTY"),
                                     armed ? 0x260A0CUL : matteBg, bc, bc, false, 0U, listTop, listTop + visH);
                }
            }
            c.clearClipRect();
            sduiDrawScrollbar(c, listTop, visH, cnt * rowH, curFrame().scrollPx);
        }
        return;
    }

    // ---- Card 4A: Headerless 93LC66A Backup Inspector -----------------------
    if (s_sdui.secWizMode == SDUI_CIM_EEP_INSPECT) {
        sduiDraw93Lc66Inspector(c, d, UI_CONTENT_TOP + 1, listTop, visH, rowH, scrollY, rowW, matteBg, nowMs, true);
        return;
    }

}

// =============================================================================
// Row Activation & Touch Routing
// =============================================================================
void sduiSecActivateRowWithTapX(ScreenId scr, const VehicleStateSnapshot& st, int16_t tapX) {
    (void)st;
    SaabDiagUiCache* c = sduiEnsureCache();
    if (!c) return;
    const uint32_t nowMs = millis();
    const int sel = curFrame().selectedIdx;
    const int cnt = sduiSecItemCount(scr, c);

    // ---- CIM Adjustments Home -----------------------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_HOME) {
        if (sel == 0) {
            sduiCimPushView(SDUI_CIM_MARRIAGE);
            if (!c->sec.immoProbed && !c->status.busy) {
                saabDiagRequestImmoProbe();
            }
        } else if (sel == 1) {
            sduiCimPushView(SDUI_CIM_KEYS);
            if (!c->sec.keysValid && !c->status.busy) {
                saabDiagRequestReadKeysAndRemotes();
            }
        } else if (sel == 2) {
            sduiCimPushView(SDUI_CIM_SCL_BUILDER);
            if (!c->sec.fwWiz.running && !c->sec.fwWiz.compatOk && g_dongle.isFlashTransportReady()) {
                saabDiagRequestCimFwWizStep1Connect();
            }
            markDirtyAll();
        } else if (sel == 3) {
            sduiCimPushView(SDUI_CIM_SAS_BACKUP);
        } else if (sel == 4) {
            sduiCimDirectExitToApps();
        }
        return;
    }

    // ---- Card 1: 1. Module Marriage & Divorce -------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_MARRIAGE) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel == 1) {
            saabDiagRequestImmoProbe();
            showToast("CHECKING CIM & ECM...");
        } else if (sel == 2) {
            if (sduiSecIsArmed(11U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestMarryEcmToCim();
                showToast("PAIRING ENGINE ECU...");
            } else {
                sduiSecArm(11U, "TAP AGAIN TO PAIR ECM");
            }
        } else if (sel == 3) {
            if (sduiSecIsArmed(12U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestMarryVirginCimFromEcm(s_sdui.secMaskDirty,
                                                     s_sdui.secEdit4A, s_sdui.secEdit4B, s_sdui.secEdit4C);
                showToast("PAIRING CIM & RESCUING KEYS...");
            } else {
                sduiSecArm(12U, "TAP AGAIN TO PAIR CIM");
            }
        } else if (sel == 4) {
            uint32_t autoMask = 0UL;
            const size_t tCnt = saabDiagVinSyncTargetCount();
            for (size_t i = 0U; i < tCnt; ++i) {
                if (c->sec.liveTargetOnline[i] != 0U && c->sec.liveTargetVinState[i] == 2U) {
                    autoMask |= (1UL << i);
                }
            }
            s_sdui.secVinSelMask = autoMask;
            sduiCimPushView(SDUI_CIM_VIN_SYNC, SCR_SAAB_DIAG_CFG3B_EDIT);
            if (!c->sec.masksValid && !c->status.busy) {
                saabDiagRequestReadMarriageMasks();
            }
        } else if (sel == 5) {
            sduiCimPushView(SDUI_CIM_BUS_MODS, SCR_SAAB_DIAG_CFG3B_EDIT);
            if (!c->sec.masksValid && !c->status.busy) {
                saabDiagRequestReadMarriageMasks();
            }
        } else if (sel == 6) {
            if (sduiSecIsArmed(14U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestCimSclPair(true);
                showToast("PAIRING FACTORY COLUMN LOCK...");
            } else {
                sduiSecArm(14U, "TAP AGAIN TO PAIR FACTORY SCL");
            }
        } else if (sel == 7) {
            if (sduiSecIsArmed(31U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestInCarCimRelease(s_sdui.secOptKeepScl);
                showToast("BACKING UP & RELEASING CIM...");
            } else {
                sduiSecArm(31U, "TAP AGAIN TO DIVORCE CIM");
            }
        } else if (sel == 8) {
            s_sdui.secOptKeepScl = !s_sdui.secOptKeepScl;
            markDirtyBody();
        } else if (sel == 9) {
            s_sdui.secShowTechHex = !s_sdui.secShowTechHex;
            markDirtyBody();
        }
        return;
    }

    // ---- Card 1A: Sync Chassis VIN Across Modules ---------------------------
    if (s_sdui.secWizMode == SDUI_CIM_VIN_SYNC) {
        const size_t tCnt = saabDiagVinSyncTargetCount();
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel == 1) {
            saabDiagRequestReadMarriageMasks();
            showToast("SCANNING ONLINE MODULES...");
        } else if (sel == 2) {
            if (sduiSecIsArmed(2U, nowMs)) {
                s_sdui.secArmAction = 0U;
                uint32_t mask = s_sdui.secVinSelMask;
                if (mask == 0UL) {
                    for (size_t i = 0U; i < tCnt; ++i) {
                        if (c->sec.liveTargetOnline[i] != 0U && c->sec.liveTargetVinState[i] == 2U) {
                            mask |= (1UL << i);
                        }
                    }
                }
                if (mask != 0UL) {
                    saabDiagRequestSyncSelectedVins(mask);
                    showToast("WRITING VIN TO MODULES...");
                } else {
                    showToast("CHECK AT LEAST 1 MODULE FIRST");
                }
            } else {
                sduiSecArm(2U, "TAP AGAIN TO WRITE VIN");
            }
        } else if (sel == 3) {
            if (s_sdui.secVinSelMask != 0UL) {
                s_sdui.secVinSelMask = 0UL;
            } else {
                uint32_t mm = 0UL, on = 0UL;
                for (size_t i = 0U; i < tCnt; ++i) {
                    if (c->sec.liveTargetOnline[i] != 0U) {
                        on |= (1UL << i);
                        if (c->sec.liveTargetVinState[i] != 1U) mm |= (1UL << i);
                    }
                }
                s_sdui.secVinSelMask = (mm != 0UL) ? mm : on;
            }
            s_sdui.secArmAction = 0U;
            markDirtyBody();
        } else if (sel >= 4 && static_cast<size_t>(sel - 4) < tCnt) {
            s_sdui.secVinSelMask ^= (1UL << static_cast<uint32_t>(sel - 4));
            s_sdui.secArmAction = 0U;
            markDirtyBody();
        }
        return;
    }

    // ---- Card 1B: Configured Bus Modules (Add / Remove) ---------------------
    if (s_sdui.secWizMode == SDUI_CIM_BUS_MODS) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel == 1) {
            s_sdui.secMaskDirty = false;
            saabDiagRequestReadMarriageMasks();
            showToast("READING EQUIPPED MODULES...");
        } else if (sel == 2) {
            if (sduiSecIsArmed(1U, nowMs)) {
                s_sdui.secArmAction = 0U;
                const uint8_t a  = s_sdui.secMaskDirty ? s_sdui.secEdit4A : c->sec.edit4A;
                const uint8_t b  = s_sdui.secMaskDirty ? s_sdui.secEdit4B : c->sec.edit4B;
                const uint8_t cc = s_sdui.secMaskDirty ? s_sdui.secEdit4C : c->sec.edit4C;
                saabDiagRequestWriteMarriageMasks(a, b, cc);
                s_sdui.secMaskDirty = false;
                showToast("SAVING MODULE LIST TO CIM...");
            } else {
                sduiSecArm(1U, "TAP AGAIN TO SAVE TO CIM");
            }
        } else if (sel >= 3 && sel < 27) {
            if (!s_sdui.secMaskDirty) {
                s_sdui.secEdit4A    = c->sec.edit4A;
                s_sdui.secEdit4B    = c->sec.edit4B;
                s_sdui.secEdit4C    = c->sec.edit4C;
                s_sdui.secMaskDirty = true;
            }
            const uint8_t idx     = static_cast<uint8_t>(sel - 3);
            const uint8_t didOff  = idx / 8U;
            const uint8_t bitMask = static_cast<uint8_t>(1U << (idx & 7U));
            if (didOff == 0U) s_sdui.secEdit4A ^= bitMask;
            else if (didOff == 1U) s_sdui.secEdit4B ^= bitMask;
            else s_sdui.secEdit4C ^= bitMask;
            s_sdui.secArmAction = 0U;
            markDirtyBody();
        }
        return;
    }

    // ---- Card 2: 2. Keys & Remotes ------------------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_KEYS) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel == 1) {
            saabDiagRequestReadKeysAndRemotes();
            showToast("READING KEYS & REMOTES...");
        } else if (sel == 2) {
            if (!s_sdui.secPinDirty) {
                memcpy(s_sdui.secPinBytes, c->sec.pinBytes, 4U);
                s_sdui.secPinDirty = true;
            }
            sduiCimPushView(SDUI_CIM_PIN_EDIT, SCR_SAAB_DIAG_CFG3B_EDIT);
        } else if (sel == 3) {
            saabDiagRequestKeyWizStart(c->sec.pinFromSas || s_sdui.secPinDirty,
                                       s_sdui.secPinDirty ? s_sdui.secPinBytes : c->sec.pinBytes);
            showToast("STARTING KEY WIZARD...");
        } else if (sel == 4) {
            saabDiagRequestKeyWizProgramCurrent();
            showToast("PROGRAMMING INSERTED KEY...");
        } else if (sel == 5) {
            saabDiagRequestKeyWizNextKey();
            showToast("ADVANCING TO NEXT SLOT...");
        } else if (sel == 6) {
            saabDiagRequestKeyWizFinish();
            showToast("FINISHING & SYNCING T8...");
        } else if (sel == 7) {
            saabDiagRequestSyncKeysToT8();
            showToast("SYNCING KEYS TO T8 ECM...");
        } else if (sel == 8) {
            if (sduiSecIsArmed(20U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestEraseCimKeys();
                showToast("ERASING ALL KEY SLOTS...");
            } else {
                sduiSecArm(20U, "TAP AGAIN TO ERASE KEYS!");
            }
        } else if (sel == 14) {
            s_sdui.secShowTechHex = !s_sdui.secShowTechHex;
            markDirtyBody();
        }
        return;
    }

    // ---- Card 2A: Check / Enter Security PIN --------------------------------
    if (s_sdui.secWizMode == SDUI_CIM_PIN_EDIT) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel >= 1 && sel <= 4) {
            const int bIdx = sel - 1;
            const int step = (tapX >= 0 && tapX < (ICM_LCD_WIDTH / 2)) ? -1 : +1;
            s_sdui.secPinBytes[bIdx] = static_cast<uint8_t>(static_cast<int>(s_sdui.secPinBytes[bIdx]) + step);
            s_sdui.secPinDirty = true;
            s_sdui.secArmAction = 0U;
            markDirtyBody();
        } else if (sel == 5) {
            saabDiagRequestAuthCimPin(s_sdui.secPinBytes);
            showToast("VERIFYING PIN WITH CIM...");
        } else if (sel == 6) {
            char usbErr[48] = {0};
            if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
                showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C");
            } else if (sduiSecIsArmed(25U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestCimAppletWritePin(s_sdui.secPinBytes);
                showToast("WRITING PIN TO 93LC66A...");
            } else {
                sduiSecArm(25U, "TAP AGAIN TO WRITE 93LC66A PIN");
            }
        }
        return;
    }

    // ---- Card 3: Option 3 — 4-Step In-PSRAM Guided Firmware Wizard ----------
    if (s_sdui.secWizMode == SDUI_CIM_SCL_BUILDER) {
        const SaabDiagCimFwWizardView& fw = c->sec.fwWiz;
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
            return;
        }
        if (sel == 5) {
            s_sdui.secShowTechHex = !s_sdui.secShowTechHex;
            sduiEnsureRowVisible(scr);
            markDirtyYRange(UI_CONTENT_TOP, ICM_LCD_HEIGHT);
            return;
        }
        if (fw.running || c->status.busy) {
            showToast("WAIT FOR ACTIVE STEP...");
            return;
        }
        char usbErr[48] = {0};
        if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
            showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C", 2400UL);
            return;
        }

        if (sel == 1) {
            saabDiagRequestCimFwWizStep1Connect();
            showToast("STEP 1: CONNECTING TO CIM...");
        } else if (sel == 2) {
            if (!fw.compatOk) {
                showToast("RUN STEP 1 CONNECT FIRST");
            } else {
                saabDiagRequestCimFwWizStep2Download();
                showToast("STEP 2: DOWNLOADING TO PSRAM...");
            }
        } else if (sel == 3) {
            if (!fw.bankCrcsOk || (fw.stage != SD_CIM_FW_STEP3_PATCH && fw.stage != SD_CIM_FW_STEP4_FLASH)) {
                showToast("RUN STEP 2 DOWNLOAD FIRST");
            } else {
                const bool applyMod = (fw.detectedState != static_cast<uint8_t>(CIM_FW_STATE_MODIFIED));
                saabDiagRequestCimFwWizStep3Patch(applyMod);
                showToast(applyMod ? "APPLYING MOD IN PSRAM..." : "RESTORING STOCK IN PSRAM...");
            }
        } else if (sel == 4) {
            if (fw.stage != SD_CIM_FW_STEP4_FLASH) {
                showToast("COMPLETE STEP 3 IN PSRAM FIRST");
            } else {
                saabDiagRequestCimFwWizStep4Flash();
                showToast("STEP 4: FLASHING CIM MODULE...");
            }
        }
        markDirtyYRange(UI_CONTENT_TOP, ICM_LCD_HEIGHT);
        return;
    }

    // ---- Card 4: 4. Steering Zero & Live NVM (Zero SD Card Files) -----------
    if (s_sdui.secWizMode == SDUI_CIM_SAS_BACKUP) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        } else if (sel == 1) {
            if (sduiSecIsArmed(15U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestCimSasZeroCal();
                showToast("CALIBRATING 0 DEG STEERING...");
            } else {
                sduiSecArm(15U, "WHEELS STRAIGHT -> TAP AGAIN");
            }
        } else if (sel == 2) {
            char usbErr[48] = {0};
            if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
                showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C");
            } else {
                saabDiagRequestCimAppletReadNvm();
                showToast("READING LIVE 93LC66A TO PSRAM...");
            }
        } else if (sel == 3) {
            if (!c->sec.eepLoaded && !c->status.busy) {
                char usbErr[48] = {0};
                if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
                    showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C");
                    return;
                }
                saabDiagRequestCimAppletReadNvm();
                showToast("READING LIVE 93LC66A...");
            }
            sduiCimPushView(SDUI_CIM_EEP_INSPECT, SCR_SAAB_DIAG_CFG3B_EDIT);
        } else if (sel == 4) {
            char usbErr[48] = {0};
            if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
                showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C");
            } else if (sduiSecIsArmed(16U, nowMs)) {
                s_sdui.secArmAction = 0U;
                saabDiagRequestCimAppletHealNvm();
                showToast("HEALING & SYNCING 16 SLOTS...");
            } else {
                sduiSecArm(16U, "TAP AGAIN TO HEAL 93LC66A CRCS");
            }
        } else if (sel == 5) {
            if (!c->sec.nvsSnapshotValid) {
                showToast("NO PRE-WRITE NVS SNAPSHOT YET");
            } else {
                char usbErr[48] = {0};
                if (!g_dongle.isFlashTransportReady(usbErr, sizeof(usbErr))) {
                    showToast(usbErr[0] ? usbErr : "CONNECT GUNKDONG USB-C");
                } else if (sduiSecIsArmed(17U, nowMs)) {
                    s_sdui.secArmAction = 0U;
                    saabDiagRequestCimAppletRollbackNvs();
                    showToast("RESTORING 544B NVS SNAPSHOT...");
                } else {
                    sduiSecArm(17U, "TAP AGAIN TO RESTORE NVS SNAPSHOT");
                }
            }
        }
        return;
    }

    // ---- Card 4A: Headerless 93LC66A Backup Inspector -----------------------
    if (s_sdui.secWizMode == SDUI_CIM_EEP_INSPECT) {
        if (sel == 0 || sel == (cnt - 1)) {
            sduiCimPopView();
        }
        return;
    }

}

void sduiSecActivateSelected(ScreenId scr, const VehicleStateSnapshot& st) {
    sduiSecActivateRowWithTapX(scr, st, -1);
}

bool sduiSecHandleTap(ScreenId scr, int16_t x, int16_t y, const VehicleStateSnapshot& st) {
    if (y < UI_CONTENT_TOP) return true; // Strict 15 px top hardware bezel guard
    SaabDiagUiCache* c = sduiEnsureCache();
    if (!c) return false;
    const bool headerless = isHeaderlessShellScreen(scr);


    const int listTop = sduiSecListTop(scr);
    const int listBot = headerless ? (ICM_LCD_HEIGHT - 2) : (UI_BODY_BOT - 2);
    if (y < listTop || y >= listBot) return true;
    const int cnt = sduiSecItemCount(scr, c);
    if (cnt <= 0) return true;
    const int rowH = sduiSecRowHeight(scr);
    const float relY = static_cast<float>(y - listTop) + curFrame().scrollPx;
    if (relY < 0.0f) return true;
    const int hit = static_cast<int>(relY / static_cast<float>(rowH));
    if (hit < 0 || hit >= cnt) return true;

    curFrame().selectedIdx = hit;
    sduiEnsureRowVisible(scr);
    sduiSecActivateRowWithTapX(scr, st, x);
    if (headerless) {
        markDirtyYRange(UI_CONTENT_TOP, ICM_LCD_HEIGHT);
    } else {
        markDirtyBody();
        markDirtyFooter();
    }
    return true;
}
