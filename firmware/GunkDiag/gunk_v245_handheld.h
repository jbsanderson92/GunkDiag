/*
 * GunkDiag(TM) v2.4.5 - Zero-DTC Gunk Modules, Extra Factory Options (MAUTO Shifters) & SDM 0x250 Airbag
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#include "gunk_mod_option_block.h"

struct GunkV245MenuRowOut {
    char label[40];
    char value[28];
    bool isAction;
    bool isInfoOnly;
};

// Post-flash $20 + 1,500 ms bus settle (RPM == 0) transient U2105..U214F neighbor sweep
void gunkV245SweepPostFlashTransientUCodes(uint32_t settleMs = 1500U);

// State queries for icm2_ui.cpp
bool        gunkV245IsWorkerBusy();
const char* gunkV245StatusLine();

// Build MenuRow entries for the 3 v2.4.5 screens
int  gunkV245BuildModulesRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateModulesRow(int rowIdx);

int  gunkV245BuildExtraOptionsRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateExtraOptionsRow(int rowIdx);

int  gunkV245BuildSdmAirbagRows(GunkV245MenuRowOut* outRows, int maxRows);
void gunkV245ActivateSdmAirbagRow(int rowIdx);
