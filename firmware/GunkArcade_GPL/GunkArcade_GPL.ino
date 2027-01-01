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
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <strings.h>

#include "build_profile.h"
#include "board_hal.h"
#include "shared_state.h"
#include "boot_handoff.h"
#include "games/game_boot.h"

namespace {
volatile uint8_t s_arcadeBootTarget = 0U;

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

void taskArcadeSerialCli(void* param) {
    (void)param;
    char line[96];
    size_t idx = 0U;
    while (true) {
        while (Serial.available() > 0) {
            const char c = static_cast<char>(Serial.read());
            if (c == '\r' || c == '\n') {
                line[idx] = '\0';
                idx = 0U;
                char* s = line;
                while (*s == ' ' || *s == '\t') ++s;
                if (*s == '\0') continue;
                if (strcasecmp(s, "arcade_status") == 0) {
                    Serial.printf("[ARCADE_STATUS] target=%u uptime_ms=%lu freeInt=%lu freePsram=%lu\n",
                                  static_cast<unsigned>(s_arcadeBootTarget),
                                  static_cast<unsigned long>(millis()),
                                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
                } else if (strcasecmp(s, "exit_to_diag") == 0) {
                    Serial.println("[ARCADE_EXIT] Returning to ota_0 GunkDiag...");
                    Serial.flush();
                    delay(15);
                    icmExitStandaloneToIcm67();
                }
            } else if (idx + 1U < sizeof(line)) {
                line[idx++] = c;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(15));
    }
}
} // namespace

void setup() {
    // Cancel bootloader OTA rollback first so ota_1 is never marked ESP_OTA_IMG_ABORTED
    esp_ota_mark_app_valid_cancel_rollback();
    icmHandoffColdBootSanitize();

    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif

    initSharedState();
    boardHalInit();

    const uint8_t target = icmHandoffConsumeStandaloneTarget();
    s_arcadeBootTarget   = target;
    icmClockSeedEarlyBoot();

    if (target == ICM_BOOT_NORMAL) {
        switchBackToOta0AndRestart();
        return;
    }

    Serial.printf("[ARCADE_BOOT_OK] ver=" GUNKARCADE_FW_VERSION_STR " part=ota_1 target=%u rom=%s freeInt=%lu freePsram=%lu\n",
                  static_cast<unsigned>(target),
                  icmHandoffCurrent().gameRomName[0] ? icmHandoffCurrent().gameRomName : "(none)",
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    Serial.flush();
    xTaskCreatePinnedToCore(taskArcadeSerialCli, "Task_ArcCli", 4096, nullptr, 6, nullptr, 0);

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
