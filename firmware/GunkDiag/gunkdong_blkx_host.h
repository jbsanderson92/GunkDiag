/*
 * GunkDiag(TM) - BLKX Buffered Block-Transfer & Stage-to-Flash Host Client (ESP32-P4 side)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Host half of gunkdong_blkx_proto.h. Used over both wired USB-C and paired BLE so that:
 *   - every ISO-TP request runs C6-local (real-time FC / STmin / 0x78 on the dongle),
 *   - 0x646 bursts are captured at wire speed on the C6 and pulled as CRC16-checked chunks,
 *   - small CIM RAM-applet jobs are staged + CRC32-verified on the C6 before $27 / $A5,
 *   - full ECU flash jobs (GDJ2 up to 2.0 MB) are staged into C6 blkx_stage NOR flash with
 *     streaming IEEE CRC-32 + SHA-256 verification BEFORE any CAN session command, and run
 *     autonomously on C6 OBD +12V power even if USB or BLE disconnects mid-flash.
 *
 * Threading: all blocking calls must run on a worker task (flasher engine / Saab diag worker),
 * never on the UI task. Event delivery (gdBlkxHostOnFrame) runs in the link RX context.
 */
#pragma once
#ifndef GUNKDIAG_GUNKDONG_BLKX_HOST_H_
#define GUNKDIAG_GUNKDONG_BLKX_HOST_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "gunkdong_blkx_proto.h"

// ---- Lifecycle / readiness ------------------------------------------------------------------
void     gdBlkxHostInit();                         // called from GunkDongUsbHost::begin()
void     gdBlkxHostInvalidate();                   // link changed -> handshake must be redone
bool     gdBlkxHostHello(bool isBle);              // BLKX handshake (blocking RPC, worker/USB task)
bool     gdBlkxHostIsVerified();                   // last handshake OK on the current link (non-blocking)
uint8_t  gdBlkxHostFeatures();
uint32_t gdBlkxHostStageMaxBytes();
// BLE link active + BLKX verified + MTU >= 247 -> route CIM / flash traffic through BLKX.
bool     gdBlkxBufferedBleActive();
// Fills err with the first unmet buffered-BLE requirement (non-blocking). Returns readiness.
bool     gdBlkxBufferedBleReady(char* err, size_t errCap);
// Non-blocking UI/status check: true if current USB or BLE link has 4 MB C6 blkx_stage GDJ2 support.
bool     gdBlkxStageFlashReady(char* err = nullptr, size_t errCap = 0);
// Worker-task helper: performs lazy BLKX HELLO if needed (e.g. on wired USB-C) and checks GDJ2 stage readiness.
bool     gdBlkxEnsureStageFlashReady(char* err = nullptr, size_t errCap = 0);

// Link RX dispatch (called from GunkDongUsbHost::handleDecodedFrame). Returns true if consumed.
bool     gdBlkxHostOnFrame(uint8_t cmd, uint8_t seq, const uint8_t* pay, uint16_t len);

// ---- Buffer pull (windowed, CRC16 per chunk, CRC32 per buffer) -------------------------------
bool     gdBlkxPullBuffer(uint8_t bufId, uint8_t* dst, uint32_t len, uint32_t expectCrc32,
                          char* err, size_t errCap);
void     gdBlkxFreeBuffer(uint8_t bufId);

// ---- C6-local ISO-TP request with optional burst capture -------------------------------------
struct GdBlkxIsoParams {
  uint8_t  bus           = 0;      // 0 = P-Bus, 1 = I-Bus
  uint16_t txId          = 0;
  uint16_t rxId          = 0;
  uint16_t funcId        = 0x101;
  uint16_t p2Ms          = 1500;
  uint32_t p2StarMs      = 5000;
  uint8_t  flags         = 0;      // GD_BLKX_RQF_*
  uint8_t  padByte       = 0x00;
  uint16_t burstCanId    = 0;      // != 0 -> capture (GD_BLKX_RQF_BURST added automatically)
  uint16_t burstExpect   = 0;
  uint16_t burstQuietMs  = 30;
  uint16_t burstMaxFrames= 256;
};

