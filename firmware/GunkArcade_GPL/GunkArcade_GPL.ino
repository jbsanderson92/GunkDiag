/*
 * GunkArcade_GPL (ota_1) - Standalone GPL-2.0 Arcade Partition (DOOM + CubeBoy)
 * Targets: Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 & ESP32-S3 ES3C35P
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Completely independent executable image stored in partition ota_1 (0x650000).
 * Zero Saab diagnostic, flasher, TCM, CIM, WIS, Tech 2, or GunkDong USB Host code is linked in.
 * Communicates with ota_0 solely via NVS boot handoff ("gd_handoff") + MicroSD files.
 */
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

#include "build_profile.h"
#include "board_hal.h"
#include "shared_state.h"
#include "boot_handoff.h"
#include "games/game_boot.h"

namespace {
void switchBackToOta0AndRestart() {
    boardHalLatchBacklightLowForReboot();
    const esp_partition_t* ota0 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
    if (ota0 != nullptr) {
        (void)esp_ota_set_boot_partition(ota0);
    }
    delay(10);
    esp_restart();
    while (true) { delay(100); }
}
} // namespace

void setup() {
    // Mark ota_1 valid immediately so bootloader never rolls back mid-session
    esp_ota_mark_app_valid_cancel_rollback();

    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif

    initSharedState();
    boardHalInit();

    const uint8_t target = icmHandoffConsumeStandaloneTarget();
    if (target != ICM_BOOT_GAME_CUBEBOY && target != ICM_BOOT_GAME_DOOM) {
        // Cold power-up or unexpected reset while ota_1 was active -> return cleanly to ota_0 launcher
        switchBackToOta0AndRestart();
    }

    icmClockSeedEarlyBoot();
    if (target == ICM_BOOT_GAME_CUBEBOY) {
        gameCubeBoyRun();
    } else {
        gameDoomRun();
    }
    switchBackToOta0AndRestart();
}

void loop() {
    vTaskDelay(pdMS_TO_TICKS(1000));
}
