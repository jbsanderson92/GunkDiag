/*
 * GunkDiag(TM) v3.0.0 - Public DIY Build Profile Configuration
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Dual-OTA 16 MB Public Layout:
 *  - ota_0 (0x10000): GunkDiag DIY Saab diagnostic & Zero-DTC module suite (zero game code linked in!)
 *  - ota_1 (0x650000): GunkArcade_GPL standalone open-source arcade (Freedoom, OpenLara, CubeBoy, Gunk City 3D)
 */
#pragma once
#ifndef GUNKDIAG_BUILD_PROFILE_H_
#define GUNKDIAG_BUILD_PROFILE_H_

#define GUNKDIAG_FW_MAJOR       3
#define GUNKDIAG_FW_MINOR       0
#define GUNKDIAG_FW_PATCH       0
#define GUNKDIAG_FW_VERSION_STR "3.0.0"

#define GUNKDIAG_PRIVATE_REMAN 0
#define GUNKDIAG_DUAL_OTA_GPL  1
#define ICM_ENABLE_CUBEBOY     0
#define ICM_ENABLE_DOOM        0
#define ICM_ENABLE_OPENLARA    0
#define ICM_ENABLE_MICROTHEFT  0
#define ICM_LIST_OTA_ARCADE    1

#endif // GUNKDIAG_BUILD_PROFILE_H_
