/*
 * GunkDiag(TM) - Public Build Profile Configuration
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Dual-OTA 16 MB Public Layout:
 *  - ota_0 (0x10000): GunkDiag handheld diagnostic suite + BSD-2-Clause OpenLara
 *  - ota_1 (0x650000): GunkArcade_GPL standalone GPL-2.0 arcade (DOOM + CubeBoy)
 */
#pragma once
#ifndef GUNKDIAG_BUILD_PROFILE_H_
#define GUNKDIAG_BUILD_PROFILE_H_

#define ICM_ENABLE_SAS_GRANT   0
#define GUNKDIAG_DUAL_OTA_GPL  1

// In ota_0 (GunkDiag), OpenLara (BSD-2-Clause) runs in-partition;
// CubeBoy and DOOM entries remain visible in GAMES and launch ota_1 via OTA boot handoff.
#define ICM_ENABLE_CUBEBOY     0
#define ICM_ENABLE_DOOM        0
#define ICM_ENABLE_OPENLARA    1
#define ICM_LIST_OTA_ARCADE    1

#endif // GUNKDIAG_BUILD_PROFILE_H_