struct GdBlkxIsoResult {
  uint8_t  status       = GD_BLKX_ERR_LINK_LOST;
  uint8_t  nrc          = 0;
  uint16_t pending      = 0;
  uint16_t respLen      = 0;
  uint16_t burstFrames  = 0;
  uint8_t  burstFlags   = 0;
};

// Burst records (GdBlkxCanRec) are delivered to this callback after CRC32 verification.
using GdBlkxBurstFn = void (*)(const GdBlkxCanRec& rec, void* ctx);

bool gdBlkxIsotpRequest(const GdBlkxIsoParams& p, const uint8_t* req, uint16_t reqLen,
                        uint8_t* resp, uint16_t respCap, GdBlkxIsoResult& out,
                        GdBlkxBurstFn burstFn = nullptr, void* burstCtx = nullptr);

// ---- Stage-then-execute jobs (GDJ1 <= 4 KB SRAM, GDJ2 <= 2.0 MB NOR blkx_stage) --------------
class GdjBuilder {
public:
  GdjBuilder(uint8_t* buf, uint16_t cap) : buf_(buf), cap_(cap) {}
  void header(uint8_t bus, uint16_t txId, uint16_t rxId, uint16_t funcId, uint16_t tpMs,
              uint16_t abortSettleMs, uint8_t hdrFlags, uint8_t padByte = 0x00);
  void opIsotp(uint8_t ifFlags, uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs,
               const uint8_t* pdu, uint16_t pduLen);
  void opFuncSf(const uint8_t* data, uint8_t len);
  void opDrain(uint16_t ms);
  void opTp(bool on);
  void opSec27(uint8_t level, uint16_t algo, uint8_t sfFlags);
  void opA5Prog(uint16_t settleMs);
  void opUpload(uint8_t sub, uint16_t chunk, uint32_t addr, uint16_t blobOff, uint16_t len,
                uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs);
  void opCommitPoint();
  void opRestore(uint16_t settleMs);
  void opBurstArm(uint16_t canId, uint16_t expectFrames, uint16_t maxFrames);
  void opBurstWait(uint16_t quietMs, uint16_t maxWaitMs);
  // Blob bytes are appended after the script when finish() is called.
  uint16_t addBlob(const uint8_t* data, uint16_t len);   // returns blob offset
  uint16_t finish();                                     // returns total image length (0 = overflow)
  bool     ok() const { return ok_; }

private:
  void op(uint8_t code, const uint8_t* args, uint16_t len);
  uint8_t*       buf_;
  uint16_t       cap_;
  uint16_t       scriptLen_ = 0;
  const uint8_t* blobs_[4]  = {};
  uint16_t       blobLen_[4] = {};
  uint8_t        blobCount_ = 0;
  uint16_t       blobTotal_ = 0;
  bool           ok_        = true;
};

