/*
 * GunkDiag(TM) v2.4 - Auto-Garage 1998-2011 Saab 9-3 & 9-5 VIN Cache (NVS + /GUNKYstuff/SAVES/GARAGE)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "garage_auto_cache.h"

#include "board_hal.h"
#include "sd_auto_organizer.h"
#include "sd_compat.h"
#include "shared_state.h"

#include <Preferences.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

namespace {

static constexpr const char* kGarageNvsNs = "gd_gar";
static constexpr const char* kGarageSdDir = "/GUNKYstuff/SAVES/GARAGE";

void classifySaabTrimFromVin(const char* vin17, WizardPlatform plat, uint16_t yr,
                             char* outModel, size_t modCap,
                             char* outTrim, size_t trimCap) {
    if (plat == WIZ_PLAT_9440) {
        snprintf(outModel, modCap, (yr >= 2007U) ? "9-3 Facelift" : "9-3 (9440)");
    } else if (plat == WIZ_PLAT_9600) {
        snprintf(outModel, modCap, (yr >= 2010U && toupper((unsigned char)vin17[3]) == 'G') ? "NG 9-5 (9650)" : "OG 9-5 (9600)");
    } else if (plat == WIZ_PLAT_9400) {
        snprintf(outModel, modCap, "OG 9-3 (9400)");
    } else {
        snprintf(outModel, modCap, "Saab 9000");
    }

    const char eng = static_cast<char>(toupper(static_cast<unsigned char>(vin17[7])));
    if (plat == WIZ_PLAT_9440) {
        if (eng == 'Y' || eng == 'R') snprintf(outTrim, trimCap, "B207R 2.0T (%s)", (yr >= 2007U) ? "MCP 1.1" : "MCP 1.0");
        else if (eng == 'N' || eng == 'F') snprintf(outTrim, trimCap, "B207E/L 2.0t (%s)", (yr >= 2007U) ? "MCP 1.1" : "MCP 1.0");
        else if (eng == 'U' || eng == 'P') snprintf(outTrim, trimCap, "B284 2.8T V6 Aero");
        else snprintf(outTrim, trimCap, "9440 Powertrain");
    } else if (plat == WIZ_PLAT_9600 || plat == WIZ_PLAT_9400) {
        if (eng == 'G' || eng == 'K') snprintf(outTrim, trimCap, "B235R 2.3T Aero (Trionic 7)");
        else if (eng == 'E' || eng == 'C') snprintf(outTrim, trimCap, "B235E/L 2.3t (Trionic 7)");
        else snprintf(outTrim, trimCap, "B205 2.0t (Trionic 7)");
    } else {
        snprintf(outTrim, trimCap, "Trionic 5 / Motronic");
    }
}

} // namespace

bool handheldGarageRecordDetectedVin(const char* vin17, WizardPlatform plat, uint16_t modelYear) {
    if (!vin17 || strlen(vin17) < 17U) return false;
    char cleanVin[18]{};
    for (size_t i = 0U; i < 17U; ++i) {
        const unsigned char c = static_cast<unsigned char>(vin17[i]);
        if (!isalnum(c)) return false;
        cleanVin[i] = static_cast<char>(toupper(c));
    }
    cleanVin[17] = '\0';

    char modelLbl[24]{}, trimLbl[32]{};
    classifySaabTrimFromVin(cleanVin, plat, modelYear, modelLbl, sizeof(modelLbl), trimLbl, sizeof(trimLbl));

    Preferences prefs;
    if (prefs.begin(kGarageNvsNs, false)) {
        char prevVin[18]{};
        prefs.getString("vin", prevVin, sizeof(prevVin));
        const uint16_t prevYr = prefs.getUShort("year", 0U);
        const uint8_t  prevPl = prefs.getUChar("plat", 0U);
        if (strcmp(prevVin, cleanVin) != 0 || prevYr != modelYear || prevPl != static_cast<uint8_t>(plat)) {
            prefs.putString("vin", cleanVin);
            prefs.putUShort("year", modelYear);
            prefs.putUChar("plat", static_cast<uint8_t>(plat));
            prefs.putString("model", modelLbl);
            prefs.putString("trim", trimLbl);
        }
        prefs.end();
    }

    if (boardHalSdMounted()) {
        (void)sdAutoEnsureGunkyDirs();
        Spi2Guard guard(true);
        if (!SD.exists(kGarageSdDir)) {
            SD.mkdir(kGarageSdDir);
        }
        char fp[96]{};
        snprintf(fp, sizeof(fp), "%s/%s.json", kGarageSdDir, cleanVin);
        if (!SD.exists(fp)) {
            File wf = SD.open(fp, FILE_WRITE);
            if (wf) {
                char jbuf[256]{};
                snprintf(jbuf, sizeof(jbuf),
                         "{\n  \"vin\": \"%s\",\n  \"model_year\": %u,\n  \"platform\": %u,\n  \"model\": \"%s\",\n  \"trim\": \"%s\"\n}\n",
                         cleanVin, static_cast<unsigned>(modelYear), static_cast<unsigned>(plat), modelLbl, trimLbl);
                wf.print(jbuf);
                wf.flush();
                wf.close();
            }
        }
    }
    return true;
}

bool handheldGarageLoadLastVehicle(HandheldGarageEntry& outEntry) {
    memset(&outEntry, 0, sizeof(outEntry));
    Preferences prefs;
    if (!prefs.begin(kGarageNvsNs, true)) return false;
    prefs.getString("vin", outEntry.vin, sizeof(outEntry.vin));
    outEntry.modelYear = prefs.getUShort("year", 0U);
    outEntry.platform  = static_cast<WizardPlatform>(prefs.getUChar("plat", 0U));
    prefs.getString("model", outEntry.modelLabel, sizeof(outEntry.modelLabel));
    prefs.getString("trim", outEntry.engineTrim, sizeof(outEntry.engineTrim));
    prefs.end();
    return (strlen(outEntry.vin) == 17U && outEntry.modelYear >= 1985U && outEntry.platform != WIZ_PLAT_UNKNOWN);
}
