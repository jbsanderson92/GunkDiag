/*
 * GunkArcade_GPL (ota_1 @ 0x650000) - Standalone Open-Source Arcade Partition
 * Targets: Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Completely independent executable image stored in partition ota_1 (0x650000).
 * Zero Saab diagnostic, flasher, TCM, CIM, WIS, Tech 2, or GunkDong USB Host code is linked in.
 * Communicates with ota_0 (GunkDiag @ 0x10000) solely via NVS boot handoff ("gd_handoff").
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
    icmHandoffColdBootSanitize();
    esp_ota_mark_app_valid_cancel_rollback();

    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif

    initSharedState();
    boardHalInit();

    const uint8_t target = icmHandoffConsumeStandaloneTarget();
    icmClockSeedEarlyBoot();

    switch (target) {
#if ICM_ENABLE_DOOM
        case ICM_BOOT_GAME_DOOM:
            gameDoomRun();
            break;
#endif
#if ICM_ENABLE_OPENLARA
        case ICM_BOOT_GAME_OPENLARA:
            gameOpenLaraRun();
            break;
#endif
#if ICM_ENABLE_CUBEBOY
        case ICM_BOOT_GAME_CUBEBOY:
            gameCubeBoyRun();
            break;
#endif
#if ICM_ENABLE_MICROTHEFT
        case ICM_BOOT_GAME_MICROTHEFT:
            gameMicroTheftRun();
            break;
#endif
        default:
            break;
    }
    switchBackToOta0AndRestart();
}

void loop() {
    vTaskDelay(pdMS_TO_TICKS(1000));
}
