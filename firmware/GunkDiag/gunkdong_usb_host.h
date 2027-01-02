/*
 * GunkDiag(TM) - Built-in ESP-IDF USB OTG Host -> GunkDong(TM) COBS_NATIVE Driver
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Uses built-in ESP-IDF usb/usb_host.h (arduino-esp32 v3.3.12, zero external libs)
 * on both ESP32-P4 High-Speed OTG and ESP32-S3 Full-Speed OTG:
 *  - Auto-connects and hot-reconnects to GunkDong (VID 0x303A, PID 0x1001)
 *  - Asserts CDC SET_CONTROL_LINE_STATE (DTR=1, RTS=0)
 *  - Binds gunkdong_cobs_proto.h for simultaneous TWAI0 (500k P-Bus) +
 *    TWAI1 (33.3k/83.3k SW-CAN I-Bus), 12V HVWU, hardware-timed ISO-TP
 *    ($36 blocks up to 4,095 B), and Pin 7/8 K-Line commands.
 */
#pragma once
#ifndef GUNKDIAG_GUNKDONG_USB_HOST_H_
#define GUNKDIAG_GUNKDONG_USB_HOST_H_

#include <Arduino.h>
#include <FS.h>
#include <stddef.h>
#include <stdint.h>
#include "gunkdong_cobs_proto.h"
#include "saab_diag/SaabDiagVM.h"

static constexpr uint16_t GUNKDONG_USB_VID = 0x303A;
static constexpr uint16_t GUNKDONG_USB_PID = 0x1001;


static constexpr uint8_t GD_BUS_PBUS_500K  = 0U;
static constexpr uint8_t GD_BUS_IBUS_SWCAN = 1U;

// Bottom / Top P | I | K1 | K2 | B live-activity bit mask (same bit order as timeoutBusMask)
static constexpr uint8_t GD_ACT_PBUS = 0x01U;
static constexpr uint8_t GD_ACT_IBUS = 0x02U;
static constexpr uint8_t GD_ACT_K1   = 0x04U;
static constexpr uint8_t GD_ACT_K2   = 0x08U;
static constexpr uint8_t GD_ACT_BLE  = 0x10U;

// Offline Dongle Settings NVS ("gd_dcache") dirty bitmask flags
static constexpr uint8_t DIRTY_LED           = 0x01U;
static constexpr uint8_t DIRTY_AUTO          = 0x02U;
static constexpr uint8_t DIRTY_UNPAIR_PHONES = 0x04U;

struct GunkDongSnapshot {
  bool     usbConnected;
  bool     bleConnected;
  bool     protoReady;
  bool     isOfficialHardware;
  bool     benchOverride;
  uint16_t vbatMv;
  uint32_t fwVersion;
};

struct GunkDongLiveState {
  bool     usbAttached;
  bool     bleConnected;
  bool     protoReady;
  bool     isOfficial;        // OFFICIAL Sanderson Tech LLC vs DIY eFuse tier
  bool     hasKline7;
  bool     hasKline8;
  bool     hasHvwu;
  bool     hasHwIsotp;
  uint8_t  fwMajor;
  uint8_t  fwMinor;
  uint8_t  fwPatch;
  uint8_t  hwRev;
  uint8_t  swcanMode;
  uint8_t  activeKlinePin;
  uint16_t vbatMv;
  uint16_t serialNum;
  uint32_t capFlags;
  uint32_t pbusBitrate;
  uint32_t ibusBitrate;
  char     deviceName[48];

  // v2.0 Heartbeat & Universal Passive Vehicle Classifier Telemetry
  uint8_t  activeMode;        // GdActiveMode
  uint8_t  hbFlags;           // GD_HB_FLG_*
  uint8_t  vehProfile;        // GdVehicleProfile (VEH_DISCONNECTED .. VEH_NON_SAAB_UNSUPPORTED)
  char     detectedVehLabel[24];
  int16_t  dongleTempC10;     // ESP32-C6 silicon temp * 10 C
  int16_t  mcuTempC10;        // ESP32-C6 silicon temp * 10 C (alias for heartbeat telemetry)
  int8_t   bleRssi;
  uint8_t  pbusErrFlags;
  uint8_t  ibusErrFlags;
  uint8_t  autoKillLayer;     // 0=clear, 1..5=active kill-switch layer
  uint8_t  autoCooldownSec;
  uint32_t activeLedRgb;
  uint16_t ign060Word;
  int16_t  coolantC;
  int16_t  ambientC;
  int8_t   fuelPct;
  uint8_t  gearPrndm;
  uint8_t  doorMask;
  uint32_t lastConnectEdgeMs; // Timestamp of latest GunkDong link-up (for 15.0s HUD window)
  uint32_t lastCmdTimeoutMs;  // Timestamp of latest 3.0s command/bus timeout
  uint8_t  timeoutBusMask;    // Bit0=P, Bit1=I, Bit2=K1, Bit3=K2 failed bus highlight

