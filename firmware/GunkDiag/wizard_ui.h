/*
 * GunkDiag(TM) - Service Wizards Hub & Filtered Submenu Adapter (wizard_ui.h)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#ifndef GUNKDIAG_WIZARD_UI_FRAGMENT_H
#define GUNKDIAG_WIZARD_UI_FRAGMENT_H

#include <esp_system.h>
#include "wizards/wizard_engine.h"
#include "wizards/wizard_ui_host.h"

#ifdef RTC_NOINIT_ATTR
RTC_NOINIT_ATTR uint32_t s_wizRtcMagic;
RTC_NOINIT_ATTR uint32_t s_wizRtcMagicInv;
RTC_NOINIT_ATTR uint8_t  s_wizCurCat;
RTC_NOINIT_ATTR uint8_t  s_wizCurRecipe;
#else
uint32_t s_wizRtcMagic    = 0U;
uint32_t s_wizRtcMagicInv = 0U;
uint8_t  s_wizCurCat      = 0U;
uint8_t  s_wizCurRecipe   = 0U;
#endif

uint32_t s_wizLastLiveMs   = 0U;
uint32_t s_wizLastLiveHash = 0U;

inline void wizardUiEnsureInit() {
    const bool swOk = (esp_reset_reason() == ESP_RST_SW);
    if (!swOk ||
        s_wizRtcMagic != 0x57495A32UL ||
        s_wizRtcMagicInv != ~0x57495A32UL ||
        s_wizCurCat >= static_cast<uint8_t>(wizardHubCount()) ||
        s_wizCurRecipe >= static_cast<uint8_t>(WIZ_RCP_COUNT)) {
        s_wizRtcMagic    = 0x57495A32UL;
        s_wizRtcMagicInv = ~0x57495A32UL;
        s_wizCurCat      = 0U;
        s_wizCurRecipe   = 0U;
    }
}

inline void wizardUiResetHub() {
    wizardUiEnsureInit();
}

inline const char* wizardUiSubTitle() {
    wizardUiEnsureInit();
    return wizardGetHub(s_wizCurCat).headerTitle;
}

inline const char* wizardUiRunTitle() {
    static char s_hdrBuf[40];
    return wizardUiHostHeaderTitle(s_hdrBuf, sizeof(s_hdrBuf));
}

inline bool wizardUiShouldRefreshLive(uint32_t nowMs, const VehicleStateSnapshot& st) {
    if ((nowMs - s_wizLastLiveMs) < 150UL) return false;
    s_wizLastLiveMs = nowMs;
    uint32_t h = wizardComputeUiHash(st, nowMs);
    if (h != s_wizLastLiveHash) {
        s_wizLastLiveHash = h;
        return true;
    }
    return false;
}

#endif // GUNKDIAG_WIZARD_UI_FRAGMENT_H
