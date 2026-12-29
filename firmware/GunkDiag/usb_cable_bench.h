/*
 * GunkDiag(TM) - Embedded 3-Second USB Cable Length, Jitter, Throughput & VBUS Sag Analyzer
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Benchmarks the physical USB-C cable between Waveshare ESP32-P4 and GunkDong:
 *   1. 500x 32B microsecond COBS echo RTT + p99 jitter (detects USB SIE hardware
 *      packet retries from >2-3 m long, unshielded, or loose cables: p99 > 3.5 ms).
 *   2. 256 KB xorshift32 PRNG bidirectional loopback measuring sustained KB/s,
 *      IEEE CRC-32 errors, and sequence drops.
 *   3. AXP2101 PMIC ADC (I2C0 0x34) idle vs. peak load VBUS sag (mV) to detect
 *      thin 28/30 AWG power conductors.
 */
#pragma once

#include <Arduino.h>
#include <stdint.h>

enum UsbCableGrade : uint8_t {
  CABLE_GRADE_NONE      = 0,
  CABLE_GRADE_EXCELLENT = 1, // Emerald: "EXCELLENT — ECU FLASH READY"
  CABLE_GRADE_MARGINAL  = 2, // Amber:   "MARGINAL / CABLE TOO LONG"
  CABLE_GRADE_FAIL      = 3, // Crimson: "FAIL — REPLACE CABLE"
};

struct UsbCableBenchResult {
  bool          running;
  bool          completed;
  uint8_t       progressPct;
  UsbCableGrade grade;
  float         bandwidthKBps;
  float         avgLatencyMs;
  float         p99LatencyMs;
  float         maxLatencyMs;
  uint32_t      crcErrors;
  uint32_t      seqDrops;
  uint16_t      vbusIdleMv;
  uint16_t      vbusLoadMinMv;
  int16_t       vbusSagMv;       // -1 if AXP2101 VBUS ADC not populated
  char          gradeText[36];
  char          detailText[64];
};

bool usbCableBenchStart();
bool usbCableBenchIsRunning();
void usbCableBenchGetResult(UsbCableBenchResult& out);
uint16_t usbCableReadAxp2101VbusMv();
