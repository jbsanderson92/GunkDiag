/*
 * GunkDiag(TM) v3.0.0 - ESP32-P4 Rollback-Protected OTA & SD-Free SPIFFS .gpack Receiver
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Shared verified staging & Dual-OTA commit engine for:
 *   1. USB-C CDC Serial (`p4push` base64 stream from GunkDongleSuite_9440.exe)
 *   2. High-Speed Wi-Fi 6 HTTP (`POST /api/ota_p4`, `/api/gpack_upload`, `/api/c6fw_upload`)
 *   3. Chunked BLE 5.0 GATT OTA Receiver (`6E400010-...` COBS Dual-OTA service)
 *
 * Guarantees:
 *   - nvs (0x9000), spiffs (0xC90000), and sec_nvs (0xFE0000) are NEVER touched by firmware OTA.
 *   - ESP32-P4 image header (magic == 0xE9, chip_id == 0x0012) verified on chunk 0.
 *   - Full physical NOR-flash readback IEEE CRC-32 + mbedtls SHA-256 + esp_ota_end() verified
 *     BEFORE esp_ota_set_boot_partition().
 *   - SPIFFS .gpack push removes old file before streaming /gpack_stage.tmp (fits 1.96 MB inside
 *     3.31 MB SPIFFS cleanly) and verifies GPK1 manifest + pool SHA-256 before atomic rename.
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

#define GD_P4_BLE_OTA_SVC_UUID "6E400010-B5A3-F393-E0A9-E50E24DCCA9E"
#define GD_P4_BLE_OTA_RX_UUID  "6E400011-B5A3-F393-E0A9-E50E24DCCA9E"
#define GD_P4_BLE_OTA_TX_UUID  "6E400012-B5A3-F393-E0A9-E50E24DCCA9E"

enum P4PushTarget : uint8_t {
  P4_PUSH_FIRMWARE_OTA  = 0U, // Inactive ota_0 / ota_1 slot (ESP32-P4 chip_id 0x0012)
  P4_PUSH_SPIFFS_GPACK  = 1U, // /gunk_my03_11.gpack on 3.31 MB SPIFFS
  P4_PUSH_SPIFFS_C6_FW  = 2U, // /gunkdong_c6.bin on SPIFFS (ESP32-C6 chip_id 0x000D)
};

struct P4PushStatusInfo {
  bool     active;
  uint8_t  target;
  uint8_t  running_slot;   // 0=ota_0, 1=ota_1
  uint8_t  next_ota_slot;  // 0=ota_0, 1=ota_1
  uint32_t next_ota_cap;
  uint32_t staged_bytes;
  uint32_t total_bytes;
  uint32_t running_crc32;
  uint32_t spiffs_total;
  uint32_t spiffs_used;
  bool     spiffs_gpack_ok;
  uint32_t spiffs_gpack_bytes;
  bool     spiffs_c6fw_ok;
  uint32_t spiffs_c6fw_bytes;
  char     last_msg[64];
};

void     p4PushQueryStatus(P4PushStatusInfo &outInfo);
uint32_t p4PushGetStagedBytes();

bool p4PushBegin(P4PushTarget target,
                 uint32_t totalBytes,
                 uint32_t expectedCrc32,
                 const uint8_t expectedSha256[32],
                 char *outErr,
                 size_t errCap);

bool p4PushWriteChunk(uint32_t offset,
                      const uint8_t *data,
                      size_t len,
                      char *outErr,
                      size_t errCap);

bool p4PushCommit(bool noReboot,
                  bool dryRunOnly,
                  char *outMsg,
                  size_t msgCap);

void p4PushAbort();
bool p4PushPurgeSpiffsGpack();

// Base64 & hex helpers for USB-C CLI (`p4push`) and HTTP query params
bool   p4PushParseHexBytes(const char *hex, uint8_t *out, size_t wantBytes);
size_t p4PushDecodeBase64(const char *b64, size_t b64Len, uint8_t *outBuf, size_t outCap);

// Chunked BLE 5.0 OTA GATT Receiver (Settings -> System & Dongle Info)
bool        p4OtaBleServerIsActive();
bool        p4OtaBleServerToggle(char *outMsg, size_t msgCap);
void        p4OtaBleServerStop();
const char *p4OtaBleServerStatusBadge();
