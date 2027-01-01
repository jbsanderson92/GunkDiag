/*
 * GunkArcade_GPL (ota_1 @ 0x650000) - Standalone Open-Source Arcade Partition
 * Hosts: Freedoom, OpenLara (.PHD Engine), CubeBoy (8-Bit Handheld), and Gunk City 3D.
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Zero Saab diagnostic, flasher, TCM, CIM, WIS, or GunkDong code is linked into this image.
 */
#pragma once
#ifndef GUNKARCADE_GPL_BUILD_PROFILE_H_
#define GUNKARCADE_GPL_BUILD_PROFILE_H_

#define GUNKARCADE_FW_MAJOR        3
#define GUNKARCADE_FW_MINOR        0
#define GUNKARCADE_FW_PATCH        0
#define GUNKARCADE_FW_VERSION_STR  "3.0.0"

#define GUNKARCADE_STANDALONE  1
#define GUNKDIAG_DUAL_OTA_GPL  1
#define ICM_ENABLE_CUBEBOY     1
#define ICM_ENABLE_DOOM        1
#define ICM_ENABLE_OPENLARA    1
#define ICM_ENABLE_MICROTHEFT  1
#define ICM_LIST_OTA_ARCADE    0

#endif // GUNKARCADE_GPL_BUILD_PROFILE_H_
