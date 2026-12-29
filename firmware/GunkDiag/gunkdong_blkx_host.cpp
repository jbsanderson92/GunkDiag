/*
 * GunkDiag(TM) - BLKX Buffered Block-Transfer Host Client (ESP32-P4 side)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "gunkdong_blkx_host.h"
#include "gunkdong_usb_host.h"
#include "gunkdong_ble_client.h"
#include "flasher/flasher_transport.h"

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr uint8_t  kRequiredFeatures = GD_BLKX_FEAT_ALL;
constexpr uint16_t kMinBleMtu        = 247U;
constexpr uint16_t kRspScratch       = 1200U;   // == GunkDongUsbHost waiter buffer
constexpr uint32_t kLinkWaitMs       = 30000UL;

portMUX_TYPE   s_mux           = portMUX_INITIALIZER_UNLOCKED;
volatile bool  s_verified      = false;
volatile bool  s_verifiedBle   = false;
GdBlkxHelloRsp s_hello         = {};

struct ChunkSink {
  uint8_t*          dst;
  uint32_t          base;
  uint32_t          len;
  uint16_t          chunk;
  uint8_t           bufId;
  volatile uint32_t mask;
  volatile bool     active;
};
ChunkSink s_sink = {};

QueueHandle_t     s_seedQ      = nullptr;   // GdBlkxJobSeedEvt
QueueHandle_t     s_doneQ      = nullptr;   // GdBlkxJobRsp (depth 1, overwrite)
SemaphoreHandle_t s_strmAckSem = nullptr;
GdBlkxStrmRsp     s_lastAck    = {};
SemaphoreHandle_t s_pullMutex  = nullptr;   // one chunk sink at a time
SemaphoreHandle_t s_isoMutex   = nullptr;   // ISO-TP scratch buffers
uint8_t*          s_isoTx      = nullptr;   // GdBlkxIsotpReq + 4128 B
uint8_t*          s_isoRx      = nullptr;   // kRspScratch
uint8_t           s_nextJobId  = 1;
uint8_t           s_nextSessId = 1;

void setErr(char* err, size_t cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void setErr(char* err, size_t cap, const char* fmt, ...) {
  if (!err || cap == 0U) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, cap, fmt, ap);
  va_end(ap);
}

uint8_t* psramAlloc(size_t n) {
  uint8_t* p = static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!p) p = static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_8BIT));
  return p;
}

bool linkUp() {
  return g_dongle.isConnected();
}

bool waitLink(uint32_t maxMs) {
  const uint32_t t0 = millis();
  while (!linkUp()) {
    if ((millis() - t0) >= maxMs) return false;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return true;
}

bool isBleNow() {
  return g_dongle.isBleLinkActive();
}

// MTU-fit chunk so every GD_EVT_BLKX_CHUNK COBS frame is exactly one GATT notification.
uint16_t chunkSize() {
  uint16_t c = 1024U;
  if (isBleNow()) {
    const uint16_t mtu = gunkdongBleClientGetMtu();
    // ATT 3 B + COBS (2 delim + ~2 overhead) + hdr 8 + crc 2 + chunk hdr 12 = ~29 B
    c = (mtu > 64U) ? static_cast<uint16_t>(mtu - 3U - 30U) : 20U;
  }
  if (s_hello.max_chunk != 0U && c > s_hello.max_chunk) c = s_hello.max_chunk;
  if (c < 16U) c = 16U;
  return c;
}

bool rpc(uint8_t cmd, const void* req, uint16_t reqLen, uint8_t expRsp, void* rsp, uint16_t rspCap,
         uint16_t minLen, uint32_t timeoutMs) {
  uint16_t got = 0;
  if (!g_dongle.rpc(cmd, req, reqLen, expRsp, rsp, rspCap, got, timeoutMs)) return false;
  return got >= minLen;   // a 4-byte GD_RSP_STATUS (old dongle FW) never satisfies minLen
}

inline void put16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
inline void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16); p[3] = static_cast<uint8_t>(v >> 24);
}

// ---- Flasher ISO-TP offload (IsoTpFlashTransport::request -> C6-local ISO-TP) ----------------
struct HookPair {
  GunkDongUsbHost::Burst646RxHook fn;
  void*                           ctx;
};

void replayBurstToHook(const GdBlkxCanRec& rec, void* ctx) {
  const HookPair* hp = static_cast<const HookPair*>(ctx);
  if (!hp || !hp->fn) return;
  GunkRawCanFrame f = {};
  f.bus          = rec.bus;
  f.flags        = 0;
  f.dlc          = (rec.dlc > 8U) ? 8U : rec.dlc;
  f.can_id       = rec.can_id;
  f.timestamp_us = rec.ts_us;
  memcpy(f.data, rec.data, 8U);
  hp->fn(f, hp->ctx);
}

bool flashOffload(const FlashTransportConfig& cfg, const uint8_t* req, size_t reqLen,
                  uint8_t* resp, size_t respCap, size_t& respLen, uint32_t p2Ms, uint32_t p2StarMs,
                  uint8_t& outNrc, uint16_t& outPending, FlashReqResult& result) {
  if (!gdBlkxBufferedBleActive()) return false;   // USB / legacy bridge: untouched raw path
  respLen    = 0;
  outNrc     = 0;
  outPending = 0;

  GdBlkxIsoParams ip;
  ip.bus      = (cfg.busId == ICM_BUS_IBUS) ? 1U : 0U;
  ip.txId     = cfg.txId;
  ip.rxId     = cfg.rxId;
  ip.funcId   = cfg.hasFuncId ? cfg.funcId : 0x101U;
  ip.p2Ms     = static_cast<uint16_t>((p2Ms > 60000UL) ? 60000UL : p2Ms);
  ip.p2StarMs = p2StarMs;

  HookPair hp = {};
  g_dongle.getBurst646Hook(hp.fn, hp.ctx);
  if (hp.fn && ip.bus == 0U) {
    ip.burstCanId     = 0x646U;   // CIM 93LC66A dump / flash_read_loader windows
    ip.burstQuietMs   = 30U;
    ip.burstMaxFrames = 256U;
  }

  GdBlkxIsoResult r;
  const uint16_t cap16 = static_cast<uint16_t>((respCap > GD_ISOTP_MAX_LEN) ? GD_ISOTP_MAX_LEN : respCap);
  const bool done = gdBlkxIsotpRequest(ip, req, static_cast<uint16_t>(reqLen), resp, cap16, r,
                                       hp.fn ? replayBurstToHook : nullptr, &hp);
  outNrc     = r.nrc;
  outPending = r.pending;
  respLen    = r.respLen;
  if (!done) {
    result = (r.status == GD_BLKX_ERR_TIMEOUT) ? FLASH_REQ_TIMEOUT : FLASH_REQ_TX_FAIL;
    return true;
  }
  switch (r.status) {
    case GD_BLKX_OK:           result = FLASH_REQ_OK; break;
    case GD_BLKX_ERR_NRC:      result = FLASH_REQ_NRC; break;
    case GD_BLKX_ERR_TIMEOUT:  result = FLASH_REQ_TIMEOUT; break;
    case GD_BLKX_ERR_PROTOCOL: result = FLASH_REQ_PROTOCOL; break;
    case GD_BLKX_ERR_ABORTED:  result = FLASH_REQ_ABORTED; break;
    default:                   result = FLASH_REQ_TX_FAIL; break;
  }
  return true;
}

} // namespace

// =================================================================================================
// Lifecycle
// =================================================================================================
void gdBlkxHostInit() {
  if (!s_seedQ)      s_seedQ      = xQueueCreate(4, sizeof(GdBlkxJobSeedEvt));
  if (!s_doneQ)      s_doneQ      = xQueueCreate(1, sizeof(GdBlkxJobRsp));
  if (!s_strmAckSem) s_strmAckSem = xSemaphoreCreateBinary();
  if (!s_pullMutex)  s_pullMutex  = xSemaphoreCreateMutex();
  if (!s_isoMutex)   s_isoMutex   = xSemaphoreCreateMutex();
  if (!s_isoTx)      s_isoTx      = psramAlloc(sizeof(GdBlkxIsotpReq) + GD_ISOTP_MAX_LEN);
  if (!s_isoRx)      s_isoRx      = psramAlloc(kRspScratch);
  // IsoTpFlashTransport stays wired USB-C only (isFlashTransportReady()); BLKX C6-local ISO-TP serves
  // wireless Quick DTC and other short diagnostic requests over the paired BLE link.
}

void gdBlkxHostInvalidate() {
  s_verified    = false;
  s_verifiedBle = false;
}

bool gdBlkxHostHello(bool isBle) {
  GdBlkxHelloReq rq = {};
  rq.host_ver = GD_BLKX_VERSION;
  rq.link     = isBle ? 1U : 0U;
  rq.link_mtu = isBle ? gunkdongBleClientGetMtu() : 0U;
  rq.phy_2m   = (isBle && gunkdongBleClientIs2MPhy()) ? 1U : 0U;
  GdBlkxHelloRsp rs = {};
  const bool ok = rpc(GD_CMD_BLKX_HELLO, &rq, sizeof(rq), GD_RSP_BLKX_HELLO, &rs, sizeof(rs),
                      sizeof(rs), 600UL) &&
                  rs.ver >= 1U && (rs.features & kRequiredFeatures) == kRequiredFeatures;
  if (ok) {
    portENTER_CRITICAL(&s_mux);
    s_hello = rs;
    portEXIT_CRITICAL(&s_mux);
    Serial.printf("[BLKX] Handshake OK on %s: feat=0x%02X chunk=%u pool=%lu job=%u pdu=%u win=%u vbat=%umV\n",
                  isBle ? "BLE" : "USB", rs.features, rs.max_chunk, static_cast<unsigned long>(rs.buf_pool_bytes),
                  rs.job_max_bytes, rs.strm_pdu_max, rs.strm_window_max, rs.vbat_mv);
  }
  s_verified    = ok;
  s_verifiedBle = ok && isBle;
  return ok;
}

bool gdBlkxHostIsVerified() {
  return s_verified;
}

uint8_t gdBlkxHostFeatures() {
  return s_verified ? s_hello.features : 0U;
}

bool gdBlkxBufferedBleReady(char* err, size_t errCap) {
  if (!isBleNow()) {
    setErr(err, errCap, "BLE LINK NOT ACTIVE");
    return false;
  }
  if (!s_verified || !s_verifiedBle) {
    setErr(err, errCap, "BLKX HANDSHAKE PENDING");
    return false;
  }
  if ((s_hello.features & kRequiredFeatures) != kRequiredFeatures) {
    setErr(err, errCap, "DONGLE FW LACKS BLKX");
    return false;
  }
  const uint16_t mtu = gunkdongBleClientGetMtu();
  if (mtu < kMinBleMtu) {
    setErr(err, errCap, "BLE MTU %u < %u", static_cast<unsigned>(mtu), static_cast<unsigned>(kMinBleMtu));
    return false;
  }
  return true;
}

bool gdBlkxBufferedBleActive() {
  return gdBlkxBufferedBleReady(nullptr, 0);
}

// =================================================================================================
// Link RX dispatch
// =================================================================================================
bool gdBlkxHostOnFrame(uint8_t cmd, uint8_t seq, const uint8_t* pay, uint16_t len) {
  (void)seq;
  switch (cmd) {
    case GD_EVT_BLKX_CHUNK: {
      GdBlkxChunkHdr h = {};
      if (len < sizeof(h)) return true;
      memcpy(&h, pay, sizeof(h));
      const uint8_t* data = pay + sizeof(h);
      if (static_cast<uint32_t>(sizeof(h)) + h.len > len) return true;
      if (!s_sink.active || h.buf_id != s_sink.bufId || !s_sink.dst || s_sink.chunk == 0U) return true;
      if (gunkdong_crc16_ccitt(data, h.len) != h.crc16) return true;          // corrupt -> re-requested
      if (h.offset < s_sink.base || (h.offset + h.len) > (s_sink.base + s_sink.len)) return true;
      const uint32_t rel = h.offset - s_sink.base;
      if ((rel % s_sink.chunk) != 0U) return true;
      const uint32_t idx = rel / s_sink.chunk;
      if (idx >= 32U) return true;
      const uint32_t want = ((s_sink.len - rel) > s_sink.chunk) ? s_sink.chunk : (s_sink.len - rel);
      if (h.len != want) return true;
      memcpy(s_sink.dst + rel, data, h.len);
      portENTER_CRITICAL(&s_mux);
      s_sink.mask = s_sink.mask | (1UL << idx);
      portEXIT_CRITICAL(&s_mux);
      return true;
    }
    case GD_EVT_BLKX_JOB_SEED: {
      if (len >= sizeof(GdBlkxJobSeedEvt) && s_seedQ) {
        GdBlkxJobSeedEvt e = {};
        memcpy(&e, pay, sizeof(e));
        (void)xQueueSend(s_seedQ, &e, 0);
      }
      return true;
    }
    case GD_EVT_BLKX_JOB_DONE: {
      if (len >= sizeof(GdBlkxJobRsp) && s_doneQ) {
        GdBlkxJobRsp r = {};
        memcpy(&r, pay, sizeof(r));
        (void)xQueueOverwrite(s_doneQ, &r);
      }
      return true;
    }
    case GD_EVT_BLKX_STRM_ACK: {
      if (len >= sizeof(GdBlkxStrmRsp)) {
        portENTER_CRITICAL(&s_mux);
        memcpy(&s_lastAck, pay, sizeof(s_lastAck));
        portEXIT_CRITICAL(&s_mux);
        if (s_strmAckSem) xSemaphoreGive(s_strmAckSem);
      }
      return true;
    }
    default:
      return false;
  }
}

// =================================================================================================
// Buffer pull
// =================================================================================================
bool gdBlkxPullBuffer(uint8_t bufId, uint8_t* dst, uint32_t len, uint32_t expectCrc32, char* err, size_t errCap) {
  if (len == 0U) return true;
  if (!dst || bufId == 0U || !s_pullMutex) {
    setErr(err, errCap, "BLKX PULL BAD ARG");
    return false;
  }
  if (xSemaphoreTake(s_pullMutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    setErr(err, errCap, "BLKX PULL BUSY");
    return false;
  }
  const uint16_t chunk  = chunkSize();
  uint8_t        window = isBleNow() ? 8U : 16U;
  if (window > GD_BLKX_PULL_WINDOW_MAX) window = GD_BLKX_PULL_WINDOW_MAX;

  uint32_t offset   = 0U;
  uint8_t  stalls   = 0U;
  uint32_t rspCrc   = 0U;
  bool     haveRsp  = false;
  bool     ok       = true;
  while (offset < len) {
    const uint32_t span   = static_cast<uint32_t>(window) * chunk;
    const uint32_t reqLen = ((len - offset) > span) ? span : (len - offset);
    const uint8_t  n      = static_cast<uint8_t>((reqLen + chunk - 1U) / chunk);

    portENTER_CRITICAL(&s_mux);
    s_sink.dst    = dst + offset;
    s_sink.base   = offset;
    s_sink.len    = reqLen;
    s_sink.chunk  = chunk;
    s_sink.bufId  = bufId;
    s_sink.mask   = 0U;
    s_sink.active = true;
    portEXIT_CRITICAL(&s_mux);

    GdBlkxBufReadReq rq = {};
    rq.buf_id = bufId;
    rq.window = n;
    rq.chunk  = chunk;
    rq.offset = offset;
    rq.len    = reqLen;
    GdBlkxBufReadRsp rs = {};
    const bool rok = rpc(GD_CMD_BLKX_BUF_READ, &rq, sizeof(rq), GD_RSP_BLKX_BUF_READ, &rs, sizeof(rs),
                         sizeof(rs), 1500UL + static_cast<uint32_t>(n) * 80UL);
    portENTER_CRITICAL(&s_mux);
    s_sink.active = false;
    const uint32_t mask = s_sink.mask;
    portEXIT_CRITICAL(&s_mux);

    if (rok) {
      if (rs.status != GD_BLKX_OK) {
        setErr(err, errCap, "C6 BUF %u READ ERR 0x%02X", bufId, rs.status);
        ok = false;
        break;
      }
      if (rs.buf_len < offset + reqLen) {
        setErr(err, errCap, "C6 BUF %u SHORT (%lu<%lu)", bufId, static_cast<unsigned long>(rs.buf_len),
               static_cast<unsigned long>(offset + reqLen));
        ok = false;
        break;
      }
      rspCrc  = rs.buf_crc32;
      haveRsp = true;
    }
    uint8_t k = 0U;
    while (k < n && (mask & (1UL << k))) k++;
    if (k == n) {
      offset += reqLen;   // cumulative ACK
      stalls  = 0U;
    } else {
      offset += static_cast<uint32_t>(k) * chunk;   // resume from first missing / corrupt chunk
      if (k == 0U) {
        if (++stalls > 8U) {
          setErr(err, errCap, "BLKX PULL STALLED @%lu", static_cast<unsigned long>(offset));
          ok = false;
          break;
        }
        if (!linkUp() && !waitLink(kLinkWaitMs)) {
          setErr(err, errCap, "LINK LOST DURING PULL");
          ok = false;
          break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
      } else {
        stalls = 0U;
      }
    }
  }
  xSemaphoreGive(s_pullMutex);
  if (!ok) return false;

  const uint32_t crc  = gunkdong_crc32_ieee(dst, len);
  const uint32_t want = expectCrc32 ? expectCrc32 : (haveRsp ? rspCrc : crc);
  if (crc != want) {
    setErr(err, errCap, "BLKX BUF CRC32 %08lX != %08lX", static_cast<unsigned long>(crc),
           static_cast<unsigned long>(want));
    return false;
  }
  return true;
}

void gdBlkxFreeBuffer(uint8_t bufId) {
  if (bufId == 0U) return;
  GdBlkxBufFreeReq rq = {};
  rq.buf_id = bufId;
  GunkStatusRsp sr = {};
  uint16_t got = 0;
  (void)g_dongle.rpc(GD_CMD_BLKX_BUF_FREE, &rq, sizeof(rq), GD_RSP_STATUS, &sr, sizeof(sr), got, 400UL);
}

// =================================================================================================
// C6-local ISO-TP request
// =================================================================================================
bool gdBlkxIsotpRequest(const GdBlkxIsoParams& p, const uint8_t* req, uint16_t reqLen,
                        uint8_t* resp, uint16_t respCap, GdBlkxIsoResult& out,
                        GdBlkxBurstFn burstFn, void* burstCtx) {
  out = GdBlkxIsoResult();
  if (!req || reqLen == 0U || reqLen > GD_ISOTP_MAX_LEN) {
    out.status = GD_BLKX_ERR_BAD_ARG;
    return false;
  }
  if (!s_isoMutex || !s_isoTx || !s_isoRx) {
    out.status = GD_BLKX_ERR_NO_MEM;
    return false;
  }
  if (xSemaphoreTake(s_isoMutex, pdMS_TO_TICKS(3000)) != pdTRUE) {
    out.status = GD_BLKX_ERR_BUSY;
    return false;
  }
  const uint8_t actBus = (p.bus == 0U) ? GD_ACT_PBUS : GD_ACT_IBUS;
  g_dongle.noteBusActivity(actBus, static_cast<uint32_t>(p.p2Ms) + 600U);

  GdBlkxIsotpReq h = {};
  h.bus                 = p.bus;
  h.flags               = static_cast<uint8_t>(p.flags | (p.burstCanId ? GD_BLKX_RQF_BURST : 0U));
  h.tx_id               = p.txId;
  h.rx_id               = p.rxId;
  h.func_id             = p.funcId;
  h.p2_ms               = p.p2Ms;
  h.p2star_ms           = p.p2StarMs;
  h.pad_byte            = p.padByte;
  h.stmin_floor_x100us  = (p.bus == 0U) ? 15U : 50U;
  h.burst_can_id        = p.burstCanId;
  h.burst_expect_frames = p.burstExpect;
  h.burst_quiet_ms      = p.burstQuietMs;
  h.burst_max_frames    = p.burstMaxFrames;
  h.pdu_len             = reqLen;
  memcpy(s_isoTx, &h, sizeof(h));
  memcpy(s_isoTx + sizeof(h), req, reqLen);

  const bool     noRsp   = (p.flags & GD_BLKX_RQF_NO_RESPONSE) != 0U;
  const uint32_t timeout = noRsp ? 2500UL
                                 : (static_cast<uint32_t>(p.p2Ms) + p.p2StarMs + 3000UL +
                                    static_cast<uint32_t>(reqLen) / 4U);
  uint16_t got = 0;
  const bool ok = g_dongle.rpc(GD_CMD_BLKX_ISOTP_REQ, s_isoTx, static_cast<uint16_t>(sizeof(h) + reqLen),
                               GD_RSP_BLKX_ISOTP, s_isoRx, kRspScratch, got, timeout);
  if (!ok || got < sizeof(GdBlkxIsotpRsp)) {
    xSemaphoreGive(s_isoMutex);
    out.status = linkUp() ? GD_BLKX_ERR_TIMEOUT : GD_BLKX_ERR_LINK_LOST;
    return false;
  }
  GdBlkxIsotpRsp rs = {};
  memcpy(&rs, s_isoRx, sizeof(rs));
  g_dongle.noteBusActivity(actBus, 700U);
  out.status      = rs.status;
  out.nrc         = rs.nrc;
  out.pending     = rs.pending_count;
  out.burstFrames = rs.burst_frames;
  out.burstFlags  = rs.burst_flags;

  uint16_t inl = rs.inline_len;
  if (inl > got - sizeof(rs)) inl = static_cast<uint16_t>(got - sizeof(rs));
  uint16_t copied = (inl > respCap) ? respCap : inl;
  if (resp && copied) memcpy(resp, s_isoRx + sizeof(rs), copied);
  xSemaphoreGive(s_isoMutex);

  bool pullOk = true;
  char perr[48] = {0};
  if (rs.resp_buf_id != 0U) {
    uint8_t* tmp = (rs.resp_len > 0U) ? psramAlloc(rs.resp_len) : nullptr;
    if (tmp && gdBlkxPullBuffer(rs.resp_buf_id, tmp, rs.resp_len, 0U, perr, sizeof(perr))) {
      copied = (rs.resp_len > respCap) ? respCap : rs.resp_len;
      if (resp && copied) memcpy(resp, tmp, copied);
    } else {
      pullOk = false;
    }
    if (tmp) heap_caps_free(tmp);
    gdBlkxFreeBuffer(rs.resp_buf_id);
  }
  out.respLen = copied;

  if (rs.burst_buf_id != 0U) {
    const uint32_t bytes = static_cast<uint32_t>(rs.burst_frames) * sizeof(GdBlkxCanRec);
    uint8_t* tmp = bytes ? psramAlloc(bytes) : nullptr;
    if (bytes == 0U) {
      // nothing captured
    } else if (tmp && gdBlkxPullBuffer(rs.burst_buf_id, tmp, bytes, rs.burst_crc32, perr, sizeof(perr))) {
      if (burstFn) {
        for (uint32_t i = 0; i < rs.burst_frames; ++i) {
          GdBlkxCanRec rec = {};
          memcpy(&rec, tmp + i * sizeof(GdBlkxCanRec), sizeof(rec));
          burstFn(rec, burstCtx);
        }
      }
    } else {
      pullOk = false;
      out.burstFlags = static_cast<uint8_t>(out.burstFlags & ~GD_BLKX_BF_COMPLETE);
    }
    if (tmp) heap_caps_free(tmp);
    gdBlkxFreeBuffer(rs.burst_buf_id);
  }
  if (!pullOk) {
    Serial.printf("[BLKX] ISO-TP 0x%02X buffer pull failed: %s\n", req[0], perr);
  }
  return true;
}

// =================================================================================================
// Job image builder
// =================================================================================================
void GdjBuilder::header(uint8_t bus, uint16_t txId, uint16_t rxId, uint16_t funcId, uint16_t tpMs,
                        uint16_t abortSettleMs, uint8_t hdrFlags, uint8_t padByte) {
  if (!buf_ || cap_ < sizeof(GdBlkxJobImgHdr)) { ok_ = false; return; }
  GdBlkxJobImgHdr h = {};
  h.magic           = GD_BLKX_JOB_MAGIC;
  h.bus             = bus;
  h.flags           = hdrFlags;
  h.tx_id           = txId;
  h.rx_id           = rxId;
  h.func_id         = funcId;
  h.tp_interval_ms  = tpMs;
  h.abort_settle_ms = abortSettleMs;
  h.pad_byte        = padByte;
  memcpy(buf_, &h, sizeof(h));
  scriptLen_ = 0U;
}

void GdjBuilder::op(uint8_t code, const uint8_t* args, uint16_t len) {
  const uint32_t at = sizeof(GdBlkxJobImgHdr) + scriptLen_;
  if (!ok_ || at + 3U + len > cap_) { ok_ = false; return; }
  buf_[at] = code;
  put16(&buf_[at + 1U], len);
  if (len && args) memcpy(&buf_[at + 3U], args, len);
  scriptLen_ = static_cast<uint16_t>(scriptLen_ + 3U + len);
}

void GdjBuilder::opIsotp(uint8_t ifFlags, uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs,
                         const uint8_t* pdu, uint16_t pduLen) {
  const uint32_t at = sizeof(GdBlkxJobImgHdr) + scriptLen_;
  const uint16_t len = static_cast<uint16_t>(8U + pduLen);
  if (!ok_ || !pdu || at + 3U + len > cap_) { ok_ = false; return; }
  uint8_t* a = &buf_[at + 3U];
  a[0] = ifFlags;
  a[1] = expectSid;
  put16(&a[2], p2Ms);
  put32(&a[4], p2StarMs);
  memcpy(&a[8], pdu, pduLen);
  buf_[at] = GDJ_OP_ISOTP;
  put16(&buf_[at + 1U], len);
  scriptLen_ = static_cast<uint16_t>(scriptLen_ + 3U + len);
}

void GdjBuilder::opFuncSf(const uint8_t* data, uint8_t len) { op(GDJ_OP_FUNC_SF, data, (len > 6U) ? 6U : len); }

void GdjBuilder::opDrain(uint16_t ms) { uint8_t a[2]; put16(a, ms); op(GDJ_OP_DRAIN, a, 2U); }

void GdjBuilder::opTp(bool on) { const uint8_t a = on ? 1U : 0U; op(GDJ_OP_TP, &a, 1U); }

void GdjBuilder::opSec27(uint8_t level, uint16_t algo, uint8_t sfFlags) {
  uint8_t a[4] = { level, 0, 0, sfFlags };
  put16(&a[1], algo);
  op(GDJ_OP_SEC27, a, 4U);
}

void GdjBuilder::opA5Prog(uint16_t settleMs) { uint8_t a[2]; put16(a, settleMs); op(GDJ_OP_A5_PROG, a, 2U); }

void GdjBuilder::opUpload(uint8_t sub, uint16_t chunk, uint32_t addr, uint16_t blobOff, uint16_t len,
                          uint8_t expectSid, uint16_t p2Ms, uint32_t p2StarMs) {
  uint8_t a[18];
  a[0] = sub;
  put16(&a[1], chunk);
  put32(&a[3], addr);
  put16(&a[7], blobOff);
  put16(&a[9], len);
  a[11] = expectSid;
  put16(&a[12], p2Ms);
  put32(&a[14], p2StarMs);
  op(GDJ_OP_UPLOAD, a, sizeof(a));
}

void GdjBuilder::opCommitPoint() { op(GDJ_OP_COMMIT_POINT, nullptr, 0U); }

void GdjBuilder::opRestore(uint16_t settleMs) { uint8_t a[2]; put16(a, settleMs); op(GDJ_OP_RESTORE, a, 2U); }

void GdjBuilder::opBurstArm(uint16_t canId, uint16_t expectFrames, uint16_t maxFrames) {
  uint8_t a[6];
  put16(&a[0], canId);
  put16(&a[2], expectFrames);
  put16(&a[4], maxFrames);
  op(GDJ_OP_BURST_ARM, a, sizeof(a));
}

void GdjBuilder::opBurstWait(uint16_t quietMs, uint16_t maxWaitMs) {
  uint8_t a[4];
  put16(&a[0], quietMs);
  put16(&a[2], maxWaitMs);
  op(GDJ_OP_BURST_WAIT, a, sizeof(a));
}

uint16_t GdjBuilder::addBlob(const uint8_t* data, uint16_t len) {
  if (!data || blobCount_ >= 4U) { ok_ = false; return 0U; }
  const uint16_t off = blobTotal_;
  blobs_[blobCount_]   = data;
  blobLen_[blobCount_] = len;
  blobCount_++;
  blobTotal_ = static_cast<uint16_t>(blobTotal_ + len);
  return off;
}

uint16_t GdjBuilder::finish() {
  op(GDJ_OP_END, nullptr, 0U);
  const uint32_t blobAt = sizeof(GdBlkxJobImgHdr) + scriptLen_;
  if (!ok_ || blobAt + blobTotal_ > cap_) { ok_ = false; return 0U; }
  uint32_t at = blobAt;
  for (uint8_t i = 0; i < blobCount_; ++i) {
    memcpy(&buf_[at], blobs_[i], blobLen_[i]);
    at += blobLen_[i];
  }
  GdBlkxJobImgHdr h = {};
  memcpy(&h, buf_, sizeof(h));
  h.script_len = scriptLen_;
  h.blob_len   = blobTotal_;
  memcpy(buf_, &h, sizeof(h));
  return static_cast<uint16_t>(at);
}

// =================================================================================================
// Stage-then-execute job runner
// =================================================================================================
bool gdBlkxRunJob(uint8_t kind, const uint8_t* img, uint16_t imgLen,
                  GdBlkxSeedKeyFn seedKey, void* seedCtx, uint32_t timeoutMs,
                  GdBlkxJobResult& out, GdBlkxBurstFn burstFn, void* burstCtx,
                  char* err, size_t errCap) {
  out = GdBlkxJobResult();
  const uint16_t jobMax = s_hello.job_max_bytes ? s_hello.job_max_bytes : GD_BLKX_JOB_MAX_BYTES;
  if (!img || imgLen < sizeof(GdBlkxJobImgHdr) || imgLen > jobMax) {
    setErr(err, errCap, "BLKX JOB SIZE %u INVALID", static_cast<unsigned>(imgLen));
    return false;
  }
  if (!s_seedQ || !s_doneQ) {
    setErr(err, errCap, "BLKX NOT INITIALISED");
    return false;
  }
  uint8_t jobId = s_nextJobId++;
  if (jobId == 0U) jobId = s_nextJobId++;
  const uint32_t crc = gunkdong_crc32_ieee(img, imgLen);
  const uint32_t t0  = millis();
  GdBlkxJobRsp   rs  = {};

  // ---- 1. Stage with per-chunk CRC16 ACKs (restart from BEGIN on any link loss) --------------
  bool staged = false;
  for (uint8_t attempt = 0; attempt < 3U && !staged; ++attempt) {
    if (!linkUp() && !waitLink(kLinkWaitMs)) break;
    xQueueReset(s_seedQ);
    xQueueReset(s_doneQ);
    GdBlkxJobBeginReq b = {};
    b.job_id         = jobId;
    b.kind           = kind;
    b.total_len      = imgLen;
    b.crc32          = crc;
    b.key_timeout_ms = 4000U;
    if (!rpc(GD_CMD_BLKX_JOB_BEGIN, &b, sizeof(b), GD_RSP_BLKX_JOB, &rs, sizeof(rs), sizeof(rs), 800UL) ||
        rs.status != GD_BLKX_OK) {
      setErr(err, errCap, "JOB BEGIN REJECTED (0x%02X)", rs.status);
      continue;
    }
    uint16_t chunk = chunkSize();
    if (chunk > 480U) chunk = 480U;
    uint8_t  pkt[sizeof(GdBlkxJobDataHdr) + 480U];
    uint16_t off = 0U;
    bool     linkFail = false;
    while (off < imgLen) {
      const uint16_t n = ((imgLen - off) > chunk) ? chunk : static_cast<uint16_t>(imgLen - off);
      GdBlkxJobDataHdr dh = {};
      dh.job_id = jobId;
      dh.offset = off;
      dh.len    = n;
      dh.crc16  = gunkdong_crc16_ccitt(img + off, n);
      memcpy(pkt, &dh, sizeof(dh));
      memcpy(pkt + sizeof(dh), img + off, n);
      bool acked = false;
      for (uint8_t r = 0; r < 5U && !acked; ++r) {
        if (rpc(GD_CMD_BLKX_JOB_DATA, pkt, static_cast<uint16_t>(sizeof(dh) + n), GD_RSP_BLKX_JOB,
                &rs, sizeof(rs), sizeof(rs), 800UL)) {
          if (rs.status == GD_BLKX_OK && rs.staged_bytes == static_cast<uint16_t>(off + n)) acked = true;
          else if (rs.status != GD_BLKX_ERR_CRC) break;          // hard reject
        } else if (!linkUp()) {
          linkFail = true;
          break;
        }
      }
      if (!acked) break;
      off = static_cast<uint16_t>(off + n);
    }
    if (off != imgLen) {
      setErr(err, errCap, linkFail ? "LINK LOST WHILE STAGING JOB" : "JOB STAGE NAK @%u (0x%02X)",
             static_cast<unsigned>(off), rs.status);
      continue;
    }
    GdBlkxJobCtlReq c = {};
    c.job_id = jobId;
    if (!rpc(GD_CMD_BLKX_JOB_COMMIT, &c, sizeof(c), GD_RSP_BLKX_JOB, &rs, sizeof(rs), sizeof(rs), 1200UL) ||
        rs.status != GD_BLKX_OK || rs.state != GD_BLKX_JS_VERIFIED || rs.crc32 != crc) {
      setErr(err, errCap, "JOB VERIFY FAIL (0x%02X %.16s)", rs.status, rs.msg);
      continue;
    }
    staged = true;
  }
  if (!staged) return false;

  // ---- 2. Execute (no CAN traffic happened before this point) ---------------------------------
  GdBlkxJobCtlReq c = {};
  c.job_id = jobId;
  if (!rpc(GD_CMD_BLKX_JOB_EXEC, &c, sizeof(c), GD_RSP_BLKX_JOB, &rs, sizeof(rs), sizeof(rs), 1000UL) ||
      rs.status != GD_BLKX_OK) {
    setErr(err, errCap, "JOB EXEC REJECTED (0x%02X)", rs.status);
    return false;
  }

  // ---- 3. Supervise: relay keys, poll, survive link drops -------------------------------------
  GdBlkxJobRsp final = {};
  bool     haveFinal = false;
  uint32_t lastPoll  = millis();
  uint8_t  lastSeedStep = 0xFFU;
  while (!haveFinal) {
    if ((millis() - t0) > timeoutMs) {
      setErr(err, errCap, "JOB TIMEOUT (%lus)", static_cast<unsigned long>(timeoutMs / 1000UL));
      return false;
    }
    if (xQueueReceive(s_doneQ, &final, pdMS_TO_TICKS(50)) == pdTRUE && final.job_id == jobId) {
      haveFinal = true;
      break;
    }
    GdBlkxJobSeedEvt se = {};
    if (xQueueReceive(s_seedQ, &se, 0) == pdTRUE && se.job_id == jobId) {
      GdBlkxJobKeyReq kr = {};
      kr.job_id = jobId;
      kr.step   = se.step;
      uint8_t klen = 0U;
      const bool kok = seedKey && seedKey(se.algo, se.level, se.seed, se.seed_len, kr.key, klen, seedCtx) &&
                       klen > 0U && klen <= sizeof(kr.key);
      kr.status  = kok ? 0U : 1U;
      kr.key_len = kok ? klen : 0U;
      if (se.step != lastSeedStep) {
        Serial.printf("[BLKX] Job %u step %u: relayed $27 key (algo 0x%04X) %s\n", jobId, se.step, se.algo,
                      kok ? "OK" : "UNAVAILABLE");
        lastSeedStep = se.step;
      }
      for (uint8_t r = 0; r < 3U; ++r) {
        if (rpc(GD_CMD_BLKX_JOB_KEY, &kr, sizeof(kr), GD_RSP_BLKX_JOB, &rs, sizeof(rs), sizeof(rs), 800UL)) break;
      }
    }
    if ((millis() - lastPoll) >= 700UL) {
      lastPoll = millis();
      if (rpc(GD_CMD_BLKX_JOB_QUERY, &c, sizeof(c), GD_RSP_BLKX_JOB, &rs, sizeof(rs), sizeof(rs), 800UL) &&
          rs.job_id == jobId &&
          (rs.state == GD_BLKX_JS_DONE_OK || rs.state == GD_BLKX_JS_FAILED)) {
        final     = rs;
        haveFinal = true;
      }
      // rpc failure while BLE is down: the C6 continues autonomously after COMMIT_POINT; keep polling.
    }
  }

  out.status        = final.status;
  out.state         = final.state;
  out.step          = final.step;
  out.failOp        = final.fail_op;
  out.nrc           = final.nrc;
  out.softNrc       = final.soft_nrc;
  out.softStatus    = final.soft_status;
  out.committed     = (final.flags & 0x01U) != 0U;
  out.burstComplete = (final.flags & 0x02U) != 0U;
  out.burstFrames   = final.result_frames;
  out.elapsedMs     = millis() - t0;
  memcpy(out.msg, final.msg, sizeof(final.msg));
  out.msg[sizeof(out.msg) - 1U] = '\0';

  if (final.result_buf_id != 0U && final.result_len > 0U) {
    uint8_t* tmp = psramAlloc(final.result_len);
    char perr[48] = {0};
    if (tmp && gdBlkxPullBuffer(final.result_buf_id, tmp, final.result_len, final.crc32, perr, sizeof(perr))) {
      if (burstFn) {
        const uint32_t nrec = final.result_len / sizeof(GdBlkxCanRec);
        for (uint32_t i = 0; i < nrec; ++i) {
          GdBlkxCanRec rec = {};
          memcpy(&rec, tmp + i * sizeof(GdBlkxCanRec), sizeof(rec));
          burstFn(rec, burstCtx);
        }
      }
    } else {
      out.burstComplete = false;
      setErr(err, errCap, "RESULT PULL: %s", perr);
    }
    if (tmp) heap_caps_free(tmp);
    gdBlkxFreeBuffer(final.result_buf_id);
  }
  if (final.state != GD_BLKX_JS_DONE_OK) {
    setErr(err, errCap, "C6 JOB STEP %u FAIL 0x%02X NRC %02X %.14s", final.step, final.status, final.nrc, final.msg);
    return false;
  }
  return true;
}

// =================================================================================================
// Windowed $36 stream
// =================================================================================================
bool GdBlkxStream::open(const GdBlkxStreamParams& p, char* err, size_t errCap) {
  close(true);
  if (!s_verified) {
    setErr(err, errCap, "BLKX NOT VERIFIED");
    return false;
  }
  p_ = p;
  const uint16_t pduMaxC6 = s_hello.strm_pdu_max ? s_hello.strm_pdu_max : GD_BLKX_STRM_PDU_MAX;
  if (p_.pduMax > pduMaxC6) p_.pduMax = pduMaxC6;
  uint8_t win = p_.window ? p_.window : 1U;
  if (s_hello.strm_window_max && win > s_hello.strm_window_max) win = s_hello.strm_window_max;
  if (win > kRingSlots - 4U) win = kRingSlots - 4U;

  ring_ = psramAlloc(static_cast<size_t>(kRingSlots) * p_.pduMax + sizeof(GdBlkxStrmDataHdr) + p_.pduMax);
  if (!ring_) {
    setErr(err, errCap, "STREAM RING ALLOC FAIL");
    return false;
  }
  sessId_ = s_nextSessId++;
  if (sessId_ == 0U) sessId_ = s_nextSessId++;

  GdBlkxStrmOpenReq rq = {};
  rq.sess_id           = sessId_;
  rq.bus               = p_.bus;
  rq.tx_id             = p_.txId;
  rq.rx_id             = p_.rxId;
  rq.func_id           = p_.funcId;
  rq.window            = win;
  rq.expect_sid        = p_.expectSid;
  rq.pdu_max           = p_.pduMax;
  rq.p2_ms             = p_.p2Ms;
  rq.p2star_ms         = p_.p2StarMs;
  rq.retries           = p_.retries;
  rq.tp_mode           = p_.tpMode;
  rq.tp_interval_ms    = p_.tpIntervalMs;
  rq.hold_alive_max_ms = p_.holdAliveMaxMs;
  rq.retry_backoff_ms  = p_.retryBackoffMs;
  rq.total_blocks      = p_.totalBlocks;
  GdBlkxStrmRsp rs = {};
  if (!rpc(GD_CMD_BLKX_STRM_OPEN, &rq, sizeof(rq), GD_RSP_BLKX_STRM, &rs, sizeof(rs), sizeof(rs), 1000UL) ||
      rs.status != GD_BLKX_OK) {
    heap_caps_free(ring_);
    ring_ = nullptr;
    setErr(err, errCap, "STREAM OPEN REJECTED (0x%02X)", rs.status);
    return false;
  }
  window_    = rs.window ? rs.window : win;
  nextSeq_   = 1U;
  c6Next_    = rs.next_expected_seq ? rs.next_expected_seq : 1U;
  ackedSeq_  = rs.last_ecu_acked_seq;
  nrc_       = 0U;
  failedTag_ = 0U;
  linkDrops_ = 0U;
  err_[0]    = '\0';
  lastTxMs_  = millis();
  if (s_strmAckSem) (void)xSemaphoreTake(s_strmAckSem, 0);
  open_ = true;
  return true;
}

GdBlkxStream::Slot* GdBlkxStream::slotFor(uint16_t seq) {
  Slot& s = slots_[seq % kRingSlots];
  return (s.seq == seq) ? &s : nullptr;
}

void GdBlkxStream::tick() {
  if (hook_) hook_(hookCtx_);
}

bool GdBlkxStream::query(GdBlkxStrmRsp& r) {
  GdBlkxStrmCtlReq q = {};
  q.sess_id = sessId_;
  const bool ok = rpc(GD_CMD_BLKX_STRM_QUERY, &q, sizeof(q), GD_RSP_BLKX_STRM, &r, sizeof(r), sizeof(r), 800UL);
  if (ok) lastTxMs_ = millis();
  return ok;
}

uint8_t GdBlkxStream::applyRsp(const GdBlkxStrmRsp& r) {
  if (r.sess_id != sessId_) return GD_BLKX_OK;
  if (r.state == GD_BLKX_SS_CLOSED || r.state == GD_BLKX_SS_IDLE) {
    snprintf(err_, sizeof(err_), "C6 STREAM SESSION LOST (state %u)", r.state);
    return GD_BLKX_ERR_STATE;
  }
  if (static_cast<int16_t>(r.last_ecu_acked_seq - ackedSeq_) > 0) {
    ackedSeq_ = r.last_ecu_acked_seq;
    if (prog_) prog_(ackedSeq_, progCtx_);
  }
  uint16_t nx = r.next_expected_seq;
  if (static_cast<int16_t>(nx - static_cast<uint16_t>(ackedSeq_ + 1U)) < 0) nx = static_cast<uint16_t>(ackedSeq_ + 1U);
  c6Next_ = nx;
  if (r.state == GD_BLKX_SS_FAULT) {
    nrc_ = r.nrc;
    const Slot* s = slotFor(r.failed_seq);
    failedTag_ = s ? s->tag : 0U;
    snprintf(err_, sizeof(err_), "BLOCK %u FAILED (0x%02X NRC %02X)", r.failed_seq, r.last_result, r.nrc);
    return (r.last_result == GD_BLKX_OK) ? GD_BLKX_ERR_PROTOCOL : r.last_result;
  }
  return GD_BLKX_OK;
}

bool GdBlkxStream::recoverLink() {
  linkDrops_++;
  Serial.printf("[BLKX] Stream link lost (drop #%u) - C6 holding ECU session with $3E; waiting to resume\n",
                linkDrops_);
  const uint32_t t0 = millis();
  while ((millis() - t0) < p_.reconnectWaitMs) {
    if (abort_ && *abort_) return false;
    tick();
    if (linkUp()) {
      GdBlkxStrmRsp r = {};
      if (query(r)) {
        const uint8_t st = applyRsp(r);
        Serial.printf("[BLKX] Resumed: ECU acked #%u, C6 expects #%u, state %u, $3E held %lu/%lu\n",
                      ackedSeq_, c6Next_, r.state, static_cast<unsigned long>(r.tp_sent),
                      static_cast<unsigned long>(r.tp_acked));
        return st == GD_BLKX_OK;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  snprintf(err_, sizeof(err_), "LINK LOST > %lus (C6 HOLDING SESSION)",
           static_cast<unsigned long>(p_.reconnectWaitMs / 1000UL));
  return false;
}

uint8_t GdBlkxStream::sendSeq(uint16_t seq) {
  Slot* s = slotFor(seq);
  if (!s) {
    snprintf(err_, sizeof(err_), "BLOCK %u NOT IN HOST RING", seq);
    return GD_BLKX_ERR_STATE;
  }
  uint8_t* tx = ring_ + static_cast<size_t>(kRingSlots) * p_.pduMax;
  const uint8_t* pdu = ring_ + static_cast<size_t>(seq % kRingSlots) * p_.pduMax;
  GdBlkxStrmDataHdr h = {};
  h.sess_id = sessId_;
  h.seq     = seq;
  h.pdu_len = s->len;
  h.crc16   = gunkdong_crc16_ccitt(pdu, s->len);
  memcpy(tx, &h, sizeof(h));
  memcpy(tx + sizeof(h), pdu, s->len);
  GdBlkxStrmRsp r = {};
  const bool ok = rpc(GD_CMD_BLKX_STRM_DATA, tx, static_cast<uint16_t>(sizeof(h) + s->len), GD_RSP_BLKX_STRM,
                      &r, sizeof(r), sizeof(r), 1500UL + s->len / 32U);
  if (!ok) {
    if (linkUp()) return GD_BLKX_OK;               // lost ACK: next pump re-syncs via c6Next_/query
    return recoverLink() ? GD_BLKX_OK : GD_BLKX_ERR_LINK_LOST;
  }
  lastTxMs_ = millis();
  const uint8_t st = applyRsp(r);
  if (st != GD_BLKX_OK) return st;
  if (r.status == GD_BLKX_ERR_BUSY) vTaskDelay(pdMS_TO_TICKS(10));
  // GD_BLKX_ERR_CRC / ERR_SEQ: c6Next_ already re-synced; the block is simply resent.
  return GD_BLKX_OK;
}

uint8_t GdBlkxStream::pump(uint32_t waitMs) {
  tick();
  if (abort_ && *abort_) {
    snprintf(err_, sizeof(err_), "ABORTED BY USER");
    return GD_BLKX_ERR_ABORTED;
  }
  const uint16_t outstanding = static_cast<uint16_t>((c6Next_ - 1U) - ackedSeq_);
  if (static_cast<int16_t>(nextSeq_ - c6Next_) > 0 && outstanding < window_) {
    return sendSeq(c6Next_);
  }
  if (s_strmAckSem && xSemaphoreTake(s_strmAckSem, pdMS_TO_TICKS(waitMs)) == pdTRUE) {
    GdBlkxStrmRsp r = {};
    portENTER_CRITICAL(&s_mux);
    memcpy(&r, &s_lastAck, sizeof(r));
    portEXIT_CRITICAL(&s_mux);
    const uint8_t st = applyRsp(r);
    if (st != GD_BLKX_OK) return st;
  }
  if ((millis() - lastTxMs_) >= 250UL) {        // also keeps the C6 host-silence timer fresh
    GdBlkxStrmRsp r = {};
    if (query(r)) return applyRsp(r);
    if (!linkUp()) return recoverLink() ? GD_BLKX_OK : GD_BLKX_ERR_LINK_LOST;
  }
  return GD_BLKX_OK;
}

uint8_t GdBlkxStream::push(const uint8_t* pdu, uint16_t len, uint32_t tag) {
  if (!open_ || !ring_) return GD_BLKX_ERR_STATE;
  if (!pdu || len == 0U || len > p_.pduMax) return GD_BLKX_ERR_BAD_ARG;
  g_dongle.noteBusActivity((p_.bus == 0U) ? GD_ACT_PBUS : GD_ACT_IBUS, 1500U);
  while (static_cast<uint16_t>((nextSeq_ - 1U) - ackedSeq_) >= (kRingSlots - 1U)) {
    const uint8_t st = pump(50U);
    if (st != GD_BLKX_OK) return st;
  }
  const uint16_t seq = nextSeq_;
  Slot& s = slots_[seq % kRingSlots];
  s.seq = seq;
  s.len = len;
  s.tag = tag;
  memcpy(ring_ + static_cast<size_t>(seq % kRingSlots) * p_.pduMax, pdu, len);
  nextSeq_ = static_cast<uint16_t>(nextSeq_ + 1U);
  while (static_cast<int16_t>(c6Next_ - seq) <= 0) {   // until the C6 has verified + buffered it
    const uint8_t st = pump(50U);
    if (st != GD_BLKX_OK) return st;
  }
  return GD_BLKX_OK;
}

uint8_t GdBlkxStream::drain(uint32_t timeoutMs) {
  if (!open_) return GD_BLKX_ERR_STATE;
  const uint32_t t0 = millis();
  while (ackedSeq_ != static_cast<uint16_t>(nextSeq_ - 1U)) {
    if ((millis() - t0) > timeoutMs) {
      snprintf(err_, sizeof(err_), "DRAIN TIMEOUT (%u/%u ACKED)", ackedSeq_, static_cast<unsigned>(nextSeq_ - 1U));
      return GD_BLKX_ERR_TIMEOUT;
    }
    const uint8_t st = pump(100U);
    if (st != GD_BLKX_OK) return st;
  }
  return GD_BLKX_OK;
}

void GdBlkxStream::close(bool stopHoldAlive) {
  if (open_) {
    GdBlkxStrmCtlReq q = {};
    q.sess_id = sessId_;
    q.flags   = stopHoldAlive ? 0x01U : 0x00U;
    GdBlkxStrmRsp r = {};
    (void)rpc(GD_CMD_BLKX_STRM_CLOSE, &q, sizeof(q), GD_RSP_BLKX_STRM, &r, sizeof(r), sizeof(r), 800UL);
  }
  open_ = false;
  if (ring_) {
    heap_caps_free(ring_);
    ring_ = nullptr;
  }
}
