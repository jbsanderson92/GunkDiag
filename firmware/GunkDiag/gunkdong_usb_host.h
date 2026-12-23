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

struct GunkDongSnapshot {
  bool     usbConnected;
  bool     protoReady;
  bool     isOfficialHardware;
  bool     benchOverride;
  uint16_t vbatMv;
  uint32_t fwVersion;
};

struct GunkDongLiveState {
  bool     usbAttached;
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

  // Live bus activity & snooped vehicle telemetry
  bool     pbusActive;
  bool     ibusActive;
  bool     klineActive;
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
  using RawCanRxHook = void (*)(const GunkRawCanFrame& f);

  bool begin();
  void getLiveState(GunkDongLiveState& out) const;
  GunkDongSnapshot snapshot() const {
    GunkDongLiveState ls{};
    getLiveState(ls);
    GunkDongSnapshot s{};
    s.usbConnected       = ls.usbAttached;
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

  // Pre-flight 11.8V flash voltage guard (+ bench override permitted ONLY when !ecmTrafficSeen && RPM==0)
  bool isBenchOverrideEnabled() const { return benchOverride_; }
  bool setBenchOverride(bool enable, char* errOut = nullptr, size_t errCap = 0);
  bool checkFlashVoltagePreFlight(char* errOut, size_t errCap) const;

  // Direct COBS_NATIVE commands
  bool pollHelloInfo();
  bool configureCanBus(uint8_t bus, uint32_t bitrate, bool enable = true,
                       bool listenOnly = false, bool streamRaw = true);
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

  bool klineSelectPin(uint8_t obdPin) override;
  void klineSetTxPinLevel(bool highLevel) override;
  bool klineBeginUart(uint32_t baudRate) override;
  void klineFlushRx() override;
  bool klineWriteBytes(const uint8_t* buf, size_t len) override;
  int  klineReadByte(uint32_t timeoutMs) override;

  // Internal USB Host task entry points
  void usbLibTaskLoop();
  void usbClientTaskLoop();
  void onBulkInBytes(const uint8_t* data, size_t len);
  void onUsbDisconnect();

private:
  bool sendCobsPacket(uint8_t cmd, uint8_t seq, const void* payload, uint16_t payloadLen);
  bool sendCmdWaitRsp(uint8_t cmd, const void* reqPayload, uint16_t reqLen,
                      uint8_t expectedRspCmd, void* rspBuf, uint16_t rspCap,
                      uint16_t& outRspLen, uint32_t timeoutMs = 400);
  void handleDecodedFrame(const uint8_t* raw, size_t len);
  void recordSnifferAndSnoop(const GunkRawCanFrame& f);

  volatile bool benchOverride_ = false;
  volatile bool sdLogActive_   = false;
  char          sdLogPath_[64] = {};
  uint8_t       activeKlinePin_= 7;
  uint32_t      activeKlineBaud_= 10400;
};

extern GunkDongUsbHost g_dongle;

#endif // GUNKDIAG_GUNKDONG_USB_HOST_H_
