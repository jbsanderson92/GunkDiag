/*
 * GunkDiag(TM) - Persistent Crash & Flash Flight Recorder (RTC_NOINIT + SPIFFS)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_FLASH_FLIGHT_RECORDER_H_
#define GUNKDIAG_FLASH_FLIGHT_RECORDER_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#pragma pack(push, 1)
struct FlashFlightBreadcrumb {
  uint32_t magic;           // 0x47464C52UL ("GFLR")
  uint8_t  resetReason;     // esp_reset_reason_t recorded on boot capture
  uint8_t  inProgress;      // 1 while a flash or diagnostic write job is running
  uint16_t jobId;           // monotonically incrementing session ID
  char     stepTag[24];     // e.g. "5/6_ERASE_0D0000"
  uint8_t  busId;           // 0 = P-Bus, 1 = I-Bus
  uint16_t txId;            // e.g. 0x0245
  uint8_t  lastSid;         // last request SID
  uint8_t  lastNrc;         // last 0x7F negative response code
  uint32_t progressOff;     // bytes flashed / staged so far
  uint16_t obdVbatMv;       // OBD +12V rail in mV
  uint16_t p4BatMv;         // handheld AXP2101 LiPo voltage in mV
  uint8_t  linkKind;        // 0 = disconnected, 1 = USB-C, 2 = BLE
  uint32_t minStackFreeB;   // uxTaskGetStackHighWaterMark bytes
  char     detail[48];      // human-readable step or failure detail
  uint32_t crc32;           // IEEE CRC-32 over preceding bytes
};
#pragma pack(pop)

// Call at the VERY TOP of setup() BEFORE icmHandoffColdBootSanitize() zeroes RTC_NOINIT.
void        flashFlightCaptureBootReset();

// Call after errorLogInit() and boardHalInit(): persists abnormal reset / interrupted job
// to /flash_flight.log on SPIFFS (32 KB cap), logs to errorLogRecord(), and surfaces status.
void        flashFlightProcessBootReport();

// Live job breadcrumb updates (safe from any FreeRTOS worker task).
void        flashFlightBeginJob(const char* stepTag, uint8_t busId, uint16_t txId, const char* detail = nullptr);
void        flashFlightStep(const char* stepTag, uint32_t progressOff = 0U, const char* detail = nullptr);
void        flashFlightNoteCan(uint8_t busId, uint16_t txId, uint8_t sid, uint8_t nrc = 0U);
void        flashFlightEndJob(bool ok, const char* detail = nullptr);

bool        flashFlightHasBootAlert();
const char* flashFlightBootStatusLine();
void        flashFlightNoteIntentionalReboot();
void        flashFlightClearBootAlert();

#endif // GUNKDIAG_FLASH_FLIGHT_RECORDER_H_