  // Live bus activity & snooped vehicle telemetry
  bool     pbusActive;        // Strictly within 1200 ms (bottom-bar active Green pill)
  bool     ibusActive;        // Strictly within 1200 ms (bottom-bar active Green pill)
  bool     klineActive;       // Strictly within 1200 ms
  bool     pbusOnline;        //Steady 2500 ms hold across BLE heartbeats
  bool     ibusOnline;        //Steady 2500 ms hold across BLE heartbeats
  uint32_t pbusRxCount;
  uint32_t ibusRxCount;
  uint32_t klineRxCount;
  uint32_t framesPerSec;

  // Snooped Saab broadcast signals (safe interlocks & 0x380 lamp outage watch)
  uint16_t liveRpm;           // From P-Bus 0x110 / 0x1A0 or OBD 01 0C
  uint16_t liveSpeedKph10;    // 0.1 km/h
  bool     ecmTrafficSeen;    // True if 0x110 / 0x7E8 / 0x1A0 seen recently
  bool     ignKeyOn;          // From I-Bus 0x060 or P-Bus activity
  bool     seen0x380;
  uint8_t  last0x380[8];      // Latest 0x380 exterior bulb status / fault frame
  uint32_t bulbFaultMask380;  // Non-zero if 0x380 fault bits asserted during preview
  char     snoopedVin[18];

  // Recent per-bus TX/RX activity deadlines (CAN frames, ISO-TP / BLKX, K-Line, flash/read jobs)
  uint32_t pbusActiveUntilMs;
  uint32_t ibusActiveUntilMs;
  uint32_t k1ActiveUntilMs;
  uint32_t k2ActiveUntilMs;
};

struct GunkSnifferLine {
  uint32_t tsMs;
  uint8_t  bus;      // 0=P-BUS, 1=I-BUS, 2=K-LINE7, 3=K-LINE8
  uint8_t  dlc;
  uint32_t id;
  uint8_t  data[12];
};

class GunkDongUsbHost : public SaabDiag::ISaabHal {
public:
  using RawCanRxHook   = void (*)(const GunkRawCanFrame& f);
  using Burst646RxHook = void (*)(const GunkRawCanFrame& f, void* ctx);

  bool begin();
  void getLiveState(GunkDongLiveState& out) const;
  bool isConnected() const {
    GunkDongLiveState ls{};
    getLiveState(ls);
    return (ls.usbAttached || ls.bleConnected) && ls.protoReady;
  }
  bool isUsbConnected() const {
    return isWiredUsbReady();
  }
  bool isBleLinkActive() const;
  bool isWiredUsbReady(char* errOut = nullptr, size_t errCap = 0) const;
  // CIM applet / module-flash transport gate: wired USB-C, OR BLE with a verified BLKX buffered
  // block transport (C6-local ISO-TP, staged jobs, windowed $36 + hold-alive) and MTU >= 247.
  bool isFlashTransportReady(char* errOut = nullptr, size_t errCap = 0) const;
  // Generic COBS request/response (BLKX client). Blocking; worker tasks only.
  bool rpc(uint8_t cmd, const void* req, uint16_t reqLen, uint8_t expectedRspCmd,
           void* rspBuf, uint16_t rspCap, uint16_t& outRspLen, uint32_t timeoutMs) {
    return sendCmdWaitRsp(cmd, req, reqLen, expectedRspCmd, rspBuf, rspCap, outRspLen, timeoutMs);
  }
  bool sendOneWay(uint8_t cmd, const void* req, uint16_t reqLen);
  void recordBusTimeout(uint8_t busBitMask);
  void clearBusErrorLatch(uint8_t busBitMask = 0x0FU);
  // Mark P / I / K1 / K2 (GD_ACT_*) as actively communicating for holdMs (bottom live pills).
  void noteBusActivity(uint8_t busMask, uint32_t holdMs = 1200U);
  // Trigger ~60 ms ON / 60 ms cooldown strobe strictly on actual packet TX/RX traffic (P/I/K/B).
  void    pulseTrafficFlash(uint8_t actMask);
  uint8_t getTrafficFlashMask(uint32_t nowMs) const;
  void    pulseRxTrafficFlash(uint8_t actMask);
  uint8_t getRxTrafficFlashMask(uint32_t nowMs) const;

