/*
 * GunkDiag(TM) - Embedded 3-Second USB Cable Length, Jitter, Throughput & VBUS Sag Analyzer
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "usb_cable_bench.h"
#include "gunkdong_usb_host.h"
#include "board_hal.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <stdio.h>
#include <string.h>

namespace {

portMUX_TYPE        s_benchMux = portMUX_INITIALIZER_UNLOCKED;
UsbCableBenchResult s_res{};
volatile bool       s_running  = false;

uint32_t xorshift32Step(uint32_t& st) {
  uint32_t x = (st != 0U) ? st : 0x6D2B79F5UL;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  st = x;
  return x;
}

void fillPrng(uint8_t* dst, uint16_t len, uint32_t seed) {
  uint32_t st = (seed != 0U) ? seed : 0xA55A6793UL;
  uint16_t i = 0U;
  while (i + 4U <= len) {
    const uint32_t v = xorshift32Step(st);
    dst[i + 0] = static_cast<uint8_t>(v & 0xFFU);
    dst[i + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    dst[i + 2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    dst[i + 3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
    i = static_cast<uint16_t>(i + 4U);
  }
  if (i < len) {
    uint32_t v = xorshift32Step(st);
    while (i < len) {
      dst[i++] = static_cast<uint8_t>(v & 0xFFU);
      v >>= 8;
    }
  }
}

void updateProgress(uint8_t pct, const char* detail) {
  portENTER_CRITICAL(&s_benchMux);
  s_res.progressPct = pct;
  if (detail) {
    strncpy(s_res.detailText, detail, sizeof(s_res.detailText) - 1U);
    s_res.detailText[sizeof(s_res.detailText) - 1U] = '\0';
  }
  portEXIT_CRITICAL(&s_benchMux);
}

void cableBenchTask(void* arg) {
  (void)arg;
  UsbCableBenchResult local{};
  local.running   = true;
  local.vbusSagMv = -1;

  const GunkDongSnapshot ds = g_dongle.snapshot();
  if (!ds.usbConnected || !ds.protoReady || g_dongle.isBleLinkActive()) {
    local.running   = false;
    local.completed = true;
    local.grade     = CABLE_GRADE_FAIL;
    snprintf(local.gradeText, sizeof(local.gradeText), "FAIL — REPLACE CABLE");
    snprintf(local.detailText, sizeof(local.detailText),
             g_dongle.isBleLinkActive() ? "PLUG USB-C CABLE (BLE ACTIVE)" : "GUNKDONG USB-C NOT DETECTED");
    portENTER_CRITICAL(&s_benchMux);
    s_res = local;
    portEXIT_CRITICAL(&s_benchMux);
    s_running = false;
    vTaskDelete(nullptr);
    return;
  }

  // Silence CAN raw stream momentarily during 3s USB benchmark for pure wire measurement
  (void)g_dongle.setDiagLock(true, false);
  (void)g_dongle.configureCanBus(0, 500000UL, true, false, false);
  (void)g_dongle.configureCanBus(1, 33333UL, true, false, false);
  vTaskDelay(pdMS_TO_TICKS(25));

  local.vbusIdleMv    = usbCableReadAxp2101VbusMv();
  local.vbusLoadMinMv = local.vbusIdleMv;

  // ---- Phase 1: 500x 32-Byte Microsecond COBS RTT & p99 Jitter ----
  static constexpr uint16_t kPingCount = 500U;
  uint32_t* rttUs = static_cast<uint32_t*>(heap_caps_malloc(kPingCount * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!rttUs) rttUs = static_cast<uint32_t*>(heap_caps_malloc(kPingCount * sizeof(uint32_t), MALLOC_CAP_8BIT));

  uint16_t pingGot = 0U;
  uint32_t pingDrops = 0U;
  uint64_t rttSumUs = 0ULL;

  updateProgress(8U, "Phase 1/2: 500x 32B Microsecond RTT & p99 Jitter...");
  for (uint16_t i = 0U; i < kPingCount; ++i) {
    GdCablePingPayload p{};
    p.seq32      = i + 1U;
    p.host_tx_us = static_cast<uint32_t>(esp_timer_get_time());
    for (uint8_t k = 0U; k < sizeof(p.pad); ++k) p.pad[k] = static_cast<uint8_t>(i ^ (k * 17U));

    const int64_t t0 = esp_timer_get_time();
    if (g_dongle.cableBenchPing(p, 120U)) {
      const uint32_t dt = static_cast<uint32_t>(esp_timer_get_time() - t0);
      if (rttUs) rttUs[pingGot] = dt;
      rttSumUs += dt;
      pingGot++;
    } else {
      pingDrops++;
    }
    if ((i & 63U) == 63U) {
      updateProgress(static_cast<uint8_t>(8U + (i * 38U) / kPingCount),
                     "Phase 1/2: Measuring USB SIE RTT & p99 Jitter...");
      vTaskDelay(1);
    }
  }

  if (pingGot > 0U && rttUs) {
    std::sort(rttUs, rttUs + pingGot);
    const uint16_t p99Idx = static_cast<uint16_t>((static_cast<uint32_t>(pingGot - 1U) * 99UL) / 100UL);
    local.avgLatencyMs = static_cast<float>(rttSumUs) / (static_cast<float>(pingGot) * 1000.0f);
    local.p99LatencyMs = static_cast<float>(rttUs[p99Idx]) / 1000.0f;
    local.maxLatencyMs = static_cast<float>(rttUs[pingGot - 1U]) / 1000.0f;
  }
  heap_caps_free(rttUs);

  // ---- Phase 2: 256 KB (256 x 1024 B) Bidirectional xorshift32 PRNG Loopback ----
  updateProgress(48U, "Phase 2/2: 256 KB Full-Speed PRNG Loopback & VBUS Sag...");
  uint8_t* txChunk = static_cast<uint8_t*>(heap_caps_malloc(1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  uint8_t* rxEcho  = static_cast<uint8_t*>(heap_caps_malloc(1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  uint8_t* expEcho = static_cast<uint8_t*>(heap_caps_malloc(1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

  uint32_t hostCrcErrs  = 0U;
  uint32_t dongleCrcErr = 0U;
  uint32_t streamDrops  = 0U;
  uint32_t totalBytes   = 0U;

  // Reset dongle stream counters (seq16 = 0)
  {
    GdCableStreamReq rst{};
    GdCableStreamRsp rr{};
    (void)g_dongle.cableBenchStream(rst, nullptr, rr, nullptr, 0U, 200U);
  }

  static constexpr uint16_t kBlocks = 128U; // 128 x (1 KB TX + 1 KB RX echo) = 256 KB bidirectional wire payload!
  const int64_t bulkStartUs = esp_timer_get_time();

  if (txChunk && rxEcho && expEcho) {
    for (uint16_t b = 1U; b <= kBlocks; ++b) {
      const uint32_t seed = 0x47440000UL ^ (static_cast<uint32_t>(b) * 0x9E3779B9UL);
      fillPrng(txChunk, 1024U, seed);

      GdCableStreamReq req{};
      req.seq16          = b;
      req.chunk_len      = 1024U;
      req.prng_seed      = seed;
      req.expected_crc32 = gunkdong_crc32_ieee(txChunk, 1024U);
      req.echo_back      = 1U;

      GdCableStreamRsp rsp{};
      if (g_dongle.cableBenchStream(req, txChunk, rsp, rxEcho, 1024U, 300U)) {
        totalBytes += (1024UL + rsp.echo_len);
        dongleCrcErr = rsp.rx_crc_errors;
        streamDrops  = rsp.seq_drops;

        if (rsp.echo_len == 1024U) {
          fillPrng(expEcho, 1024U, seed ^ 0x55AA55AAUL);
          const uint32_t rxCrc = gunkdong_crc32_ieee(rxEcho, 1024U);
          if (rxCrc != rsp.echo_crc32 || memcmp(rxEcho, expEcho, 1024U) != 0) {
            hostCrcErrs++;
          }
        } else {
          hostCrcErrs++;
        }
      } else {
        streamDrops++;
      }

      if ((b & 15U) == 15U) {
        const uint16_t mv = usbCableReadAxp2101VbusMv();
        if (mv > 2000U && (local.vbusLoadMinMv == 0U || mv < local.vbusLoadMinMv)) {
          local.vbusLoadMinMv = mv;
        }
        updateProgress(static_cast<uint8_t>(48U + (b * 48U) / kBlocks),
                       "Phase 2/2: Streaming 256 KB PRNG & Sampling VBUS...");
      }
    }
  }
  const int64_t bulkElapsedUs = esp_timer_get_time() - bulkStartUs;
  heap_caps_free(txChunk);
  heap_caps_free(rxEcho);
  heap_caps_free(expEcho);

  // Restore passive CAN listen stream & unlock autonomous engine
  (void)g_dongle.configureCanBus(0, 500000UL, true, false, true);
  (void)g_dongle.configureCanBus(1, 33333UL, true, false, true);
  (void)g_dongle.setDiagLock(false, false);

  if (bulkElapsedUs > 1000LL && totalBytes > 0U) {
    local.bandwidthKBps = (static_cast<float>(totalBytes) / 1024.0f) /
                          (static_cast<float>(bulkElapsedUs) / 1000000.0f);
  }
  local.crcErrors = hostCrcErrs + dongleCrcErr;
  local.seqDrops  = pingDrops + streamDrops;

  if (local.vbusIdleMv >= 3500U && local.vbusLoadMinMv >= 3000U) {
    const int diff = static_cast<int>(local.vbusIdleMv) - static_cast<int>(local.vbusLoadMinMv);
    local.vbusSagMv = static_cast<int16_t>((diff > 0) ? diff : 0);
  } else {
    local.vbusSagMv = -1;
  }

  // Grade Classification:
  //   EXCELLENT : 0 CRC, 0 drops, p99 <= 3.5 ms, >= 100 KB/s, VBUS sag <= 260 mV
  //   MARGINAL  : 0 CRC, <= 1 drop, p99 <= 7.5 ms, >= 45 KB/s, VBUS sag <= 420 mV
  //   FAIL      : CRC errors > 0, drops > 1, p99 > 7.5 ms, < 45 KB/s, or VBUS sag > 420 mV
  const bool sagFail = (local.vbusSagMv > 420);
  const bool sagWarn = (local.vbusSagMv > 260);
  if (local.crcErrors > 0U || local.seqDrops > 1U || pingGot < 480U ||
      local.p99LatencyMs > 7.5f || local.bandwidthKBps < 45.0f || sagFail) {
    local.grade = CABLE_GRADE_FAIL;
    snprintf(local.gradeText, sizeof(local.gradeText), "FAIL — REPLACE CABLE");
    snprintf(local.detailText, sizeof(local.detailText),
             (local.crcErrors > 0U || local.seqDrops > 1U)
                 ? "PACKET CORRUPTION / RETRIES — DO NOT FLASH ECU"
                 : (sagFail ? "HIGH VBUS VOLTAGE DROP (THIN 28/30 AWG WIRE)" : "EXCESSIVE USB JITTER / LOW BANDWIDTH"));
  } else if (local.seqDrops > 0U || local.p99LatencyMs > 3.5f ||
             local.bandwidthKBps < 100.0f || sagWarn) {
    local.grade = CABLE_GRADE_MARGINAL;
    snprintf(local.gradeText, sizeof(local.gradeText), "MARGINAL / CABLE TOO LONG");
    snprintf(local.detailText, sizeof(local.detailText),
             (local.p99LatencyMs > 3.5f)
                 ? "p99 > 3.5ms: CABLE >2m OR UNSHIELDED (USE <1.5m)"
                 : "MODERATE VBUS SAG / THROUGHPUT — PREFER SHORT SHIELDED CORD");
  } else {
    local.grade = CABLE_GRADE_EXCELLENT;
    snprintf(local.gradeText, sizeof(local.gradeText), "EXCELLENT — ECU FLASH READY");
    snprintf(local.detailText, sizeof(local.detailText), "ZERO CRC ERRORS, LOW p99 JITTER, SOLID VBUS RAIL");
  }

  local.progressPct = 100U;
  local.running     = false;
  local.completed   = true;

  portENTER_CRITICAL(&s_benchMux);
  s_res = local;
  portEXIT_CRITICAL(&s_benchMux);
  s_running = false;
  vTaskDelete(nullptr);
}

} // namespace

uint16_t usbCableReadAxp2101VbusMv() {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
  if (!boardHalPmicReady()) return 0U;
  // Enable AXP2101 VBUS voltage ADC channel (Reg 0x30 bit 2 = VBUS_ADC_EN)
  uint8_t adcEn = 0U;
  if (boardHalI2cReadReg8(0x34U, 0x30U, &adcEn, 1U)) {
    if ((adcEn & 0x04U) == 0U) {
      (void)boardHalI2cWriteReg8(0x34U, 0x30U, static_cast<uint8_t>(adcEn | 0x04U));
      delay(4);
    }
  }
  uint8_t raw[2] = {0, 0};
  if (boardHalI2cReadReg8(0x34U, 0x56U, raw, 2U)) {
    const uint16_t mv = static_cast<uint16_t>(((static_cast<uint16_t>(raw[0] & 0x3FU) << 8) | raw[1]));
    if (mv >= 3000U && mv <= 6500U) {
      return mv;
    }
  }
#endif
  return 0U;
}

bool usbCableBenchStart() {
  if (s_running) return false;
  s_running = true;
  portENTER_CRITICAL(&s_benchMux);
  memset(&s_res, 0, sizeof(s_res));
  s_res.running   = true;
  s_res.vbusSagMv = -1;
  snprintf(s_res.gradeText, sizeof(s_res.gradeText), "TESTING USB CABLE...");
  snprintf(s_res.detailText, sizeof(s_res.detailText), "Starting 3-second RTT + 256KB PRNG benchmark...");
  portEXIT_CRITICAL(&s_benchMux);

  if (xTaskCreatePinnedToCore(cableBenchTask, "Task_CableBench", 16384, nullptr, 11, nullptr, 0) != pdPASS) {
    s_running = false;
    return false;
  }
  return true;
}

bool usbCableBenchIsRunning() {
  return s_running;
}

void usbCableBenchGetResult(UsbCableBenchResult& out) {
  portENTER_CRITICAL(&s_benchMux);
  out = s_res;
  portEXIT_CRITICAL(&s_benchMux);
}
