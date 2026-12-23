/*
 * GunkDiag(TM) - Handheld OBD-II Configuration (paired with GunkDong USB-C)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure OBD-II diagnostic client configuration:
 *  - Full 480x320 handheld viewport (TOP_CROP_PIXELS = 0)
 *  - Signature 52px bottom < / status capsule / > navigation dock (BOTTOM_NAV_BTN_H = 48)
 *  - Zero SID / SID-HPD / Virtual O-Bus / ICM2 head-unit bus spoofing
 *  - Zero proprietary GM/Saab ROMs or immobilizer cipher tables
 */
#pragma once
#ifndef SAAB_ICM2_USER_CONFIG_H
#define SAAB_ICM2_USER_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include "build_profile.h"

#define USER_VEHICLE_VIN             "YS3FD49Y261121378"
#define UI_USE_FAHRENHEIT            1
#define UI_USE_IMPERIAL_MPG          1

// Handheld diagnostic client: strictly passive unless polling telemetry or running an active tool
#define DEFAULT_DEBUG_BUS_MODE       1
#define DEFAULT_BUS_TX_FLAGS         0x00U
#define ICM2_DEFAULT_MARRIED         0
#define ICM2_AUTO_MARRY_ON_FIRST_040 0
#define ICM2_MARRIAGE_SECRET         0x0000U
#define ICM2_MARRIAGE_RESPONSE       0x0000U

// All permanent in-dash head-unit / SID-HPD / O-Bus / immo responders permanently disabled
#define ENABLE_VIRTUAL_OBUS          0
#define VIRTUAL_OBUS_NODE_MASK       0x0000U
#define ENABLE_PBUS_IMMO_RESPONDER   0
#define ENABLE_SID_HPD               0
#define ENABLE_DS1339_RTC            0
#define ENABLE_CHIME_SPEAKER         0
#define PUSH_START_PBUS_CRANK_ENABLE 0

// Full 480x320 handheld display & 52px bottom < / status capsule / > dock
#define LCD_PANEL_DRIVER             1
#define ICM_LCD_NATIVE_W             320
#define ICM_LCD_NATIVE_H             480
#define ICM_LCD_ROTATION             3
#define ICM_LCD_WIDTH                480
#define ICM_LCD_HEIGHT               320
#define LCD_INVERT_COLORS            1
#define LCD_RGB_ORDER                0
#define LCD_SPI_WRITE_FREQ           80000000UL

#define TOP_CROP_PIXELS              0
#ifndef BOTTOM_NAV_BTN_W
#define BOTTOM_NAV_BTN_W             76
#endif
#ifndef BOTTOM_NAV_BTN_H
#define BOTTOM_NAV_BTN_H             48
#endif

// Physical buttons disabled on handhelds (all navigation via capacitive touch + bottom dock)
#ifdef __cplusplus
constexpr int PIN_BTN_LEFT  = -1;
constexpr int PIN_BTN_RIGHT = -1;
#else
#define PIN_BTN_LEFT   (-1)
#define PIN_BTN_RIGHT  (-1)
#endif

// Legacy bridge constants retained for compile-time struct/API compatibility
#define UART_BRIDGE_BAUD             1000000UL
#define ICM_UART_BAUD                UART_BRIDGE_BAUD
#define SID_HPD_BRT_GREEN_MAX        0x79U
#define SID_HPD_BRT_ORANGE_MAX       0x79U
#define SID_DEFAULT_PAGE             0U
#define SID_SPEED_WARN_MPH_DEF       75U
#define SID_SPEED_WARN_ENABLED_DEF   0
#define SAAB_93_TANK_LITERS          58.0f
#define SAAB_93_TANK_GAL             (SAAB_93_TANK_LITERS / 3.785411784f)

// Alert thresholds & handheld display defaults
#define COOLANT_WARN_F               240
#define COOLANT_CLEAR_F              238
#define IAT_WARN_F                   165
#define IAT_CLEAR_F                  155
#define BOOST_PULL_START_PSI         1.5f
#define BOOST_PULL_END_PSI           0.5f
#define BOOST_PULL_HOLD_MS           1500UL
#define ENABLE_AUTO_DIM_SYNC_DEF     0
#define ENABLE_OVERTEMP_GUARD_DEF    1
#define ENABLE_NIGHT_SCR_OFF_DEF     0
#define ENABLE_REV_SCR_OFF_DEF       0