  // True when GunkDong is connected (USB-C, or married BLE with NO ELM327 phone lock)
  void clearBleLiveState();
  bool    isDongleWritableNow() const;
  bool    isCarConnectedNow() const;
  void    setUiBusPolicy(uint8_t mode, bool exclusiveSessionActive);
  // Offline Dongle Settings NVS cache ("gd_dcache") + auto-sync on married reconnect
  uint8_t getCachedDirtyMask() const;
  bool    loadCachedLedConfig(GdLedConfig& outCfg);
  void    storeCachedLedConfig(const GdLedConfig& cfg, bool markDirty);
  bool    loadCachedAutoConfig(GdAutonomousConfig& outCfg);
  void    storeCachedAutoConfig(const GdAutonomousConfig& cfg, bool markDirty);
  void    markCachedUnpairPhonesDirty(bool dirty);
  bool    syncDirtyCacheToDongle();
  bool    takeCacheSyncedEvent();
  GunkDongSnapshot snapshot() const {
    GunkDongLiveState ls{};
    getLiveState(ls);
    GunkDongSnapshot s{};
    s.usbConnected       = ls.usbAttached;
    s.bleConnected       = ls.bleConnected;
    s.protoReady         = ls.protoReady;
    s.isOfficialHardware = ls.isOfficial;
    s.benchOverride      = benchOverride_;
    s.vbatMv             = ls.vbatMv;
    s.fwVersion          = (static_cast<uint32_t>(ls.fwMajor) << 16) |
                           (static_cast<uint32_t>(ls.fwMinor) << 8)  |
                           static_cast<uint32_t>(ls.fwPatch);
    return s;
  }
  bool pulseHvwu(uint16_t settleMs = 150) {
    return setSwcanMode(3U, true, 5U, settleMs, 0x100U);
  }

  void setRawCanRxHook(RawCanRxHook fn);
  void setBurst646RxHook(Burst646RxHook fn, void* ctx = nullptr);
  void getBurst646Hook(Burst646RxHook& fn, void*& ctx) const;

  // Pre-flight 10.7V flash voltage guard (+ bench override permitted ONLY when !ecmTrafficSeen && RPM==0)
  bool isBenchOverrideEnabled() const { return benchOverride_; }
  bool setBenchOverride(bool enable, char* errOut = nullptr, size_t errCap = 0);
  bool checkFlashVoltagePreFlight(char* errOut, size_t errCap) const;

  // Direct COBS_NATIVE commands
  bool pollHelloInfo();
  bool pollHeartbeatStatus(GunkDongTelemetryRsp* outRsp = nullptr);

  // v2.0 Black-Box Power-Loss Engine & Kill-Switch RPCs
  bool armPowerlossJob(const GdJobCheckpoint& cp);
  bool tagPowerlossProgress(const GdJobProgressTag& tag);
  bool queryPowerlossState(GdJobRecoveryState& outState);
  bool resumePowerlossJob();
  bool disarmPowerlossJob();
  bool setDiagLock(bool diagLock, bool flashSafe);

  // v2.0 Custom Idle / Per-Protocol RGB LED, Autonomous 9440, BLE & Cable Benchmark RPCs
  bool getLedConfig(GdLedConfig& outCfg);
  bool setLedConfig(const GdLedConfig& cfg);
  bool resetLedDefaults();
  bool previewLedRgb(uint32_t rgb24, uint16_t holdMs = 1500);
  bool getAutonomousConfig(GdAutonomousConfig& outCfg);
  bool setAutonomousConfig(const GdAutonomousConfig& cfg, GunkStatus* outStatus = nullptr);
  bool getDongleBleConfig(GdBleConfig& outCfg);
  bool setDongleBleConfig(const GdBleConfig& cfg);
  bool cableBenchPing(GdCablePingPayload& inoutPing, uint32_t timeoutMs = 120);
  bool cableBenchStream(const GdCableStreamReq& req, const uint8_t* txChunk,
                        GdCableStreamRsp& outRsp, uint8_t* outEcho, uint16_t echoCap,
                        uint32_t timeoutMs = 300);
  bool configureCanBus(uint8_t bus, uint32_t bitrate, bool enable = true,
                       bool listenOnly = false, bool streamRaw = true);
  bool configureRawCanFilter(uint8_t flags, uint8_t maxNotifHz = 16U,
                             const uint16_t* ids = nullptr, uint8_t idCount = 0U);
  bool disableRawCanStream();
  void setLiveDiagRawMode(bool enable);
  bool isLiveDiagRawMode() const { return liveDiagRawMode_; }
  bool isStreamRawRequested() const { return streamRawReq_; }
  bool setSwcanMode(uint8_t mode, bool runHvwuPulse = false,
                    uint16_t pulseMs = 5, uint16_t settleMs = 150, uint32_t wakeCanId = 0x100);
  bool sendRawCan(uint8_t bus, uint32_t canId, const uint8_t* data, uint8_t dlc, bool ext29 = false);

