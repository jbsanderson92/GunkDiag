/*
 * GunkDiag(TM) - Silent Core-0 BLE 5.0 Client for GunkDong(TM) (Lifetime 1-to-1 Pairing)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Uses built-in <BLEDevice.h> over Waveshare ESP32-P4's onboard esp-hosted
 * ESP32-C6 co-processor (SDIO slot 1, GPIO54 = C6 EN, owned by esp_hosted):
 *   - Normal main-shell boot only (never in boot_handoff standalone / Tech 2 / Games / USB MSC)
 *   - Task_BleWorker on Core 0 (prio 5); zero background toasts
 *   - Unpaired: idle until the user opens "Connect Dongle" (SCR_BLE_DONGLE_PICKER)
 *   - Paired ("peer" in NVS "gd_link"), USB-C detached: passive 800 ms scan bursts for the saved
 *     peer, connect from the captured advertisement (MTU 517, LE 2M PHY, 10-20 ms interval, 4.0 s timeout)
 *   - Paused / disconnected whenever the wired USB-C GunkDong is attached or Handheld Bluetooth is OFF
 *   - Feeds incoming 6E400003-... TX notifications into g_dongle.onBulkInBytes()
 *   - Transmits COBS frames over 6E400002-... RX WriteNoRsp
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

enum GdWirelessBleMode : uint8_t {
  GD_WBLE_OFF      = 0,
  GD_WBLE_AUTO     = 1,
  GD_WBLE_BLE_ONLY = 2,
};

// ---- Lifecycle (normal main shell only) ---------------------------------------------------------
// Reserves the Task_BleWorker stack/TCB early in normal-shell setup() and arms the BLE shell.
void              gunkdongBleClientEarlyHeapReserve();
// Spawns Task_BleWorker (Core 0, prio 5). No-op unless gunkdongBleClientEarlyHeapReserve() ran.
void              gunkdongBleClientStartShell();
bool              gunkdongBleClientShellActive();

// Deterministic 32-bit host bind id = CRC32(factory eFuse MAC) (survives P4 NVS wipes).
uint32_t          gdLocalHostBindId();

// ---- Lifetime 1-to-1 pairing & Handheld radio control -------------------------------------------
bool              gunkdongBleClientHasPairedPeer();
bool              gunkdongBleClientIsAutoConnecting();      // paired, USB-C detached, looking/connecting
void              gunkdongBleClientSetDongleBleEnabled(bool enabled);   // mirrors C6 ble_enabled locally
bool              gunkdongBleClientDongleBleEnabled();
void              gunkdongBleClientSetHandheldBleEnabled(bool enabled); // persisted in "gd_link" key "hble"
bool              gunkdongBleClientHandheldBleEnabled();
void              gunkdongBleClientSetHandheldPaused(bool paused);      // maps to SetHandheldBleEnabled(!paused)
bool              gunkdongBleClientIsHandheldPaused();
void              gunkdongBleClientSetPickerOpen(bool open);            // pauses auto-connect only while picker UI open

enum GdBlePickStatus : uint8_t {
  GD_PICK_AVAILABLE = 0,
  GD_PICK_REPAIR    = 1,
  GD_PICK_IN_USE    = 2,
};

struct GdBlePickerEntry {
  char    name[24];
  char    addr[20];
  uint8_t addrType;
  int8_t  rssi;
  uint8_t status;   // GdBlePickStatus
};

constexpr int     GD_BLE_PICKER_MAX = 8;

bool              gunkdongBleClientRunPickerScan(bool autoBindSingle = false);
bool              gunkdongBleClientPickerBusy();              // picker scan or bind in progress
bool              gunkdongBleClientIsAutoBinding();           // 1-dongle auto-connect in flight
bool              gunkdongBleClientIsStackReady();            // true once boot esp_hosted C6 sync finished
int               gunkdongBleClientGetPickerResults(GdBlePickerEntry* out, int maxOut);
bool              gunkdongBleClientBindPeer(int idx);         // non-blocking: connect + bind + save "peer"
void              gunkdongBleClientUnpairPeer();              // non-blocking: clear_bonds + wipe "peer"
void              gunkdongBleClientSaveUsbPairedPeer(const char* addr, uint8_t addrType, const char* name);

// ---- Legacy API (kept for existing callers) -----------------------------------------------------
GdWirelessBleMode gunkdongBleClientGetMode();
void              gunkdongBleClientSetMode(GdWirelessBleMode mode, bool saveNvs = false);
bool              gunkdongBleClientWasStartedThisBoot();
bool              gunkdongBleClientGetPairedPeer(char* macOut = nullptr, size_t macCap = 0, uint8_t* addrTypeOut = nullptr);
void              gunkdongBleClientForgetPeer();               // == gunkdongBleClientUnpairPeer()
void              gunkdongBleClientSetQuickDtcSession(bool active);
bool              gunkdongBleClientIsQuickDtcSessionActive();
bool              gunkdongBleClientRequestQuickDtcConnect(char* statusOut = nullptr, size_t statusCap = 0);
bool              gunkdongBleClientRequestPair(char* statusOut = nullptr, size_t statusCap = 0);

bool              gunkdongBleClientIsConnected();
bool              gunkdongBleClientIsConnecting(); // true only during active GAP connect / GATT / manual picker
bool              gunkdongBleClientIsScanning();   // true while a picker scan, bind or connect burst runs
bool              gunkdongBleClientIsReconnecting(bool usbAttached);
int8_t            gunkdongBleClientGetRssi();
const char*       gunkdongBleClientGetPeerName();
uint16_t          gunkdongBleClientGetMtu();       // negotiated ATT MTU while connected, else 0
bool              gunkdongBleClientIs2MPhy();      // LE 2M PHY active on both directions
const char*       gunkdongBleClientStatusLabel();  // short UI label
uint32_t          gunkdongBleClientStateGen();     // increments on every BLE state transition (UI row refresh)

// UI task: fetch the next pending user-initiated BLE result toast (thread-safe mailbox).
bool              gunkdongBleClientTakeUiEvent(char* msgOut, size_t msgCap, bool* okOut);

void              gunkdongBleClientDisconnect();   // non-blocking (Core 0 worker destroys client & settles)
void              gunkdongBleClientDisconnectForReboot(); // synchronous GAP terminate + 60 ms flush before esp_restart()
bool              gunkdongBleClientWriteCobs(const uint8_t* wireBytes, size_t wireLen);

// Called from GunkDongUsbHost::usbClientTaskLoop(): pauses BLE while wired USB-C is attached.
void              gunkdongBleClientService(bool usbAttached);
void              gunkdongBleClientGetRxStats(uint32_t& outNotifsTotal, uint32_t& outRingDrops, bool resetCounts = false);

// ---- Boot-time diagnostic breadcrumb helpers ----------------------------------------------------
void              gunkdongBleClientBootDiagCapture();
void              gunkdongBleClientPrintBootDiag(Print& out);
