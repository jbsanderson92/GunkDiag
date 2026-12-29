/*
 * GunkDiag(TM) - ICM67 SD Firmware Update & UART-C ROM Download Bootloader
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "fw_update_modes.h"

#include "board_hal.h"
#include "display_hw.h"
#include "icm2_ui.h"
#include "sd_compat.h"
#include "sd_logger.h"
#include "shared_state.h"
#include "usb_slcan_cli.h"
#include "user_config.h"
#include "audio_engine.h"

#include <Update.h>
#include <driver/gpio.h>
#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <soc/soc.h>

#if defined(CONFIG_IDF_TARGET_ESP32P4)
  #include <soc/lp_system_reg.h>
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  #include <soc/rtc_cntl_reg.h>
  #include <soc/usb_serial_jtag_reg.h>
#endif

#if defined(CONFIG_TINYUSB_ENABLED) && CONFIG_TINYUSB_ENABLED && defined(ARDUINO_USB_MODE) && (ARDUINO_USB_MODE == 0)
  #define GD_FW_TINYUSB_ACTIVE 1
  extern "C" bool tud_disconnect(void);
#else
  #define GD_FW_TINYUSB_ACTIVE 0
#endif

namespace {

constexpr size_t kStreamChunkBytes = 16384U; // 16 KB PSRAM streaming buffer

void assertFlashSafeAndQuiesce() {
    audioEngineShutdown();
    setFlashSafeOverride(true);
    setUsbPassthroughMode(PT_OFF);
    // Allow Task_UartRxTx to transmit an immediate heartbeat carrying ICM_HB_FLG_FLASH_SAFE
    vTaskDelay(pdMS_TO_TICKS(45));

    // Lock touch navigation & suspend background bus tasks
    const TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (g_taskHandleTouch && g_taskHandleTouch != self) vTaskSuspend(g_taskHandleTouch);
    if (g_taskHandleUsb   && g_taskHandleUsb   != self) vTaskSuspend(g_taskHandleUsb);
    if (g_taskHandleUart  && g_taskHandleUart  != self) vTaskSuspend(g_taskHandleUart);

    // Flush and close SD logger cleanly
    setSdLoggingMode(LOG_OFF);
    requestSdFlush();
    for (uint8_t i = 0U; i < 40U && getSdLoggingMode() != LOG_OFF; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelay(pdMS_TO_TICKS(120));
}

void drawUpdateCard(const UiThemePalette& p,
                    const char* title,
                    const char* l1,
                    const char* l2,
                    const char* l3,
                    uint32_t accent) {
    Spi2Guard guard(false);
    auto& g = g_displayHw.rawTft();
    g.fillScreen(0x000000UL);
    const int x = 14;
    const int y = TOP_CROP_PIXELS + 12;
    const int w = ICM_LCD_WIDTH - 28;
    const int h = ICM_LCD_HEIGHT - TOP_CROP_PIXELS - 24;

    g.fillRoundRect(x, y, w, h, 9, uiBlendRgb(0x10151BUL, p.panel, 108U));
    g.drawRoundRect(x, y, w, h, 9, accent);
    g.drawRoundRect(x + 1, y + 1, w - 2, h - 2, 8, uiBlendRgb(accent, 0x000000UL, 120U));

    g.setTextDatum(MC_DATUM);
    g.setFont(&fonts::DejaVu18);
    g.setTextColor(accent);
    g.drawString(title, ICM_LCD_WIDTH / 2, y + 34);
    g.drawFastHLine(x + 20, y + 56, w - 40, uiBlendRgb(accent, 0x000000UL, 96U));

    g.setFont(&fonts::DejaVu18);
    g.setTextColor(p.bright);
    if (l1 && l1[0]) g.drawString(l1, ICM_LCD_WIDTH / 2, y + 98);

    g.setFont(&fonts::DejaVu12);
    g.setTextColor(uiSubtleTextCol(p));
    if (l2 && l2[0]) g.drawString(l2, ICM_LCD_WIDTH / 2, y + 136);

    g.setFont(&fonts::Font2);
    g.setTextColor(uiSubtleTextCol(p));
    if (l3 && l3[0]) g.drawString(l3, ICM_LCD_WIDTH / 2, y + h - 22);
}

void drawUpdateProgress(const UiThemePalette& p, uint32_t done, uint32_t total) {
    Spi2Guard guard(false);
    auto& g = g_displayHw.rawTft();
    const int bx = 42;
    const int by = 206;
    const int bw = ICM_LCD_WIDTH - 84;
    const int bh = 24;
    const uint32_t pct = total ? ((static_cast<uint64_t>(done) * 100ULL) / total) : 0U;

    g.fillRoundRect(bx, by, bw, bh, 6, uiBlendRgb(0x0B0F13UL, p.panel, 64U));
    g.drawRoundRect(bx, by, bw, bh, 6, p.line);
    const int fw = static_cast<int>((static_cast<uint64_t>(bw - 4) * done) / (total ? total : 1U));
    if (fw > 0) {
        g.fillRoundRect(bx + 2, by + 2, fw, bh - 4, 4, p.primary);
    }

    char t[56];
    snprintf(t, sizeof(t), "%u%%   %.2f / %.2f MB",
             static_cast<unsigned>(pct),
             static_cast<double>(done) / 1048576.0,
             static_cast<double>(total) / 1048576.0);
    g.fillRect(bx, by + bh + 6, bw, 20, uiBlendRgb(0x10151BUL, p.panel, 108U));
    g.setFont(&fonts::Font2);
    g.setTextDatum(TC_DATUM);
    g.setTextColor(p.bright);
    g.drawString(t, ICM_LCD_WIDTH / 2, by + bh + 6);
}

void latchBacklightOnAcrossReset() {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    boardHalSetBacklight255(220U);
    pinMode(ws_p4_35::kPinLcdBl, OUTPUT);
    digitalWrite(ws_p4_35::kPinLcdBl, HIGH);
    gpio_hold_en(static_cast<gpio_num_t>(ws_p4_35::kPinLcdBl));
#elif defined(PIN_LCD_BL) && (PIN_LCD_BL >= 0)
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, HIGH);
    gpio_hold_en(static_cast<gpio_num_t>(PIN_LCD_BL));
#endif
}

bool probeFirmwareCandidate(char* resolvedPath, size_t pathCap,
                            uint32_t& sizeOut,
                            char* badgeOut, size_t badgeCap,
                            char* detailOut, size_t detailCap) {
    sizeOut = 0U;
    if (resolvedPath && pathCap) resolvedPath[0] = '\0';
    if (badgeOut && badgeCap)    snprintf(badgeOut, badgeCap, "NO FILE");
    if (detailOut && detailCap)  snprintf(detailOut, detailCap, "NO FILE");

    const esp_partition_t* part = esp_ota_get_next_update_partition(nullptr);
    if (!part) {
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "NO OTA PARTITION");
        return false;
    }
    if (!boardHalEnsureSd()) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "NO SD");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "NO MICROSD MOUNTED");
        return false;
    }

    static const char* const kCandidates[] = {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        "/FIRMWARE/gunkdiag_p4.bin",
        "/FIRMWARE/gunkdiag.bin"
#else
        "/FIRMWARE/gunkdiag_s3.bin",
        "/FIRMWARE/gunkdiag.bin",
        "/FIRMWARE/s3_master.bin"
#endif
    };

    esp_image_header_t hdr{};
    esp_app_desc_t     desc{};
    size_t             size = 0U;
    size_t             gotH = 0U;
    size_t             gotD = 0U;
    const char*        chosen = nullptr;

    {
        Spi2Guard guard(true);
        for (size_t i = 0U; i < (sizeof(kCandidates) / sizeof(kCandidates[0])); ++i) {
            if (!SD.exists(kCandidates[i])) continue;
            File f = SD.open(kCandidates[i], FILE_READ);
            if (!f) continue;
            chosen = kCandidates[i];
            size   = f.size();
            gotH   = f.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr));
            if (f.seek(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))) {
                gotD = f.read(reinterpret_cast<uint8_t*>(&desc), sizeof(desc));
            }
            f.close();
            break;
        }
    }

    if (!chosen) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "NO FILE");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "NO FILE (%s)", S3_FW_SD_IMAGE_PATH);
        return false;
    }

    if (gotH != sizeof(hdr) || hdr.magic != ESP_IMAGE_HEADER_MAGIC) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "BAD BIN");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "INVALID ESP MAGIC (NEED 0xE9)");
        return false;
    }

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    if (hdr.chip_id != ESP_CHIP_ID_ESP32P4) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "WRONG MCU");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "NOT AN ESP32-P4 FIRMWARE IMAGE");
        return false;
    }
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
    if (hdr.chip_id != ESP_CHIP_ID_ESP32S3) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "WRONG MCU");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "NOT AN ESP32-S3 FIRMWARE IMAGE");
        return false;
    }
#endif

    if (hdr.segment_count == 0U || hdr.segment_count > ESP_IMAGE_MAX_SEGMENTS) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "BAD SEG");
        if (detailOut && detailCap) snprintf(detailOut, detailCap, "INVALID IMAGE SEGMENT COUNT");
        return false;
    }

    if (size < 4096U || size > part->size) {
        if (badgeOut && badgeCap)   snprintf(badgeOut, badgeCap, "BAD SIZE");
        if (detailOut && detailCap) {
            snprintf(detailOut, detailCap, "BAD SIZE %u KB (MAX %u KB)",
                     static_cast<unsigned>(size / 1024U),
                     static_cast<unsigned>(part->size / 1024U));
        }
        return false;
    }

    sizeOut = static_cast<uint32_t>(size);
    if (resolvedPath && pathCap) {
        strncpy(resolvedPath, chosen, pathCap - 1U);
        resolvedPath[pathCap - 1U] = '\0';
    }
    const double mb = static_cast<double>(size) / 1048576.0;
    if (badgeOut && badgeCap) {
        snprintf(badgeOut, badgeCap, "READY (%.1f MB)", mb);
    }
    if (detailOut && detailCap) {
        const char* base = strrchr(chosen, '/');
        base = base ? (base + 1) : chosen;
        if (gotD == sizeof(desc) && desc.magic_word == ESP_APP_DESC_MAGIC_WORD) {
            desc.version[sizeof(desc.version) - 1U] = '\0';
            snprintf(detailOut, detailCap, "%s (%.2f MB) %.14s", base, mb, desc.version);
        } else {
            snprintf(detailOut, detailCap, "READY (%.1f MB) - %s", mb, base);
        }
    }
    return true;
}

} // namespace

bool gdFwSdBadgeCheck(char* badgeOut, size_t badgeCap, char* detailOut, size_t detailCap) {
    uint32_t sz = 0U;
    return probeFirmwareCandidate(nullptr, 0U, sz, badgeOut, badgeCap, detailOut, detailCap);
}

bool s3FwSdImageCheck(uint32_t& sizeOut, char* msg, size_t msgCap) {
    char badge[32] = "";
    return probeFirmwareCandidate(nullptr, 0U, sizeOut, badge, sizeof(badge), msg, msgCap);
}

void s3FwEnterUsbDownloadMode(const UiThemePalette& pal) {
    assertFlashSafeAndQuiesce();

    (void)sdLoggerPauseAndUnmountForUsb();
    {
        Spi2Guard guard(true);
        boardHalUnmountSd();
    }

    g_displayHw.cancelReveal();
    g_displayHw.setBacklight(220U);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
    drawUpdateCard(pal,
                   "UART-C DOWNLOAD MODE ACTIVE",
                   "UART-C DOWNLOAD MODE ACTIVE \xE2\x80\x94 READY FOR ESPTOOL / IDE",
                   "GunkDong remains safe on USB-OTG  |  Power-cycle to cancel",
                   "ESP32-P4 ROM Download Bootloader (LP_SYSTEM FORCE_DOWNLOAD_BOOT)",
                   0xF2A900UL);
#else
    drawUpdateCard(pal,
                   "USB FIRMWARE DOWNLOAD MODE",
                   "READY FOR ESPTOOL / IDE",
                   "Power-cycle device to cancel",
                   "ESP32-S3 ROM Download Bootloader",
                   0xF2A900UL);
#endif
    latchBacklightOnAcrossReset();
    delay(120); // Wait >=120 ms for full LCD SPI2 DMA flush

#if defined(CONFIG_IDF_TARGET_ESP32P4)
    REG_SET_BIT(LP_SYSTEM_REG_SYS_CTRL_REG, LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT);
    esp_restart();
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  #if GD_FW_TINYUSB_ACTIVE
    (void)tud_disconnect();
    delay(100);
  #endif
    CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG,
                        RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL);
    CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PHY_SEL);

    SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PAD_PULL_OVERRIDE);
    CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_DP_PULLUP);
    delay(400);

    SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_DP_PULLUP);
    CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PAD_PULL_OVERRIDE);
    delay(50);

    REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    esp_restart();
#else
    ESP.restart();
#endif
}

void s3FwRunSdUpdate(const UiThemePalette& pal) {
    assertFlashSafeAndQuiesce();

    char     fwPath[64] = "";
    char     badge[32]  = "";
    char     detail[64] = "";
    uint32_t total      = 0U;
    bool     ok         = probeFirmwareCandidate(fwPath, sizeof(fwPath), total,
                                                 badge, sizeof(badge), detail, sizeof(detail));
    const char* fail    = ok ? nullptr : detail;

    g_displayHw.cancelReveal();
    g_displayHw.setBacklight(220U);
    drawUpdateCard(pal,
                   "SD FIRMWARE UPDATE",
                   "STREAMING OTA UPDATE FROM MICROSD",
                   fwPath[0] ? fwPath : S3_FW_SD_IMAGE_PATH,
                   "FLASH-SAFE ACTIVE - DO NOT POWER OFF",
                   pal.primary);

    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(kStreamChunkBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) buf = static_cast<uint8_t*>(heap_caps_malloc(kStreamChunkBytes, MALLOC_CAP_8BIT));
    if (ok && !buf) {
        ok   = false;
        fail = "16 KB PSRAM BUFFER OOM";
    }
    if (ok && !Update.begin(total, U_FLASH)) {
        ok   = false;
        fail = Update.errorString();
    }

    uint32_t done    = 0U;
    uint32_t lastPct = 101U;
    if (ok) {
        drawUpdateProgress(pal, 0U, total);
        File f;
        {
            Spi2Guard guard(true);
            f = SD.open(fwPath, FILE_READ);
        }
        if (!f) {
            ok   = false;
            fail = "SD IMAGE OPEN FAILED";
        }
        while (ok && done < total) {
            const size_t want = ((total - done) > kStreamChunkBytes) ? kStreamChunkBytes : (total - done);
            size_t n = 0U;
            {
                Spi2Guard guard(true);
                n = f.read(buf, want);
            }
            if (n == 0U) {
                ok   = false;
                fail = "SD STREAM READ ERROR";
                break;
            }
            if (Update.write(buf, n) != n) {
                ok   = false;
                fail = Update.errorString();
                break;
            }
            done += static_cast<uint32_t>(n);
            const uint32_t pct = static_cast<uint32_t>((static_cast<uint64_t>(done) * 100ULL) / total);
            if (pct != lastPct) {
                lastPct = pct;
                drawUpdateProgress(pal, done, total);
            }
        }
        if (f) {
            Spi2Guard guard(true);
            f.close();
        }
    }

    if (ok && !Update.end(true)) {
        ok   = false;
        fail = Update.errorString();
    } else if (!ok && Update.isRunning()) {
        Update.abort();
    }

    if (buf) {
        heap_caps_free(buf);
    }

    (void)sdLoggerPauseAndUnmountForUsb();
    {
        Spi2Guard guard(true);
        boardHalUnmountSd();
    }

    if (ok) {
        drawUpdateCard(pal,
                       "SD FIRMWARE UPDATE",
                       "FIRMWARE VERIFIED & INSTALLED (100%)",
                       "Rebooting into updated firmware...",
                       "Update.end(true) OK",
                       0x2FB36AUL);
        delay(1100);
    } else {
        drawUpdateCard(pal,
                       "SD FIRMWARE UPDATE FAILED",
                       fail ? fail : "UNKNOWN OTA ERROR",
                       "Previous firmware kept intact - rebooting...",
                       "OTA Rollback Safe",
                       0xE04448UL);
        delay(3500);
    }
    ESP.restart();
}
