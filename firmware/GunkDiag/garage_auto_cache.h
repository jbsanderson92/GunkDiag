/*
 * GunkDiag(TM) v2.4 - Auto-Garage 1998-2011 Saab 9-3 & 9-5 VIN Cache (NVS + /GUNKYstuff/SAVES/GARAGE)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_GARAGE_AUTO_CACHE_H_
#define GUNKDIAG_GARAGE_AUTO_CACHE_H_

#include <stddef.h>
#include <stdint.h>
#include "wizards/wizard_engine.h"

struct HandheldGarageEntry {
    char           vin[18];
    uint16_t       modelYear;
    WizardPlatform platform;
    char           modelLabel[24];
    char           engineTrim[32];
};

// Saves/updates a detected 17-char Saab VIN in NVS ("gd_gar") and /GUNKYstuff/SAVES/GARAGE/<VIN>.json
bool handheldGarageRecordDetectedVin(const char* vin17, WizardPlatform plat, uint16_t modelYear);

// Loads the last-detected vehicle from NVS (or /GUNKYstuff/SAVES/GARAGE/) on boot so 1998-2011 9-3/9-5
// platform & model-year filtering works offline out of the box.
bool handheldGarageLoadLastVehicle(HandheldGarageEntry& outEntry);

#endif // GUNKDIAG_GARAGE_AUTO_CACHE_H_