  // Hardware-offloaded ISO-TP ($36 blocks up to 4,095 B + automatic $3E TesterPresent)
  bool configureHwIsotp(uint8_t bus, uint32_t txId, uint32_t rxId,
                        bool enable = true, bool padEnable = true, uint8_t padByte = 0x00,
                        bool tpEnable = false, uint16_t tpIntervalMs = 2000);
  bool transceiveHwIsotp(uint8_t bus, uint32_t txId, uint32_t rxId,
                         const uint8_t* txPdu, uint16_t txLen,
                         uint8_t* rxPdu, uint16_t rxCap, uint16_t& outRxLen,
                         uint32_t timeoutMs = 1500, bool handleNrc78 = true,
                         uint8_t* outLastNrc = nullptr);

  // Pin 7 / Pin 8 K-Line commands
  bool configureKline(uint8_t obdPin, uint32_t baud = 10400, bool echoStrip = true, uint16_t p4Us = 5000);
  bool closeKline() {
    klineFlushRx();
    return isConnected() ? configureKline(0U, 10400UL, true, 5000U) : true;
  }
  bool initKlineSession(uint8_t obdPin, GunkKlineInitMode mode, uint8_t targetAddr,
                        const uint8_t* startReq, uint8_t startReqLen, GunkKlineInitRsp& outRsp);
  bool sendKlineData(uint8_t obdPin, const uint8_t* data, uint16_t len, uint16_t rxWindowMs = 250);

  // 0x380 Exterior Bulb Fault Latch for 3s LED Enable $AE Preview
  void clear380FaultWatch();
  uint32_t read380FaultWatch(uint8_t outBytes[8]) const;

  // Sniffer ring buffer & MicroSD CAN/K-Line trace logger
  size_t copySnifferLines(GunkSnifferLine* out, size_t maxLines, uint8_t busFilter = 0xFF) const;
  void   clearSniffer();
  bool   isSdLogging() const { return sdLogActive_; }
  bool   toggleSdLogging(char* statusOut, size_t statusCap);

  // SaabDiag::ISaabHal implementation (routes SaabDiagVM seamlessly over GunkDong)
  uint32_t millisNow() override { return millis(); }
  void     delayMs(uint32_t ms) override { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }
  void     delayUs(uint32_t us) override { delayMicroseconds(us); }

  bool canConfigure(SaabDiag::BusType bus, uint32_t baudRate) override;
  bool canSendFrame(SaabDiag::BusType bus, uint16_t canId, const uint8_t data[8], uint8_t dlc = 8) override;
  bool canReceiveFrame(SaabDiag::BusType bus, uint16_t& outCanId, uint8_t outData[8], uint8_t& outDlc, uint32_t timeoutMs) override;
  bool canSendSwcanWakeup(SaabDiag::BusType bus, uint16_t wakeupId) override;
  int  canIsotpTransceiveHw(SaabDiag::BusType bus, uint16_t reqId, uint16_t respId,
                            const uint8_t* txBuf, size_t txLen,
                            uint8_t* outRxBuf, size_t maxRx, size_t& outRxLen,
                            uint32_t timeoutMs) override;

  bool klineSelectPin(uint8_t obdPin) override;
  void klineSetTxPinLevel(bool highLevel) override;
  bool klineBeginUart(uint32_t baudRate) override;
  void klineFlushRx() override;
  bool klineWriteBytes(const uint8_t* buf, size_t len) override;
  int  klineReadByte(uint32_t timeoutMs) override;
  bool klineFiveBaudInitHw(uint8_t obdPin, uint8_t targetAddr, uint32_t baudRate,
                           uint8_t& outKw1, uint8_t& outKw2) override;

  // Internal USB Host & BLE RX task entry points (M-3: isolated per-transport COBS decoders)
  void usbLibTaskLoop();
  void usbClientTaskLoop();
  void onBulkInBytes(const uint8_t* data, size_t len);
  void onBleRxBytes(const uint8_t* data, size_t len);
  void resetBleRxDecoder();
  void onUsbDisconnect();

private:
  bool sendCobsPacket(uint8_t cmd, uint8_t seq, const void* payload, uint16_t payloadLen);
  bool sendCmdWaitRsp(uint8_t cmd, const void* reqPayload, uint16_t reqLen,
                      uint8_t expectedRspCmd, void* rspBuf, uint16_t rspCap,
                      uint16_t& outRspLen, uint32_t timeoutMs = 400);
  void handleDecodedFrame(const uint8_t* raw, size_t len);
  void recordSnifferAndSnoop(const GunkRawCanFrame& f);

  volatile bool benchOverride_   = false;
  volatile bool sdLogActive_     = false;
  volatile bool liveDiagRawMode_ = false;
  volatile bool streamRawReq_    = false;
  char          sdLogPath_[64]   = {};
  uint8_t       activeKlinePin_= 7;
  uint32_t      activeKlineBaud_= 10400;
};

extern GunkDongUsbHost g_dongle;

#endif // GUNKDIAG_GUNKDONG_USB_HOST_H_
