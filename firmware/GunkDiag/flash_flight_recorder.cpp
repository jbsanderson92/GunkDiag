/*
 * GunkDiag(TM) - Persistent Crash & Flash Flight Recorder (RTC_NOINIT + SPIFFS)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "flash_flight_recorder.h"

#include "backup_store.h"
#include "error_log.h"
#include "gunk_v245_handheld.h"
#include "gunkdong_usb_host.h"

#include <SPIFFS.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <string.h>

extern "C" __attribute__((weak)) uint32_t gdHalGetPackedBatteryStatus() { return 0U; }

namespace {

static constexpr uint32_t    kFlightMagic    = 0x47464C52UL; // "GFLR"
static constexpr const char* kSpiffsLogPath  = "/flash_flight.log";
static constexpr size_t      kSpiffsLogCapB  = 32768U;       // 32 KB cap

RTC_NOINIT_ATTR FlashFlightBreadcrumb s_rtcCrumb;

portMUX_TYPE          s_flightMux       = portMUX_INITIALIZER_UNLOCKED;
bool                  s_capturedValid   = false;
esp_reset_reason_t    s_bootResetReason = ESP_RST_UNKNOWN;
FlashFlightBreadcrumb s_bootCrumb       = {};
bool                  s_hasBootAlert    = false;
char                  s_bootStatus[64]  = "";
uint16_t              s_jobCounter      = 0U;

uint32_t calcFlightCrc32(const FlashFlightBreadcrumb& b) {
  const uint8_t* p   = reinterpret_cast<const uint8_t*>(&b);
  const size_t   len = sizeof(FlashFlightBreadcrumb) - sizeof(uint32_t);
  uint32_t c = 0xFFFFFFFFUL;
  for (size_t i = 0U; i < len; ++i) {
    c ^= p[i];
    for (uint8_t k = 0U; k < 8U; ++k) {
      c = (c & 1UL) ? ((c >> 1U) ^ 0xEDB88320UL) : (c >> 1U);
    }
  }
  return ~c;
}

const char* shortResetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:    return "PWRON";
    case ESP_RST_EXT:        return "EXT";
    case ESP_RST_SW:         return "SW";
    case ESP_RST_PANIC:      return "PANIC";
    case ESP_RST_INT_WDT:    return "INT_WDT";
    case ESP_RST_TASK_WDT:   return "TASK_WDT";
    case ESP_RST_WDT:        return "WDT";
    case ESP_RST_DEEPSLEEP:  return "SLEEP";
    case ESP_RST_BROWNOUT:   return "BROWNOUT";
    case ESP_RST_SDIO:       return "SDIO";
    case ESP_RST_USB:        return "USB";
    case ESP_RST_JTAG:       return "JTAG";
    case ESP_RST_EFUSE:      return "EFUSE";
    case ESP_RST_PWR_GLITCH: return "GLITCH";
    case ESP_RST_CPU_LOCKUP: return "LOCKUP";
    default:                 return "RST";
  }
}

bool isAbnormalReset(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
    case ESP_RST_CPU_LOCKUP:
      return true;
    default:
      return false;
  }
}

void sampleLiveTelemetryUnlocked(FlashFlightBreadcrumb& b) {
  GunkDongLiveState ls = {};
  g_dongle.getLiveState(ls);
  b.obdVbatMv = ls.vbatMv;
  b.linkKind  = ls.usbAttached ? 1U : (ls.bleConnected ? 2U : 0U);
  const uint32_t pk = gdHalGetPackedBatteryStatus();
  b.p4BatMv = ((pk & 0x01UL) != 0UL) ? static_cast<uint16_t>((pk >> 16U) & 0xFFFFUL) : 0U;
  const uint32_t hwmBytes = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr)) * sizeof(StackType_t);
  if (b.minStackFreeB == 0U || (hwmBytes > 0U && hwmBytes < b.minStackFreeB)) {
    b.minStackFreeB = hwmBytes;
  }
}

void commitRtcCrumbLocked(FlashFlightBreadcrumb& b) {
  b.magic = kFlightMagic;
  b.crc32 = calcFlightCrc32(b);
  s_rtcCrumb = b;
}

void appendFlightSpiffsLog(const char* line) {
  if (!line || !line[0] || !backupStoreEnsureSpiffs()) return;
  const size_t lineLen = strlen(line);
  if (SPIFFS.exists(kSpiffsLogPath)) {
    File rf = SPIFFS.open(kSpiffsLogPath, FILE_READ);
    if (rf) {
      const size_t curSz = rf.size();
      if (curSz + lineLen > kSpiffsLogCapB) {
        const size_t keep = (kSpiffsLogCapB / 2U);
        uint8_t* tail = static_cast<uint8_t*>(heap_caps_malloc(keep, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!tail) tail = static_cast<uint8_t*>(heap_caps_malloc(keep, MALLOC_CAP_8BIT));
        size_t got = 0U;
        if (tail && curSz > keep) {
          rf.seek(curSz - keep);
          got = rf.read(tail, keep);
        }
        rf.close();
        SPIFFS.remove(kSpiffsLogPath);
        if (tail && got > 0U) {
          File wf = SPIFFS.open(kSpiffsLogPath, FILE_WRITE);
          if (wf) {
            wf.write(tail, got);
            wf.flush();
            wf.close();
          }
        }
        if (tail) heap_caps_free(tail);
      } else {
        rf.close();
      }
    }
  }
  File af = SPIFFS.open(kSpiffsLogPath, FILE_APPEND);
  if (!af) af = SPIFFS.open(kSpiffsLogPath, FILE_WRITE);
  if (af) {
    af.write(reinterpret_cast<const uint8_t*>(line), lineLen);
    af.flush();
    af.close();
  }
}

} // namespace

void flashFlightCaptureBootReset() {
  s_bootResetReason = esp_reset_reason();
  FlashFlightBreadcrumb snap = s_rtcCrumb;
  if (snap.magic == kFlightMagic && snap.crc32 == calcFlightCrc32(snap)) {
    snap.resetReason = static_cast<uint8_t>(s_bootResetReason);
    s_bootCrumb      = snap;
    s_capturedValid  = true;
    s_jobCounter     = snap.jobId;
  } else {
    memset(&s_bootCrumb, 0, sizeof(s_bootCrumb));
    s_bootCrumb.resetReason = static_cast<uint8_t>(s_bootResetReason);
    s_capturedValid         = false;
  }

  // Re-initialize live RTC breadcrumb cleanly for this boot
  FlashFlightBreadcrumb fresh = {};
  fresh.resetReason   = static_cast<uint8_t>(s_bootResetReason);
  fresh.inProgress    = 0U;
  fresh.jobId         = s_jobCounter;
  fresh.minStackFreeB = 0U;
  strncpy(fresh.stepTag, "IDLE", sizeof(fresh.stepTag) - 1U);
  commitRtcCrumbLocked(fresh);
}

void flashFlightProcessBootReport() {
  const bool abnormal = isAbnormalReset(s_bootResetReason);
  const bool appSw    = (s_bootResetReason == ESP_RST_SW) &&
                        s_capturedValid &&
                        (strcmp(s_bootCrumb.stepTag, "APP_SWITCH") == 0);
  const bool interrupted = !appSw && s_capturedValid && (s_bootCrumb.inProgress != 0U);
  if (!abnormal && !interrupted) {
    return;
  }

  const char* rName = shortResetName(s_bootResetReason);
  const char* sTag  = (s_capturedValid && s_bootCrumb.stepTag[0]) ? s_bootCrumb.stepTag : "BOOT";
  const uint8_t nrc = s_capturedValid ? s_bootCrumb.lastNrc : 0U;

  snprintf(s_bootStatus, sizeof(s_bootStatus),
           "LAST RESET (%s) AT %.18s NRC=0x%02X",
           rName, sTag, static_cast<unsigned>(nrc));
  s_hasBootAlert = true;
  gunkV245SetBootResetStatus(s_bootStatus);

  char detailLine[160] = {};
  snprintf(detailLine, sizeof(detailLine),
           "job=%u inProg=%u bus=%u tx=0x%03X sid=0x%02X nrc=0x%02X off=%lu vbat=%umV p4=%umV link=%u stk=%luB",
           static_cast<unsigned>(s_bootCrumb.jobId),
           static_cast<unsigned>(s_bootCrumb.inProgress),
           static_cast<unsigned>(s_bootCrumb.busId),
           static_cast<unsigned>(s_bootCrumb.txId),
           static_cast<unsigned>(s_bootCrumb.lastSid),
           static_cast<unsigned>(s_bootCrumb.lastNrc),
           static_cast<unsigned long>(s_bootCrumb.progressOff),
           static_cast<unsigned>(s_bootCrumb.obdVbatMv),
           static_cast<unsigned>(s_bootCrumb.p4BatMv),
           static_cast<unsigned>(s_bootCrumb.linkKind),
           static_cast<unsigned long>(s_bootCrumb.minStackFreeB));

  errorLogRecord(abnormal ? GD_EVT_ERROR : GD_EVT_WARN, "FLIGHT", s_bootStatus, detailLine);

  char fileEntry[256] = {};
  snprintf(fileEntry, sizeof(fileEntry), "[%lu] %s | %s | msg=%.47s\n",
           static_cast<unsigned long>(millis()),
           s_bootStatus,
           detailLine,
           s_capturedValid ? s_bootCrumb.detail : "");
  appendFlightSpiffsLog(fileEntry);
  Serial.printf("[FLIGHT] %s", fileEntry);
}

void flashFlightBeginJob(const char* stepTag, uint8_t busId, uint16_t txId, const char* detail) {
  FlashFlightBreadcrumb tmp = {};
  portENTER_CRITICAL(&s_flightMux);
  tmp = s_rtcCrumb;
  portEXIT_CRITICAL(&s_flightMux);

  tmp.inProgress    = 1U;
  tmp.jobId         = ++s_jobCounter;
  tmp.busId         = busId;
  tmp.txId          = txId;
  tmp.lastSid       = 0U;
  tmp.lastNrc       = 0U;
  tmp.progressOff   = 0U;
  tmp.minStackFreeB = 0U;
  memset(tmp.stepTag, 0, sizeof(tmp.stepTag));
  if (stepTag) strncpy(tmp.stepTag, stepTag, sizeof(tmp.stepTag) - 1U);
  memset(tmp.detail, 0, sizeof(tmp.detail));
  if (detail) strncpy(tmp.detail, detail, sizeof(tmp.detail) - 1U);
  sampleLiveTelemetryUnlocked(tmp);

  portENTER_CRITICAL(&s_flightMux);
  commitRtcCrumbLocked(tmp);
  portEXIT_CRITICAL(&s_flightMux);
}

void flashFlightStep(const char* stepTag, uint32_t progressOff, const char* detail) {
  FlashFlightBreadcrumb tmp = {};
  portENTER_CRITICAL(&s_flightMux);
  tmp = s_rtcCrumb;
  portEXIT_CRITICAL(&s_flightMux);

  if (stepTag && stepTag[0]) {
    memset(tmp.stepTag, 0, sizeof(tmp.stepTag));
    strncpy(tmp.stepTag, stepTag, sizeof(tmp.stepTag) - 1U);
  }
  tmp.progressOff = progressOff;
  if (detail) {
    memset(tmp.detail, 0, sizeof(tmp.detail));
    strncpy(tmp.detail, detail, sizeof(tmp.detail) - 1U);
  }
  sampleLiveTelemetryUnlocked(tmp);

  portENTER_CRITICAL(&s_flightMux);
  commitRtcCrumbLocked(tmp);
  portEXIT_CRITICAL(&s_flightMux);
}

void flashFlightNoteCan(uint8_t busId, uint16_t txId, uint8_t sid, uint8_t nrc) {
  FlashFlightBreadcrumb tmp = {};
  portENTER_CRITICAL(&s_flightMux);
  tmp = s_rtcCrumb;
  portEXIT_CRITICAL(&s_flightMux);

  tmp.busId   = busId;
  tmp.txId    = txId;
  tmp.lastSid = sid;
  if (nrc != 0U) tmp.lastNrc = nrc;
  sampleLiveTelemetryUnlocked(tmp);

  portENTER_CRITICAL(&s_flightMux);
  commitRtcCrumbLocked(tmp);
  portEXIT_CRITICAL(&s_flightMux);
}

void flashFlightEndJob(bool ok, const char* detail) {
  FlashFlightBreadcrumb tmp = {};
  portENTER_CRITICAL(&s_flightMux);
  tmp = s_rtcCrumb;
  portEXIT_CRITICAL(&s_flightMux);

  tmp.inProgress = 0U;
  if (ok) {
    memset(tmp.stepTag, 0, sizeof(tmp.stepTag));
    strncpy(tmp.stepTag, "DONE_OK", sizeof(tmp.stepTag) - 1U);
  }
  if (detail) {
    memset(tmp.detail, 0, sizeof(tmp.detail));
    strncpy(tmp.detail, detail, sizeof(tmp.detail) - 1U);
  }
  sampleLiveTelemetryUnlocked(tmp);

  portENTER_CRITICAL(&s_flightMux);
  commitRtcCrumbLocked(tmp);
  portEXIT_CRITICAL(&s_flightMux);

  if (!ok) {
    char failLine[220] = {};
    snprintf(failLine, sizeof(failLine),
             "[%lu] JOB_FAIL job=%u step=%.23s bus=%u tx=0x%03X sid=0x%02X nrc=0x%02X off=%lu vbat=%umV stk=%luB | %.47s\n",
             static_cast<unsigned long>(millis()),
             static_cast<unsigned>(tmp.jobId),
             tmp.stepTag,
             static_cast<unsigned>(tmp.busId),
             static_cast<unsigned>(tmp.txId),
             static_cast<unsigned>(tmp.lastSid),
             static_cast<unsigned>(tmp.lastNrc),
             static_cast<unsigned long>(tmp.progressOff),
             static_cast<unsigned>(tmp.obdVbatMv),
             static_cast<unsigned long>(tmp.minStackFreeB),
             tmp.detail);
    appendFlightSpiffsLog(failLine);
  }
}

bool flashFlightHasBootAlert() {
  return s_hasBootAlert;
}

const char* flashFlightBootStatusLine() {
  return s_bootStatus;
}

void flashFlightNoteIntentionalReboot() {
  FlashFlightBreadcrumb tmp = {};
  portENTER_CRITICAL(&s_flightMux);
  tmp = s_rtcCrumb;
  tmp.inProgress = 0U;
  memset(tmp.stepTag, 0, sizeof(tmp.stepTag));
  strncpy(tmp.stepTag, "APP_SWITCH", sizeof(tmp.stepTag) - 1U);
  commitRtcCrumbLocked(tmp);
  portEXIT_CRITICAL(&s_flightMux);
}

void flashFlightClearBootAlert() {
  s_hasBootAlert   = false;
  s_bootStatus[0]  = '\0';
  gunkV245SetBootResetStatus("");
  FlashFlightBreadcrumb fresh = {};
  fresh.resetReason = static_cast<uint8_t>(ESP_RST_SW);
  fresh.inProgress  = 0U;
  fresh.jobId       = s_jobCounter;
  strncpy(fresh.stepTag, "IDLE", sizeof(fresh.stepTag) - 1U);
  portENTER_CRITICAL(&s_flightMux);
  commitRtcCrumbLocked(fresh);
  portEXIT_CRITICAL(&s_flightMux);
}