#define ENABLE_COMFORT_BLINKERS      0
#define ENABLE_AUTO_COMFORT_FOGS     0
#define ENABLE_EXTRA_BLINK_MASTER    0
#define ENABLE_EXTRA_BLINK_FRONT_FOG 0
#define ENABLE_EXTRA_BLINK_REAR_FOG  0
#define ENABLE_EXTRA_BLINK_REAR_BRAKE 0
#define ENABLE_EXTRA_BLINK_REAR_REVERSE 0
#define ENABLE_CHMSL_3BLINK          0
#define ENABLE_PUSH_START            0

// Trionic 8 Card-7 Live Tuning RAM Polling (0x7E0/0x7E8 — runs ONLY when Card 7 is visible & idle)
#define T8_POLL_INTERVAL_MS          150UL
#define T8_POLL_REPLY_TIMEOUT_MS     90UL
#define T8_POLL_ERR_STREAK_THRESH    4U
#define T8_ADDR_IGNPROT_FIOFFSET     0x00000000UL
#define T8_SIZE_IGNPROT_FIOFFSET     2U
#define T8_SIGNED_IGNPROT_FIOFFSET   1
#define T8_SCALE_IGNPROT_FIOFFSET    0.1f
#define T8_ADDR_KNKDET_CNT           0x00000000UL
#define T8_SIZE_KNKDET_CNT           8U
#define T8_ELEM_BYTES_KNKDET_CNT     2U
#define T8_ADDR_MISSF_CNT            0x00000000UL
#define T8_SIZE_MISSF_CNT            8U
#define T8_ELEM_BYTES_MISSF_CNT      2U

// Internal DMA, Backlight, CAN & PSRAM Ring Constants
#define ICM_DMA_STRIP_ROWS           32
#define ICM_SPI_WRITE_HZ             LCD_SPI_WRITE_FREQ
#define ICM_SPI_READ_HZ              16000000UL
#define ICM_BL_PWM_HZ                25000UL
#define ICM_BL_PWM_CH                7
#define ICM_BL_NIGHT_MIN             28U
#define ICM_BL_RAMP_STEP             10U
#define ICM_SCREEN_WAKE_MS           15000U
#define ICM_TOUCH_WAKE_GRACE_MS      300UL
#define ICM_STANDBY_WAKE_MS          60000U
#define ICM_IDLE_SLEEP_MS            600000UL
#define PBUS_CAN_BPS                 500000UL
#define IBUS_CAN_BPS                 33333UL
#define PSRAM_PBUS_RING_BYTES        (2UL * 1024UL * 1024UL)
#define PSRAM_IBUS_RING_BYTES        (512UL * 1024UL)
#define SD_SYNC_INTERVAL_MS          500UL
#define SD_ROTATE_MAX_BYTES          (50UL * 1024UL * 1024UL)


#ifndef PUSH_START_RPM_CUTOFF
#define PUSH_START_RPM_CUTOFF        650U
#define PUSH_START_MAX_CRANK_MS      5000UL
#define PUSH_START_COOLDOWN_MS       3000UL
#define PUSH_START_CMD_PERIOD_MS     80UL
#define PUSH_START_CMD_TTL_MS        240UL
#endif

#ifdef __cplusplus
#include <Preferences.h>
static inline bool icmLoadGlobalTempUnitF(bool* outWasPresent = nullptr) {
    Preferences p;
    if (!p.begin("icm2_tunit", true)) {
        if (outWasPresent) *outWasPresent = false;
        return true;
    }
    const bool has = p.isKey("f");
    const bool val = p.getBool("f", true);
    p.end();
    if (outWasPresent) *outWasPresent = has;
    return val;
}

static inline void icmSaveGlobalTempUnitF(bool useFahrenheit) {
    Preferences p;
    if (p.begin("icm2_tunit", false)) {
        p.putBool("f", useFahrenheit);
        p.end();
    }
}
#endif

#endif // SAAB_ICM2_USER_CONFIG_H