class Gdj2Builder {
public:
  Gdj2Builder(uint8_t* buf, uint32_t cap) : buf_(buf), cap_(cap) {}
  void header(uint8_t bus, uint16_t txId, uint16_t rxId, uint16_t funcId, uint16_t tpMs,
              uint16_t abortSettleMs, uint8_t hdrFlags, uint16_t minVbatMv = 10700U,
              uint8_t padByte = 0x00U);
  void opIsotp(uint8_t ifFlags, uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs,
               const uint8_t* pdu, uint16_t pduLen);
  void opFuncSf(const uint8_t* data, uint8_t len);
  void opDrain(uint16_t ms);
  void opTp(bool on);
  void opSec27(uint8_t level, uint16_t algo, uint8_t sfFlags, uint16_t altAlgo = 0U);
  void opA5Prog(uint16_t settleMs);
  void opHvwu(uint16_t pulseMs, uint16_t settleMs);
  void opUpload32(uint8_t sub, uint16_t chunk, uint32_t addr, uint32_t blobOff, uint32_t len,
                  uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs);
  void opUpload32NoAddr(uint8_t subLast, uint16_t chunk, uint32_t blobOff, uint32_t len,
                        uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs);
  void opUpload32GbfStream(uint8_t subEvery, uint16_t chunk, uint32_t startWireOff,
                           uint32_t blobOff, uint32_t len,
                           uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs);
  void opVerifyA2(uint16_t p2Ms = 1200U, uint32_t p2StarMs = 5000UL);
  void opCommitPoint();
  void opRestore(uint16_t settleMs);
  uint32_t addBlob32(const uint8_t* data, uint32_t len);
  uint32_t finish32();
  bool     ok() const { return ok_; }

private:
  void op(uint8_t code, const uint8_t* args, uint16_t len);
  uint8_t*       buf_;
  uint32_t       cap_;
  uint32_t       scriptLen_  = 0U;
  const uint8_t* blobs_[8]   = {};
  uint32_t       blobLen_[8] = {};
  uint8_t        blobCount_  = 0U;
  uint32_t       blobTotal_  = 0U;
  bool           ok_         = true;
};

using GdBlkxSeedKeyFn = bool (*)(uint16_t algo, uint8_t level, const uint8_t* seed, uint8_t seedLen,
                                 uint8_t* keyOut, uint8_t& keyLen, void* ctx);

using GdBlkxStageProgressFn = void (*)(uint8_t state, uint8_t step, uint32_t doneBytes,
                                       uint32_t totalBytes, bool linkAlive, const char* msg, void* ctx);

struct GdBlkxJobResult {
  uint8_t  status       = GD_BLKX_ERR_LINK_LOST;
  uint8_t  state        = 0;
  uint8_t  step         = 0;
  uint8_t  failOp       = 0;
  uint8_t  nrc          = 0;
  uint8_t  softNrc      = 0;
  uint8_t  softStatus   = 0;
  bool     committed    = false;
  bool     burstComplete= false;
  uint16_t burstFrames  = 0;
  uint32_t elapsedMs    = 0;
  char     msg[25]      = {};
};

// Uploads (CRC16 per chunk), commits (CRC32), executes, relays $27 keys, waits for completion
// (surviving link drops after the commit point) and pulls the captured burst records.
bool gdBlkxRunJob(uint8_t kind, const uint8_t* img, uint16_t imgLen,
                  GdBlkxSeedKeyFn seedKey, void* seedCtx, uint32_t timeoutMs,
                  GdBlkxJobResult& out, GdBlkxBurstFn burstFn, void* burstCtx,
                  char* err, size_t errCap);

// 32-bit GDJ2 NOR blkx_stage runner (up to 2.0 MB, 8-chunk BLE sliding window, CRC-32 + SHA-256
// verification BEFORE any CAN TX, $27 seed/key relay, and autonomous completion across link drops).
bool gdBlkxRunStageJobV2(uint8_t kind, const uint8_t* img, uint32_t imgLen,
                         bool benchOverride, uint16_t minVbatMv,
                         GdBlkxSeedKeyFn seedKey, void* seedCtx, uint32_t timeoutMs,
                         GdBlkxJobResult& out,
                         GdBlkxStageProgressFn progFn, void* progCtx,
                         char* err, size_t errCap);

// Stages a GDJ2 image over USB-C or BLE 5.0 (8-chunk sliding window) into C6 blkx_stage NOR flash,
// verifies on-chip IEEE CRC-32 + SHA-256 commit == GD_BLKX_OK, and immediately disarms via JOB_ABORT
// with zero CAN traffic (used for live wireless BLE 5.0 endurance & staging self-tests).
bool gdBlkxStageVerifyAndAbortV2(uint8_t kind, const uint8_t* img, uint32_t imgLen,
                                 uint32_t& outElapsedMs, char* err, size_t errCap);

