/*
 * GunkDiag(TM) - 480x320 Matte SCR_WIZARD_RUN Strip Renderer & Touch Host
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_WIZARDS_WIZARD_UI_HOST_H_
#define GUNKDIAG_WIZARDS_WIZARD_UI_HOST_H_

#include <Arduino.h>
#include "../build_profile.h"
#include "../handheld_disabled_stubs.h" // UsbSdUiDrawArgs
#include "../ui_theme.h"
#include "wizard_engine.h"

enum WizardHostNavResult : uint8_t {
    WIZ_HOST_STAY           = 0,
    WIZ_HOST_EXIT_TO_SUB    = 1,
    WIZ_HOST_OPEN_NVS_SETUP = 2,
    WIZ_HOST_JUMP_WIS       = 3
};

inline const char* wizardUiHostHeaderTitle(char* buf, size_t cap) {
    WizardSessionView v{};
    wizardCopyView(v);
    if (!v.open) {
        snprintf(buf, cap, "SERVICE WIZARD");
        return buf;
    }
    static const char* const kSNames[6] = {
        "PRE-FLIGHT", "READ & BAK", "TECH ACTION", "EXECUTE", "KEY CYCLE", "VERIFIED"
    };
    const uint8_t si = (static_cast<uint8_t>(v.step) < 6U) ? static_cast<uint8_t>(v.step) : 0U;
    snprintf(buf, cap, "STEP %u/%u \xC2\xB7 %s", static_cast<unsigned>(si + 1U),
             static_cast<unsigned>(v.totalSteps ? v.totalSteps : 6U), kSNames[si]);
    return buf;
}

inline void wizardUiHostHeaderBadge(char* txt, size_t cap, uint32_t& bg, uint32_t& bd, uint32_t& fg,
                                    const UiThemePalette& p) {
    WizardSessionView v{};
    wizardCopyView(v);
    if (v.workerBusy) {
        snprintf(txt, cap, "WORKING");
        bg = 0x2A1C06UL; bd = 0xF2A900UL; fg = 0xF2A900UL;
    } else if (v.step == WIZ_STEP_6_VERIFY && v.verifyDone) {
        snprintf(txt, cap, v.verifyOk ? "VERIFIED" : "CHECK");
        bg = v.verifyOk ? 0x0A2A16UL : 0x2A1C06UL;
        bd = v.verifyOk ? 0x30FF70UL : 0xF2A900UL;
        fg = bd;
    } else if (v.step == WIZ_STEP_1_PREFLIGHT) {
        snprintf(txt, cap, v.allGatesPass ? "GATES OK" : "WAIT");
        bg = v.allGatesPass ? 0x0A2A16UL : 0x2A1C06UL;
        bd = v.allGatesPass ? 0x30FF70UL : 0xF2A900UL;
        fg = bd;
    } else {
        const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);
        snprintf(txt, cap, "%s", r.ecuTag);
        bg = p.card; bd = p.line; fg = p.primary;
    }
}


inline void wizardUiHostDrawScreen(const UsbSdUiDrawArgs& args, const VehicleStateSnapshot& st, uint32_t nowMs) {
    (void)nowMs;
    if (!args.sp || !args.pal) return;
    UiStripSpriteAdapter c(*args.sp, args.stripY, args.stripH, 480);
    const UiThemePalette& p = *args.pal;


    WizardSessionView v{};
    wizardCopyView(v);
    if (!v.open) return;

    const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);
    const int topY = args.bodyTopY;

    // Shared status strip (y = 242..268)
    uiDrawIcmRecessedPanel(c, 8, 242, 464, 26, p, nullptr);
    c.setTextDatum(ML_DATUM);
    c.setTextColor(v.workerBusy ? 0xF2A900UL : p.bright);
    c.drawString(v.statusBanner, 16, 255, &fonts::Font2);

    // ---- SCREEN 1: Auto-VIN, MY Filtering & Live Pre-Flight Gate ----
    if (v.step == WIZ_STEP_1_PREFLIGHT) {
        uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 54, p,
                               v.busDetected ? "AUTO-DETECTED VEHICLE & MY" : "BENCH MANUAL PLATFORM & MY PICKER");
        if (v.busDetected) {
            char vLine[72];
            snprintf(vLine, sizeof(vLine), "VIN: %s  |  %s  MY%u",
                     v.vin, wizardPlatformLabel(v.platform), static_cast<unsigned>(v.modelYear));
            c.setTextDatum(ML_DATUM);
            c.setTextColor(0x30FF70UL);
            c.drawString(vLine, 18, topY + 36, &fonts::Font2);
        } else {
            char pTxt[24], yTxt[16];
            snprintf(pTxt, sizeof(pTxt), "%s", wizardPlatformLabel(v.platform));
            snprintf(yTxt, sizeof(yTxt), "MY %u", static_cast<unsigned>(v.modelYear));
            uiDrawIcmActionBtn(c, 16,  topY + 20, 152, 32, pTxt, nullptr, UI_ACT_STYLE_ACCENT, false, p, &fonts::Font2);
            uiDrawIcmActionBtn(c, 176, topY + 20, 34,  32, "-",  nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
            uiDrawIcmPillBadge(c, 214, topY + 20, 74,  32, yTxt, p.card, p.line, p.bright, &fonts::Font2);
            uiDrawIcmActionBtn(c, 292, topY + 20, 34,  32, "+",  nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
            uiDrawIcmActionBtn(c, 334, topY + 20, 130, 32,
                               v.benchSimOverride ? "BENCH SIM: ON" : "BENCH SIM: OFF", nullptr,
                               v.benchSimOverride ? UI_ACT_STYLE_SUCCESS : UI_ACT_STYLE_NEUTRAL,
                               v.benchSimOverride, p, &fonts::Font2);
        }

        // 2x3 Live Telemetry Interlock Pills
        struct GatePill { const char* lbl; char val[18]; bool ok; };
        GatePill gp[6]{};
        gp[0] = { "Ignition",   "", v.gateIgnOk };
        snprintf(gp[0].val, sizeof(gp[0].val), v.gateIgnOk ? "PASS" : "WAIT ON");

        gp[1] = { "Engine 0 RPM", "", v.gateRpmOk };
        snprintf(gp[1].val, sizeof(gp[1].val), v.gateRpmOk ? "PASS (0)" : "%u RPM!", static_cast<unsigned>(st.rpm));

        gp[2] = { "VBAT >=11.4V", "", v.gateVbatOk };
        if (st.batteryMv > 1000U) {
            snprintf(gp[2].val, sizeof(gp[2].val), "%s %.1fV", v.gateVbatOk ? "PASS" : "LOW", static_cast<double>(st.batteryMv) * 0.001);
        } else {
            snprintf(gp[2].val, sizeof(gp[2].val), v.gateVbatOk ? "PASS SIM" : "WAIT 12V");
        }

        gp[3] = { "PARK / 0 MPH", "", v.gateParkOk };
        snprintf(gp[3].val, sizeof(gp[3].val), v.gateParkOk ? "PASS" : "MOVING!");

        if ((r.gateMask & WIZ_REQ_ATF_65_95) != 0U) {
            gp[4] = { "ATF 65-95 C", "", v.gateAtfOk };
            if (st.atfC > -40) snprintf(gp[4].val, sizeof(gp[4].val), "%s %dC", v.gateAtfOk ? "PASS" : "WAIT", static_cast<int>(st.atfC));
            else               snprintf(gp[4].val, sizeof(gp[4].val), v.gateAtfOk ? "PASS SIM" : "WAIT ATF");
        } else {
            gp[4] = { "Procedure", "", true };
            snprintf(gp[4].val, sizeof(gp[4].val), "%s", r.badge);
        }

        gp[5] = { "Sec Vault", "", v.gateSecOk };
        snprintf(gp[5].val, sizeof(gp[5].val), v.gateSecOk ? "PASS" : "TAP SETUP");

        for (int i = 0; i < 6; ++i) {
            const int col = i % 2;
            const int row = i / 2;
            const int px  = 8 + col * 236;
            const int py  = topY + 64 + row * 46;
            const uint32_t bd = gp[i].ok ? 0x22DD66UL : 0xF2A900UL;
            const uint32_t bg = gp[i].ok ? 0x092416UL : 0x2A1C06UL;
            uiDrawIcmRecessedPanel(c, px, py, 228, 42, p, nullptr, uiBlendRgb(p.line, bd, 95U), 5);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.bright);
            c.drawString(gp[i].lbl, px + 10, py + 21, &fonts::Font2);
            uiDrawIcmPillBadge(c, px + 132, py + 9, 88, 24, gp[i].val, bg, bd, bd, &fonts::Font2);
        }

        uiDrawIcmActionBtn(c, 8, 274, 136, 40, "EXIT", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
        uiDrawIcmActionBtn(c, 154, 274, 318, 40, "NEXT: READ ECU >", nullptr,
                           (v.allGatesPass && !v.workerBusy) ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED,
                           false, p, args.font24);
        return;
    }

    // ---- SCREEN 2: Live ECU Read-Out & Automatic Rollback Backup ----
    if (v.step == WIZ_STEP_2_READ_BAK) {
        uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 132, p, "LIVE ECU READ-OUT & AUTOMATIC ROLLBACK BACKUP");
        char l1[72], l2[72];
        snprintf(l1, sizeof(l1), "ECU: %s  |  Part #: %s  |  SW: %s", r.ecuTag, v.ecuPartNum, v.ecuSwVer);
        snprintf(l2, sizeof(l2), "VIN: %s  |  State: %s", v.ecuVin, v.pairingState);
        c.setTextDatum(ML_DATUM);
        c.setTextColor(p.bright);  c.drawString(l1, 18, topY + 32, &fonts::Font2);
        c.setTextColor(p.primary); c.drawString(l2, 18, topY + 56, &fonts::Font2);
        c.setTextColor(p.bright);  c.drawString(v.beforeSummary[0] ? v.beforeSummary : "Reading live bus...", 18, topY + 80, &fonts::Font2);
        c.setTextColor(v.backupSaved ? 0x30FF70UL : 0xF2A900UL);
        c.drawString(v.backupSaved ? v.backupPath : "Rollback .bak: Insert MicroSD for 1-tap restore", 18, topY + 106, &fonts::Font2);

        if (r.optionCount > 0U) {
            uiDrawIcmRecessedPanel(c, 8, topY + 142, 464, 58, p, "TARGET CONFIGURATION / ACTION");
            if (r.optionCount > 1U) {
                uiDrawIcmActionBtn(c, 16,  topY + 158, 42, 34, "<", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
                uiDrawIcmActionBtn(c, 422, topY + 158, 42, 34, ">", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
            }
            const char* optTxt = r.options[v.selectedOption % r.optionCount];
            c.setTextDatum(MC_DATUM);
            c.setTextColor(0x30FF70UL);
            c.drawString(optTxt ? optTxt : r.title, 240, topY + 175, &fonts::Font2);
        }

        uiDrawIcmActionBtn(c, 8, 274, 106, 40, "< BACK", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
        if (v.backupSaved) {
            uiDrawIcmActionBtn(c, 122, 274, 146, 40, "UNDO / RESTORE", nullptr,
                               !v.workerBusy ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_DISABLED, false, p, &fonts::Font2);
        } else {
            uiDrawIcmActionBtn(c, 122, 274, 146, 40, "RE-READ", nullptr,
                               !v.workerBusy ? UI_ACT_STYLE_NEUTRAL : UI_ACT_STYLE_DISABLED, false, p, &fonts::Font2);
        }
        uiDrawIcmActionBtn(c, 276, 274, 196, 40, "NEXT >", nullptr,
                           (v.readDone && !v.workerBusy) ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED,
                           false, p, args.font24);
        return;
    }

    // ---- SCREEN 3: Interactive Physical Technician Prompts / Special Live Decks ----
    if (v.step == WIZ_STEP_3_PROMPT) {
        if (r.uiMode == WIZ_UI_SCAN_TRIAGE) {
            uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 146, p, "GUIDED FAULT TRIAGE (ACTIVE VS STORED)");
            if (v.dtcTotal == 0U) {
                c.setTextDatum(MC_DATUM);
                c.setTextColor(0x30FF70UL);
                c.drawString("0 FAULTS ACROSS ALL SCANNED MODULES", 240, topY + 74, args.font24);
            } else {
                const WizardDtcCard& d = v.dtcs[v.selectedDtcIdx % v.dtcTotal];
                char hdr[64];
                snprintf(hdr, sizeof(hdr), "[%u/%u]  %s  \xC2\xB7  %s",
                         static_cast<unsigned>(v.selectedDtcIdx + 1U),
                         static_cast<unsigned>(v.dtcTotal), d.ecuTag, d.code);
                c.setTextDatum(ML_DATUM);
                c.setTextColor(p.primary);
                c.drawString(hdr, 18, topY + 38, args.font24);
                uiDrawIcmPillBadge(c, 368, topY + 26, 92, 24,
                                   d.isActive ? "ACTIVE" : "STORED",
                                   d.isActive ? 0x3C0B0BUL : 0x2A1C06UL,
                                   d.isActive ? 0xE04448UL : 0xF2A900UL,
                                   d.isActive ? 0xFFFFFFUL : 0xF2A900UL, &fonts::Font2);
                c.setTextDatum(ML_DATUM);
                c.setTextColor(p.bright);
                c.drawString(d.desc, 18, topY + 76, &fonts::Font2);

                uiDrawIcmActionBtn(c, 18,  topY + 104, 74,  36, "< DTC", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, &fonts::Font2);
                uiDrawIcmActionBtn(c, 100, topY + 104, 74,  36, "DTC >", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, &fonts::Font2);
                uiDrawIcmActionBtn(c, 184, topY + 104, 134, 36, "OPEN WIS", nullptr, UI_ACT_STYLE_ACCENT, false, p, &fonts::Font2);
                uiDrawIcmActionBtn(c, 326, topY + 104, 136, 36, "CLEAR+SWEEP", nullptr, UI_ACT_STYLE_WARN, false, p, &fonts::Font2);
            }
            uiDrawIcmRecessedPanel(c, 8, topY + 156, 464, 44, p, nullptr);
            c.setTextDatum(MC_DATUM);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString(v.beforeSummary, 240, topY + 178, &fonts::Font2);
        } else if (r.uiMode == WIZ_UI_START_CHAIN6) {
            for (int i = 0; i < 6; ++i) {
                const int col = i % 2;
                const int row = i / 2;
                const int px  = 8 + col * 236;
                const int py  = topY + 4 + row * 50;
                const uint32_t bd = v.links[i].fault ? 0xE04448UL : (v.links[i].ok ? 0x22DD66UL : p.line);
                uiDrawIcmRecessedPanel(c, px, py, 228, 46, p, nullptr, bd, 5);
                c.setTextDatum(TL_DATUM);
                c.setTextColor(uiSubtleTextCol(p));
                c.drawString(v.links[i].label, px + 8, py + 6, &fonts::Font0);
                c.setTextColor(v.links[i].ok ? 0x30FF70UL : p.bright);
                c.drawString(v.links[i].value, px + 8, py + 23, &fonts::Font2);
            }
            char kBtn[40];
            snprintf(kBtn, sizeof(kBtn), "LEARN KEY #%u (%u DONE)",
                     static_cast<unsigned>(v.keySlotIndex), static_cast<unsigned>(v.keysLearnedCount));
            uiDrawIcmActionBtn(c, 8, topY + 158, 464, 42, kBtn, nullptr,
                               !v.workerBusy ? UI_ACT_STYLE_ACCENT : UI_ACT_STYLE_DISABLED, false, p, args.font24);
        } else if (r.uiMode == WIZ_UI_ACTUATOR_DECK) {
            // Split-Screen Live Feedback PIDs + [ PULSE / LOW / HIGH / OFF ]
            uiDrawIcmRecessedPanel(c, 8,   topY + 4, 228, 72, p, v.actFeedbackLabel1[0] ? v.actFeedbackLabel1 : "LIVE FEEDBACK 1");
            uiDrawIcmRecessedPanel(c, 244, topY + 4, 228, 72, p, v.actFeedbackLabel2[0] ? v.actFeedbackLabel2 : "LIVE FEEDBACK 2");
            c.setTextDatum(MC_DATUM);
            c.setTextColor(0x30FF70UL);
            c.drawString(v.actFeedbackVal1[0] ? v.actFeedbackVal1 : "--", 122, topY + 46, args.font24);
            c.setTextColor(p.bright);
            c.drawString(v.actFeedbackVal2[0] ? v.actFeedbackVal2 : "--", 358, topY + 46, args.font24);

            static const char* const kActLbl[4] = { "PULSE", "LOW", "HIGH", "OFF" };
            static const WizardActMode kModes[4] = { WIZ_ACT_PULSE, WIZ_ACT_LOW, WIZ_ACT_HIGH, WIZ_ACT_OFF };
            for (int b = 0; b < 4; ++b) {
                const int bx = 8 + b * 118;
                const bool active = (v.actMode == kModes[b]) && (kModes[b] != WIZ_ACT_OFF);
                const UiActionStyle stBtn = (b == 3) ? UI_ACT_STYLE_DANGER
                                          : (active ? UI_ACT_STYLE_SUCCESS : UI_ACT_STYLE_ACCENT);
                uiDrawIcmActionBtn(c, bx, topY + 88, 110, 56, kActLbl[b], nullptr, stBtn, active, p, args.font24);
            }
            c.setTextDatum(MC_DATUM);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString(r.physPrompt1, 240, topY + 174, &fonts::Font2);
        } else {
            uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 136, p, "TECHNICIAN ACTION REQUIRED");
            c.setTextDatum(ML_DATUM);
            c.setTextColor(p.primary);
            c.drawString(r.physPrompt1, 18, topY + 40, &fonts::Font2);
            c.setTextColor(p.bright);
            c.drawString(r.physPrompt2, 18, topY + 68, &fonts::Font2);
            c.setTextColor(0x30FF70UL);
            c.drawString(v.liveMonitorLine1, 18, topY + 98, &fonts::Font2);
            c.setTextColor(uiSubtleTextCol(p));
            c.drawString(v.liveMonitorLine2, 18, topY + 120, &fonts::Font2);

            if (r.uiMode == WIZ_UI_LED_LAMP_TEST) {
                uiDrawIcmActionBtn(c, 8, topY + 150, 464, 48,
                                   v.lampTestRunning ? "TESTING EXTERIOR LAMPS (3s)..." : "3s LIVE $AE LAMP TEST (0x380 WATCH)",
                                   nullptr, !v.workerBusy ? UI_ACT_STYLE_ACCENT : UI_ACT_STYLE_DISABLED,
                                   v.lampTestRunning, p, args.font24);
            }
        }

        uiDrawIcmActionBtn(c, 8, 274, 136, 40, "< BACK", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
        uiDrawIcmActionBtn(c, 154, 274, 318, 40, "EXECUTE TRANSACTION >", nullptr,
                           !v.workerBusy ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED, false, p, args.font24);
        return;
    }

    // ---- SCREEN 4: Protocol Transaction Progress ($10->$27->$28->$3B/$AE->$29) ----
    if (v.step == WIZ_STEP_4_TRANSACT) {
        uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 154, p, "PROTOCOL TRANSACTION (FLASH-SAFE ACTIVE)");
        for (int i = 0; i < 5; ++i) {
            const char* line = v.txSubLines[i][0] ? v.txSubLines[i] : "";
            const uint32_t col = (i < v.txSubStep || (v.txDone && v.txOk)) ? 0x30FF70UL
                               : (i == v.txSubStep) ? p.bright : uiSubtleTextCol(p);
            c.setTextDatum(ML_DATUM);
            c.setTextColor(col);
            c.drawString(line, 18, topY + 28 + i * 22, &fonts::Font2);
        }
        uiDrawIcmProgressBar(c, 18, topY + 136, 444, 14, v.txPct, false, 0U, p,
                             (v.txDone && !v.txOk) ? 0xE04448UL : 0U);

        if (v.lastNrc != 0U || (v.txDone && !v.txOk)) {
            c.setTextDatum(ML_DATUM);
            c.setTextColor(0xE04448UL);
            c.drawString(v.nrcDecoded[0] ? v.nrcDecoded : "Transaction Error - Check Bus & Retry", 14, topY + 170, &fonts::Font2);
            uiDrawIcmActionBtn(c, 8,   topY + 184, 224, 34, "RETRY", nullptr, UI_ACT_STYLE_ACCENT, false, p, &fonts::Font2);
            uiDrawIcmActionBtn(c, 248, topY + 184, 224, 34, "RESTORE BACKUP", nullptr,
                               v.backupSaved ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_DISABLED, false, p, &fonts::Font2);
        }

        uiDrawIcmActionBtn(c, 8, 274, 136, 40, "< BACK", nullptr,
                           !v.workerBusy ? UI_ACT_STYLE_NEUTRAL : UI_ACT_STYLE_DISABLED, false, p, args.font24);
        uiDrawIcmActionBtn(c, 154, 274, 318, 40, "NEXT >", nullptr,
                           (v.txDone && v.txOk && !v.workerBusy) ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED,
                           false, p, args.font24);
        return;
    }

    // ---- SCREEN 5: Live 0x060 Key-Cycle / NVRAM Latch Countdown ----
    if (v.step == WIZ_STEP_5_KEY_CYCLE) {
        uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 196, p, "0x060 IGNITION KEY-CYCLE & NVRAM LATCH");
        c.setTextDatum(MC_DATUM);
        if (!v.sawKeyOff) {
            c.setTextColor(0xF2A900UL);
            c.drawString("1. TURN IGNITION KEY TO OFF", 240, topY + 62, args.font24);
            c.setTextColor(p.bright);
            c.drawString("Waiting for 0x060 key-off signal (or tap START 15s)...", 240, topY + 102, &fonts::Font2);
        } else if (v.latchCountdownSec > 0U) {
            char cd[48];
            snprintf(cd, sizeof(cd), "LATCHING NVRAM: %u SEC", static_cast<unsigned>(v.latchCountdownSec));
            c.setTextColor(p.primary);
            c.drawString(cd, 240, topY + 62, args.font30);
            const uint8_t pct = static_cast<uint8_t>(((15U - v.latchCountdownSec) * 100U) / 15U);
            uiDrawIcmProgressBar(c, 36, topY + 112, 408, 20, pct, false, 0U, p);
        } else {
            c.setTextColor(0x30FF70UL);
            c.drawString("2. TURN IGNITION KEY BACK TO ON", 240, topY + 62, args.font24);
            c.setTextColor(p.bright);
            c.drawString(v.sawKeyBackOn ? "Key ON detected! Tap VERIFY >" : "Reconnect ECU power, then tap VERIFY >", 240, topY + 106, &fonts::Font2);
            uiDrawIcmProgressBar(c, 36, topY + 136, 408, 18, 100U, false, 0U, p, 0x30FF70UL);
        }

        uiDrawIcmActionBtn(c, 8, 274, 136, 40, "< BACK", nullptr, UI_ACT_STYLE_NEUTRAL, false, p, args.font24);
        uiDrawIcmActionBtn(c, 154, 274, 318, 40,
                           (!v.sawKeyOff) ? "START 15s TIMER" : "VERIFY READ-BACK >", nullptr,
                           (v.latchCountdownSec == 0U || !v.sawKeyOff) ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED,
                           false, p, args.font24);
        return;
    }

    // ---- SCREEN 6: Read-Back Verification, U21xx Cleanup & BEFORE -> AFTER Summary ----
    uiDrawIcmRecessedPanel(c, 8, topY + 4, 464, 196, p, "READ-BACK VERIFICATION & BEFORE -> AFTER SUMMARY",
                           v.verifyOk ? 0x22DD66UL : p.line);
    c.setTextDatum(ML_DATUM);
    c.setTextColor(v.verifyOk ? 0x30FF70UL : 0xF2A900UL);
    c.drawString(v.verifyOk ? "READ-BACK VERIFIED OK" : (v.workerBusy ? "VERIFYING READ-BACK..." : "CHECK SUMMARY"),
                 18, topY + 38, args.font24);

    char bStr[76], aStr[76], uStr[76];
    snprintf(bStr, sizeof(bStr), "BEFORE: %s", v.beforeSummary[0] ? v.beforeSummary : "--");
    snprintf(aStr, sizeof(aStr), "AFTER:  %s", v.afterSummary[0]  ? v.afterSummary  : "--");
    snprintf(uStr, sizeof(uStr), "Transient U21xx Cleanup: %u module(s) cleared",
             static_cast<unsigned>(v.u21ClearedCount));

    c.setTextColor(uiSubtleTextCol(p)); c.drawString(bStr, 18, topY + 78,  &fonts::Font2);
    c.setTextColor(0x30FF70UL);         c.drawString(aStr, 18, topY + 106, &fonts::Font2);
    c.setTextColor(p.bright);           c.drawString(uStr, 18, topY + 136, &fonts::Font2);
    if (v.backupSaved) {
        c.setTextColor(uiSubtleTextCol(p));
        c.drawString(v.backupPath, 18, topY + 166, &fonts::Font2);
    }

    if (v.backupSaved) {
        uiDrawIcmActionBtn(c, 8, 274, 168, 40, "UNDO / RESTORE", nullptr,
                           !v.workerBusy ? UI_ACT_STYLE_WARN : UI_ACT_STYLE_DISABLED, false, p, &fonts::Font2);
        uiDrawIcmActionBtn(c, 186, 274, 286, 40, "FINISH & EXIT", nullptr,
                           !v.workerBusy ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED, false, p, args.font24);
    } else {
        uiDrawIcmActionBtn(c, 8, 274, 464, 40, "FINISH & EXIT", nullptr,
                           !v.workerBusy ? UI_ACT_STYLE_PRIMARY : UI_ACT_STYLE_DISABLED, false, p, args.font24);
    }
}

inline WizardHostNavResult wizardUiHostHandleTap(int16_t x, int16_t y, int16_t bodyTopY,
                                                 const VehicleStateSnapshot& st) {

    WizardSessionView v{};
    wizardCopyView(v);
    if (!v.open || v.workerBusy) return WIZ_HOST_STAY;
    const WizardRecipeDef& r = wizardGetRecipe(v.recipeId);

    // Bottom Dock (y >= 272)
    if (y >= 272) {
        if (v.step == WIZ_STEP_1_PREFLIGHT) {
            if (x <= 148) return WIZ_HOST_EXIT_TO_SUB;
            wizardStepNext(st);
            return WIZ_HOST_STAY;
        }
        if (v.step == WIZ_STEP_2_READ_BAK) {
            if (x <= 116) wizardStepBack();
            else if (x <= 270) {
                if (v.backupSaved) wizardActionRestoreBackup();
                else               wizardActionRetry();
            } else {
                wizardStepNext(st);
            }
            return WIZ_HOST_STAY;
        }
        if (v.step == WIZ_STEP_6_VERIFY) {
            if (v.backupSaved && x <= 180) {
                wizardActionRestoreBackup();
                return WIZ_HOST_STAY;
            }
            return WIZ_HOST_EXIT_TO_SUB;
        }
        if (x <= 148) wizardStepBack();
        else          wizardStepNext(st);
        return WIZ_HOST_STAY;
    }

    // Step-specific body controls
    if (v.step == WIZ_STEP_1_PREFLIGHT) {
        if (!v.busDetected && y >= bodyTopY + 18 && y <= bodyTopY + 56) {
            if (x <= 170)      wizardCycleBenchPlatform(+1);
            else if (x <= 212) wizardStepBenchModelYear(-1);
            else if (x >= 290 && x <= 330) wizardStepBenchModelYear(+1);
            else if (x >= 332) wizardToggleBenchOverride();
            return WIZ_HOST_STAY;
        }
        // Tap on Sec Vault pill (bottom-right gate card) when not configured -> jump to Offline NVS Setup!
        if (!v.gateSecOk && x >= 244 && y >= bodyTopY + 154 && y <= bodyTopY + 204) {
            return WIZ_HOST_OPEN_NVS_SETUP;
        }
    } else if (v.step == WIZ_STEP_2_READ_BAK) {
        if (r.optionCount > 1U && y >= bodyTopY + 146 && y <= bodyTopY + 200) {
            wizardCycleOption((x < 240) ? -1 : +1);
        }
    } else if (v.step == WIZ_STEP_3_PROMPT) {
        if (r.uiMode == WIZ_UI_SCAN_TRIAGE && y >= bodyTopY + 100 && y <= bodyTopY + 146) {
            if (x < 96)       wizardScanSelectDtc(-1);
            else if (x < 180) wizardScanSelectDtc(+1);
            else if (x < 322) return WIZ_HOST_JUMP_WIS;
            else              wizardScanClearAndResweep();
        } else if (r.uiMode == WIZ_UI_START_CHAIN6 && y >= bodyTopY + 154 && y <= bodyTopY + 206) {
            wizardKeyLoopLearnCurrent();
        } else if (r.uiMode == WIZ_UI_LED_LAMP_TEST && y >= bodyTopY + 146 && y <= bodyTopY + 204) {
            wizardLedRun3sLampTest();
        } else if (r.uiMode == WIZ_UI_ACTUATOR_DECK && y >= bodyTopY + 84 && y <= bodyTopY + 150) {
            const int b = (x - 8) / 118;
            static const WizardActMode kModes[4] = { WIZ_ACT_PULSE, WIZ_ACT_LOW, WIZ_ACT_HIGH, WIZ_ACT_OFF };
            if (b >= 0 && b < 4) wizardActuatorCommand(kModes[b]);
        }
    } else if (v.step == WIZ_STEP_4_TRANSACT) {
        if ((v.lastNrc != 0U || (v.txDone && !v.txOk)) && y >= bodyTopY + 180 && y <= bodyTopY + 222) {
            if (x < 240) wizardActionRetry();
            else if (v.backupSaved) wizardActionRestoreBackup();
        }
    }

    return WIZ_HOST_STAY;
}

#endif // GUNKDIAG_WIZARDS_WIZARD_UI_HOST_H_
