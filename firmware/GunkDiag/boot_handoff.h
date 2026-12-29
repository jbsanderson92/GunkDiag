/*
 * GunkDiag(TM) - Cross-Partition & Soft-Reboot Boot Handoff (RTC + NVS + Dual-OTA)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Persists IcmBootHandoff across both in-partition soft reboots (ota_0 -> ota_0)
 * and dual-OTA arcade switches (ota_0 <-> ota_1 GunkArcade_GPL). Any cold boot,
 * brownout, or watchdog reset recovers cleanly into GunkDiag (ota_0).
 */
#ifndef S3_MASTER_BOOT_HANDOFF_H
#define S3_MASTER_BOOT_HANDOFF_H

#include <Arduino.h>
#include <stdint.h>
#include "build_profile.h"

#define ICM_BOOT_HANDOFF_MAGIC     0x47444835UL // 'GDH5'
#define ICM_BOOT_HANDOFF_MAGIC_INV (~0x47444835UL)

enum IcmDoomCheatBits : uint8_t {
    ICM_DOOM_CHT_GOD     = (1U << 0),
    ICM_DOOM_CHT_IDKFA   = (1U << 1),
    ICM_DOOM_CHT_IDFA    = (1U << 2),
    ICM_DOOM_CHT_NOCLIP  = (1U << 3),
    ICM_DOOM_CHT_AUTOMAP = (1U << 4)
};

enum IcmLaraCheatBits : uint8_t {
    ICM_LARA_CHT_GOD      = (1U << 0),
    ICM_LARA_CHT_WEAPONS  = (1U << 1),
    ICM_LARA_CHT_SKIP_LVL = (1U << 2)
};

enum IcmBootTarget : uint8_t {
    ICM_BOOT_NORMAL        = 0,
    ICM_BOOT_FLASHER       = 1,
    ICM_BOOT_WIS           = 2,
    ICM_BOOT_GAME_CUBEBOY  = 3,
    ICM_BOOT_GAME_DOOM     = 4,
    ICM_BOOT_GAME_OPENLARA = 5,
    ICM_BOOT_SAAB_DIAG     = 6,
    ICM_BOOT_LED_ENABLE    = 7,
    ICM_BOOT_TCM_MOD       = 8,
    ICM_BOOT_MARRIAGE      = 9,
    ICM_BOOT_KEYS          = 10,
    ICM_BOOT_BENCH_REMAN    = 11,
    ICM_BOOT_USB_MSC        = 12,
    ICM_BOOT_WIFI_SD        = 13,
    ICM_BOOT_SEC_USB        = 14,
    ICM_BOOT_SETUP_EMU_USB   = 15,
    ICM_BOOT_SETUP_EMU_WIFI  = 16,
    ICM_BOOT_GAME_MICROTHEFT = 17,
    ICM_BOOT_TARGET_MAX      = 18
};
#define BOOT_MODE_SAAB_DIAG ICM_BOOT_SAAB_DIAG

struct IcmBootHandoff {
    uint32_t magic;
    uint32_t magicInv;
    uint32_t xorChecksum;
    uint32_t crc32;
    uint8_t  targetMode;
    uint8_t  returningFromStandalone;
    uint8_t  savedWasCarAwake;
    uint8_t  savedPowerMode;
    char     wisJumpModel[8];
    char     wisJumpYear[8];
    char     wisJumpDocId[24];
    int64_t  savedEpochSec;
    uint8_t  savedTimeValid;
    uint8_t  transitionStyle;
    uint8_t  lastPwmDuty;
    uint8_t  visualValid;
    uint32_t accentRgb;
    uint16_t returnMenuScreen;
    int16_t  returnMenuScroll;
    int16_t  returnMenuSel;
    uint8_t  returnMenuValid;
    uint8_t  returnGameId; // 0 = CubeBoy, 1 = Freedoom, 2 = OpenLara, 3 = Gunk City 3D, 0xFF = none
    char     gameRomName[64];
    uint8_t  doomCheatMask;
    uint8_t  laraCheatMask;
};

// Must be called as the VERY FIRST line of setup(): immediately zeroes & disarms
// RTC_NOINIT + NVS handoff state on ESP_RST_POWERON / PANIC / WDT / BROWNOUT (any != ESP_RST_SW).
void icmHandoffColdBootSanitize();
uint8_t icmHandoffConsumeStandaloneTarget();
bool icmHandoffConsumeReturn(bool& wasCarAwake, uint8_t& powerMode,
                             uint16_t* outMenuScreen = nullptr,
                             int16_t* outMenuScroll = nullptr,
                             int16_t* outMenuSel = nullptr,
                             bool* outMenuValid = nullptr);
void icmHandoffPrepareReturnMenu(uint16_t screen, int16_t scrollPx, int16_t selIdx);
void icmHandoffPrepareGameConfig(const char* romName, uint8_t doomCheats, uint8_t laraCheats,
                                 uint8_t activeGameId = 0xFFU);
void icmHandoffPreserveForTech2Boot();
const IcmBootHandoff& icmHandoffCurrent();
bool icmHandoffApplySavedTime();

void     icmHandoffPrepareVisual(uint8_t transitionStyle, uint8_t targetPwm, uint32_t accentRgb);
uint8_t  icmHandoffTransitionStyle();
uint8_t  icmHandoffTargetPwm(uint8_t fallback);
uint32_t icmHandoffAccentRgb(uint32_t fallback = 0x30FF60UL);
void     icmSilentBlackoutForReboot();

void icmLaunchStandalone(uint8_t target, const char* wisModel = nullptr,
                         const char* wisYear = nullptr, const char* wisDocId = nullptr);
void icmPrepareUart1ForAppRestart();
void icmExitStandaloneToIcm67();
void icmHandoffUpdateLivePower(bool wasCarAwake, uint8_t powerMode);
void icmExitToIcm67WithPower(bool wasCarAwake, uint8_t powerMode);

bool icmClockApplyRtc(uint16_t year, uint8_t month, uint8_t day,
                      uint8_t hour, uint8_t minute, uint8_t second, uint8_t rtcStat);
bool icmClockRtcSynced();
void icmClockSeedEarlyBoot();

#endif // S3_MASTER_BOOT_HANDOFF_H