// ---- Windowed $36 stream with hold-alive resume ------------------------------------------------
struct GdBlkxStreamParams {
  uint8_t  bus           = 0;
  uint16_t txId          = 0;
  uint16_t rxId          = 0;
  uint16_t funcId        = 0x101;
  uint8_t  expectSid     = 0x76;
  uint16_t pduMax        = 1030;
  uint16_t p2Ms          = 1500;
  uint32_t p2StarMs      = 15000;
  uint8_t  retries       = 2;
  uint16_t retryBackoffMs= 250;
  uint8_t  tpMode        = 1;       // 0 none, 1 physical [01 3E], 2 functional [FE 01 3E]
  uint16_t tpIntervalMs  = GD_BLKX_HOLD_TP_MS;
  uint32_t holdAliveMaxMs= 600000UL;
  uint8_t  window        = 4;
  uint16_t totalBlocks   = 0;
  uint32_t reconnectWaitMs = 120000UL; // how long the host waits for BLE to come back
};

class GdBlkxStream {
public:
  GdBlkxStream() = default;
  ~GdBlkxStream() { close(true); }
  GdBlkxStream(const GdBlkxStream&) = delete;
  GdBlkxStream& operator=(const GdBlkxStream&) = delete;

  bool    open(const GdBlkxStreamParams& p, char* err, size_t errCap);
  // Queue one complete request PDU; returns once the C6 has CRC-verified and buffered it.
  // Errors from earlier blocks (NRC / timeout) surface here: see failedTag()/nrc().
  uint8_t push(const uint8_t* pdu, uint16_t len, uint32_t tag);
  // Wait until every pushed block has been ECU-acknowledged.
  uint8_t drain(uint32_t timeoutMs);
  void    close(bool stopHoldAlive = true);

  bool     isOpen() const { return open_; }
  uint8_t  nrc() const { return nrc_; }
  uint32_t failedTag() const { return failedTag_; }
  uint16_t ecuAcked() const { return ackedSeq_; }
  uint16_t pushed() const { return static_cast<uint16_t>(nextSeq_ - 1U); }
  uint8_t  linkDrops() const { return linkDrops_; }
  const char* lastError() const { return err_; }
  void setAbortFlag(const volatile bool* f) { abort_ = f; }
  void setWaitHook(void (*fn)(void*), void* ctx) { hook_ = fn; hookCtx_ = ctx; }
  void setProgressFn(void (*fn)(uint16_t acked, void*), void* ctx) { prog_ = fn; progCtx_ = ctx; }

private:
  static constexpr uint8_t kRingSlots = 16;
  struct Slot { uint16_t seq; uint16_t len; uint32_t tag; };
  uint8_t  pump(uint32_t waitMs);          // send / wait for ACKs once
  uint8_t  sendSeq(uint16_t seq);
  bool     query(GdBlkxStrmRsp& r);
  bool     recoverLink();
  uint8_t  applyRsp(const GdBlkxStrmRsp& r);
  Slot*    slotFor(uint16_t seq);
  void     tick();

  GdBlkxStreamParams p_{};
  bool     open_      = false;
  uint8_t  sessId_    = 0;
  uint8_t  window_    = 1;
  uint8_t* ring_      = nullptr;
  Slot     slots_[kRingSlots]{};
  uint16_t nextSeq_   = 1;   // next seq to assign
  uint16_t c6Next_    = 1;   // next seq the C6 expects
  uint16_t ackedSeq_  = 0;   // last ECU-acked seq
  uint8_t  nrc_       = 0;
  uint32_t failedTag_ = 0;
  uint8_t  linkDrops_ = 0;
  uint32_t lastTxMs_  = 0;
  char     err_[64]   = {};
  const volatile bool* abort_ = nullptr;
  void (*hook_)(void*) = nullptr;
  void*  hookCtx_      = nullptr;
  void (*prog_)(uint16_t, void*) = nullptr;
  void*  progCtx_      = nullptr;
};

#endif // GUNKDIAG_GUNKDONG_BLKX_HOST_H_
