/*
 * GunkDiag(TM) - Silent Core-0 BLE 5.0 Client for GunkDong(TM) (Lifetime 1-to-1 Pairing)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Hard rules enforced here:
 *   1. BLE runs only in the normal main shell (gunkdongBleClientEarlyHeapReserve() +
 *      gunkdongBleClientStartShell() from GunkDiag.ino). boot_handoff standalone apps, Tech 2,
 *      Games and USB MSC never touch esp_hosted / NimBLE.
 *   2. Stock rev3.x Waveshare C6 co-processor firmware does not answer Req_GetCoprocessorFwVersion
 *      (RPC 0x15e); hostedGetSlaveVersion / esp_hosted_get_coprocessor_fwversion() is NEVER called.
 *   3. Unpaired: never auto-connect to random dongles. Paired: EHM-202-safe passive scan bursts
 *      (800 ms) for the saved "peer" only; onResult() stops the scan the instant it is seen.
 *   4. Zero background toasts. Only user-initiated picker / bind / unpair results reach the UI.
 *   5. Core 0 Task_BleWorker exclusively owns BLEScan::stop(), BLEClient::disconnect(), and
 *      BLEClient destruction (delete c) — Core 1 UI setters NEVER touch BLEClient / BLEScan directly.
 */
#include "gunkdong_ble_client.h"
#include "gunkdong_usb_host.h"
#include "gunkdong_cobs_proto.h"
#include "board_hal.h"
#include <Preferences.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#if defined(SOC_BLE_SUPPORTED) || defined(CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE)
  #include <BLEDevice.h>
  #include <BLEClient.h>
  #include <BLEScan.h>
  #include <BLEAdvertisedDevice.h>
  #include <BLESecurity.h>
  #if defined(CONFIG_NIMBLE_ENABLED)
    #include <host/ble_hs.h>
    #include <host/ble_gap.h>
    #include <host/ble_gatt.h>
  #endif
  #define GD_P4_BLE_OK 1
#else
  #define GD_P4_BLE_OK 0
#endif

#include <atomic>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace {

// ---- Tunables -----------------------------------------------------------------------------------
constexpr uint32_t    kWorkerStackBytes   = 16384U;
constexpr uint32_t    kRxDrainStackBytes  = 8192U;
constexpr UBaseType_t kRxDrainPrio        = 15;
constexpr size_t      kBleRxRingCap       = 32768U;   // 32 KB lock-free SPSC notification RX ring (power of 2)
constexpr size_t      kBleRxRingMask      = kBleRxRingCap - 1U;
constexpr UBaseType_t kWorkerPrio         = 5;
constexpr BaseType_t  kWorkerCore         = 0;
constexpr size_t      kMinFreeInternal    = 64U * 1024U;
constexpr size_t      kMinLargestDmaBlock = 16U * 1024U;
constexpr uint32_t    kInitWatchdogMs     = 15000UL;
constexpr uint32_t    kHostSyncWaitMs     = 1500UL;   // wait up to 1.5 s for ble_hs_synced() after BLEDevice::init
constexpr uint32_t    kShellSettleMs      = 80UL;     // fast boot settle before esp_hosted BLE bring-up
constexpr uint32_t    kPostScanSettleMs   = 80UL;     // 80 ms esp_hosted SDIO settle after scan->stop() before connect()
constexpr uint32_t    kPostDiscSettleMs   = 220UL;    // 220 ms link teardown settle (C6 re-advertises in 150 ms)
constexpr uint32_t    kForceResetSettleMs = 260UL;    // settle after HELLO_FAIL_6X / retry recovery
constexpr uint32_t    kConnectTimeoutMs   = 3500UL;   // fast 3.5 s GAP+MTU connect timeout (never 30 s!)
constexpr uint32_t    kMtuNegotiateWaitMs = 350UL;    // 350 ms ATT MTU >= 247 negotiation window (non-aborting)
constexpr uint32_t    kPassiveBurstMs     = 700UL;
constexpr uint32_t    kPickerScanSecs     = 2UL;
constexpr uint32_t    kIdlePollMs         = 1000UL;
constexpr size_t      kBleSdLogMaxBytes   = 65536U;   // 64 KB cap/rotation for /BLE_LOG.TXT when SD is mounted
constexpr size_t      kBleSdRingCap       = 4096U;
constexpr uint16_t    kWantMtu            = 517U;
constexpr uint16_t    kMinGoodMtu         = 247U;
constexpr uint8_t     kHciPhy2M           = 2U;

constexpr uint32_t kCmdPickerScan = (1UL << 0);
constexpr uint32_t kCmdBind       = (1UL << 1);
constexpr uint32_t kCmdDisconnect = (1UL << 2);
constexpr uint32_t kCmdUnpair     = (1UL << 3);
constexpr uint32_t kCmdKick       = (1UL << 4);

enum GdBleStage : uint32_t {
  ST_IDLE = 0,
  ST_PRECHECK,
  ST_HOSTED_INIT,
  ST_SYNCED,
  ST_SCANNING,
  ST_CONNECTING,
  ST_LINK_TUNE,
  ST_GATT_DISCOVERY,
  ST_CONNECTED,
  ST_FAILED,
  ST_COUNT
};

const char* stageName(uint32_t st) {
  static const char* const kNames[ST_COUNT] = {
    "IDLE", "PRECHECK", "HOSTED_INIT", "SYNCED", "SCANNING",
    "CONNECTING", "LINK_TUNE", "GATT_DISCOVERY", "CONNECTED", "FAILED"
  };
  return (st < ST_COUNT) ? kNames[st] : "?";
}

uint32_t nonzeroMs(uint32_t v) {
  return (v != 0U) ? v : 1U;
}

// ---- Timestamped [P4-BLE +Xms] Serial + Safe Mounted-Only /BLE_LOG.TXT Ring ---------------------
portMUX_TYPE      s_sdLogMux               = portMUX_INITIALIZER_UNLOCKED;
char*             s_sdLogRing              = nullptr;
char*             s_sdFlushChunk           = nullptr;
constexpr size_t  kBleFlushChunkCap        = 1024U;
size_t            s_sdLogLen               = 0U;
volatile uint16_t s_lastGapDiscReason      = 0U;

void p4BleLogf(const char* fmt, ...) {
  char body[192];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(body, sizeof(body), fmt, ap);
  va_end(ap);

  char line[232];
  const int n = snprintf(line, sizeof(line), "[P4-BLE +%lums] %s\n",
                         static_cast<unsigned long>(millis()), body);
  if (n <= 0) return;
  const size_t len = (static_cast<size_t>(n) < sizeof(line)) ? static_cast<size_t>(n) : (sizeof(line) - 1U);
  Serial.write(reinterpret_cast<const uint8_t*>(line), len);

  // Buffer for deferred /BLE_LOG.TXT flush ONLY if MicroSD is ALREADY mounted (zero SDMMC probing!)
  if (boardHalSdMounted() && s_sdLogRing != nullptr) {
    portENTER_CRITICAL(&s_sdLogMux);
    if ((s_sdLogLen + len) < kBleSdRingCap) {
      memcpy(&s_sdLogRing[s_sdLogLen], line, len);
      s_sdLogLen += len;
    }
    portEXIT_CRITICAL(&s_sdLogMux);
  }
}

// Flushes buffered [P4-BLE] lines to /BLE_LOG.TXT ONLY when MicroSD is already mounted and no
// active scan/connect burst is in flight on esp_hosted SDIO Slot 1. NEVER calls SD_MMC.begin()!
void flushBleLogToMountedSd() {
  if (!boardHalSdMounted() || !s_sdLogRing || !s_sdFlushChunk) {
    portENTER_CRITICAL(&s_sdLogMux);
    s_sdLogLen = 0U;
    portEXIT_CRITICAL(&s_sdLogMux);
    return;
  }
  char* chunk = s_sdFlushChunk;
  size_t take = 0U;
  portENTER_CRITICAL(&s_sdLogMux);
  if (s_sdLogLen > 0U) {
    take = (s_sdLogLen <= kBleFlushChunkCap) ? s_sdLogLen : kBleFlushChunkCap;
    memcpy(chunk, s_sdLogRing, take);
    const size_t rem = s_sdLogLen - take;
    if (rem > 0U) {
      memmove(s_sdLogRing, &s_sdLogRing[take], rem);
    }
    s_sdLogLen = rem;
  }
  portEXIT_CRITICAL(&s_sdLogMux);

  if (take == 0U || !boardHalSdMounted()) return;
  fs::FS& sdfs = boardHalSdFs();
  if (sdfs.exists("/BLE_LOG.TXT")) {
    fs::File chk = sdfs.open("/BLE_LOG.TXT", FILE_READ);
    const size_t curSz = chk ? chk.size() : 0U;
    if (chk) chk.close();
    if ((curSz + take) > kBleSdLogMaxBytes) {
      if (sdfs.exists("/BLE_LOG.OLD")) {
        (void)sdfs.remove("/BLE_LOG.OLD");
      }
      (void)sdfs.rename("/BLE_LOG.TXT", "/BLE_LOG.OLD");
    }
  }
  fs::File f = sdfs.open("/BLE_LOG.TXT", FILE_APPEND);
  if (!f) {
    f = sdfs.open("/BLE_LOG.TXT", FILE_WRITE);
  }
  if (f) {
    (void)boardHalSdWriteChunked(f, reinterpret_cast<const uint8_t*>(chunk), take);
    f.close();
  }
}

// ---- State --------------------------------------------------------------------------------------
volatile bool             s_peerLoaded          = false;
std::atomic<bool>         s_shellArmed{false};
std::atomic<bool>         s_bleStartedThisBoot{false};
std::atomic<bool>         s_bleInited{false};
std::atomic<bool>         s_stackFailed{false};
std::atomic<bool>         s_initInProgress{false};
volatile uint32_t         s_initStartMs         = 0U;
std::atomic<bool>         s_connected{false};
std::atomic<bool>         s_busy{false};          // picker scan / bind / connect burst running
std::atomic<bool>         s_pickerBusy{false};
std::atomic<bool>         s_pickerOpen{false};    // true while SCR_BLE_DONGLE_PICKER is displayed
std::atomic<bool>         s_uiWantsResult{false};
std::atomic<bool>         s_usbAttached{false};
std::atomic<bool>         s_dongleBleOn{true};
std::atomic<bool>         s_handheldBleOn{true};  // persisted in "gd_link" key "hble" (default 1 = ON)
std::atomic<bool>         s_radioReenablePending{false};
std::atomic<uint32_t>     s_lastDisconnectMs{0U};
std::atomic<TaskHandle_t> s_worker{nullptr};
std::atomic<uint32_t>     s_stage{ST_IDLE};
std::atomic<uint32_t>     s_stateGen{0U};
std::atomic<int>          s_bindIdx{-1};
StaticTask_t*             s_workerTcb           = nullptr;
StackType_t*              s_workerStack         = nullptr;
uint8_t*                  s_bleRxRing           = nullptr;
std::atomic<uint32_t>     s_bleRxHead{0U};
std::atomic<uint32_t>     s_bleRxTail{0U};
std::atomic<uint32_t>     s_bleRxDrops{0U};
std::atomic<uint32_t>     s_bleNotifTotal{0U};
std::atomic<TaskHandle_t> s_rxDrainTask{nullptr};

// M-3: Atomic SPSC consumer-side flush generation (bumped on disconnect / USB attach)
std::atomic<uint32_t> s_bleRxFlushGen{0U};

inline void requestBleRxRingFlush() {
  s_bleRxFlushGen.fetch_add(1U, std::memory_order_release);
  TaskHandle_t dh = s_rxDrainTask.load(std::memory_order_relaxed);
  if (dh != nullptr) {
    xTaskNotifyGive(dh);
  }
}

inline void pushBleRxRingLockFree(const uint8_t* data, size_t len) {
  s_bleNotifTotal.fetch_add(1U, std::memory_order_relaxed);
  if (!s_bleRxRing || !data || len == 0U || len > kBleRxRingCap) {
    s_bleRxDrops.fetch_add(1U, std::memory_order_relaxed);
    return;
  }
  const uint32_t head = s_bleRxHead.load(std::memory_order_relaxed);
  const uint32_t tail = s_bleRxTail.load(std::memory_order_acquire);
  const uint32_t used = head - tail;
  if ((kBleRxRingCap - used) < static_cast<uint32_t>(len)) {
    s_bleRxDrops.fetch_add(1U, std::memory_order_relaxed);
    return;
  }
  const size_t idx   = static_cast<size_t>(head) & kBleRxRingMask;
  const size_t first = ((kBleRxRingCap - idx) < len) ? (kBleRxRingCap - idx) : len;
  memcpy(&s_bleRxRing[idx], data, first);
  if (len > first) {
    memcpy(&s_bleRxRing[0], data + first, len - first);
  }
  s_bleRxHead.store(head + static_cast<uint32_t>(len), std::memory_order_release);
  TaskHandle_t dh = s_rxDrainTask.load(std::memory_order_relaxed);
  if (dh != nullptr) {
    xTaskNotifyGive(dh);
  }
}

void bleRxDrainTaskEntry(void*) {
  uint8_t chunk[512];
  uint32_t seenFlushGen = s_bleRxFlushGen.load(std::memory_order_acquire);
  while (true) {
    const uint32_t curGen = s_bleRxFlushGen.load(std::memory_order_acquire);
    if (curGen != seenFlushGen) {
      seenFlushGen = curGen;
      const uint32_t h = s_bleRxHead.load(std::memory_order_acquire);
      s_bleRxTail.store(h, std::memory_order_release);
      g_dongle.resetBleRxDecoder();
    }
    uint32_t tail = s_bleRxTail.load(std::memory_order_relaxed);
    uint32_t head = s_bleRxHead.load(std::memory_order_acquire);
    if (tail == head) {
      (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
      continue;
    }
    while (tail != head) {
      const uint32_t midGen = s_bleRxFlushGen.load(std::memory_order_acquire);
      if (midGen != seenFlushGen) {
        seenFlushGen = midGen;
        head = s_bleRxHead.load(std::memory_order_acquire);
        tail = head;
        s_bleRxTail.store(tail, std::memory_order_release);
        g_dongle.resetBleRxDecoder();
        break;
      }
      uint32_t avail = head - tail;
      if (avail > sizeof(chunk)) avail = sizeof(chunk);
      const size_t idx   = static_cast<size_t>(tail) & kBleRxRingMask;
      const size_t first = ((kBleRxRingCap - idx) < avail) ? (kBleRxRingCap - idx) : avail;
      memcpy(chunk, &s_bleRxRing[idx], first);
      if (avail > first) {
        memcpy(chunk + first, &s_bleRxRing[0], avail - first);
      }
      tail += avail;
      s_bleRxTail.store(tail, std::memory_order_release);
      g_dongle.onBleRxBytes(chunk, avail);
      head = s_bleRxHead.load(std::memory_order_acquire);
    }
  }
}
std::atomic<int8_t>       s_rssi{0};
uint32_t                  s_rssiMs              = 0U;
char                      s_peerName[32]        = "";
char                      s_bondedAddr[24]      = "";
uint8_t                   s_bondedAddrType      = 0U;
char                      s_statusLabel[28]     = "NOT PAIRED";
volatile uint32_t         s_lastAutoMs          = 0U;
volatile uint8_t          s_autoFailStreak      = 0U;
volatile uint8_t          s_passiveMissStreak   = 0U;
uint16_t                  s_negMtu              = 23U;
uint8_t                   s_txPhy               = 1U;
uint8_t                   s_rxPhy               = 1U;
uint32_t                  s_connectedAtMs       = 0U;
bool                      s_phy2mRequested      = false;

// ---- Picker results -----------------------------------------------------------------------------
portMUX_TYPE        s_pickMux   = portMUX_INITIALIZER_UNLOCKED;
GdBlePickerEntry    s_pick[GD_BLE_PICKER_MAX] = {};
int                 s_pickCount = 0;
std::atomic<bool>   s_bindInFlight{false};
std::atomic<bool>   s_autoBindSingle{false};
std::atomic<bool>   s_autoBindingNow{false};
char                s_scanTargetAddr[24] = "";

// ---- UI mailbox (user-initiated results only) ---------------------------------------------------
portMUX_TYPE      s_evtMux       = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t s_evtSeq       = 0U;
uint32_t          s_evtTakenSeq  = 0U;
bool              s_evtOk        = false;
char              s_evtMsg[48]   = "";

void postUi(bool ok, const char* fmt, ...) {
  char tmp[sizeof(s_evtMsg)];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  portENTER_CRITICAL(&s_evtMux);
  memcpy(s_evtMsg, tmp, sizeof(s_evtMsg));
  s_evtMsg[sizeof(s_evtMsg) - 1U] = '\0';
  s_evtOk  = ok;
  s_evtSeq = s_evtSeq + 1U;
  portEXIT_CRITICAL(&s_evtMux);
}

// ---- RTC_NOINIT breadcrumb ----------------------------------------------------------------------
struct GdBleCrumb {
  uint32_t magic;
  uint32_t stage;
  uint32_t swRestart;
  uint32_t freeInt;
  uint32_t largestDma;
  uint32_t ms;
};
constexpr uint32_t kCrumbMagic = 0x47444231UL;
RTC_NOINIT_ATTR GdBleCrumb s_crumb;
GdBleCrumb s_prevCrumb   = {};
bool       s_prevCrumbOk = false;

void bleShutdownHook() {
  if (s_crumb.magic == kCrumbMagic) s_crumb.swRestart = 1U;
}

void setStage(uint32_t st) {
  s_stage.store(st);
  s_stateGen.fetch_add(1U);
  s_crumb.magic      = kCrumbMagic;
  s_crumb.stage      = st;
  s_crumb.freeInt    = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  s_crumb.largestDma = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  s_crumb.ms         = millis();
}

constexpr uint8_t kLinkNvsVer = 2U;

bool isGunkDongleName(const char* name) {
  return (name != nullptr) && (strncasecmp(name, "Gunk Dongle", 11) == 0);
}

void loadPeerOnce() {
  if (s_peerLoaded) return;
  s_peerLoaded = true;
  bool migrateVer      = false;
  bool clearLegacyName = false;
  Preferences p;
  if (p.begin("gd_link", true)) {
    const uint8_t ver = p.getUChar("ver", 0U);
    String peer = p.getString("peer", "");
    if (peer.length() > 0) {
      strncpy(s_bondedAddr, peer.c_str(), sizeof(s_bondedAddr) - 1U);
      s_bondedAddr[sizeof(s_bondedAddr) - 1U] = '\0';
      s_bondedAddrType = p.getUChar("ptype", 0U);
    }
    String nm = p.getString("pname", "");
    if (nm.length() > 0) {
      strncpy(s_peerName, nm.c_str(), sizeof(s_peerName) - 1U);
      s_peerName[sizeof(s_peerName) - 1U] = '\0';
    }
    s_dongleBleOn.store(p.getUChar("dble", 1U) != 0U);
    s_handheldBleOn.store(p.getUChar("hble", 1U) != 0U);
    // Always scrub any non-"Gunk Dongle*" legacy string (e.g. "00002902-...") even if ver == kLinkNvsVer
    if (s_peerName[0] != '\0' && !isGunkDongleName(s_peerName)) {
      s_peerName[0]   = '\0';
      clearLegacyName = true;
    }
    if (ver != kLinkNvsVer) {
      migrateVer = true;
    }
    p.end();
  }
  if (migrateVer || clearLegacyName) {
    Preferences pw;
    if (pw.begin("gd_link", false)) {
      pw.putUChar("ver", kLinkNvsVer);
      if (clearLegacyName) {
        pw.remove("pname");
      }
      pw.end();
    }
  }
}

void saveHandheldBleNvs(bool enabled) {
  Preferences p;
  if (p.begin("gd_link", false)) {
    p.putUChar("ver", kLinkNvsVer);
    p.putUChar("hble", enabled ? 1U : 0U);
    p.end();
  }
}

void savePeerNvs(const char* addr, uint8_t addrType, const char* name) {
  if (!addr || !addr[0]) return;
  strncpy(s_bondedAddr, addr, sizeof(s_bondedAddr) - 1U);
  s_bondedAddr[sizeof(s_bondedAddr) - 1U] = '\0';
  s_bondedAddrType = addrType;
  if (name && name[0] && isGunkDongleName(name)) {
    strncpy(s_peerName, name, sizeof(s_peerName) - 1U);
    s_peerName[sizeof(s_peerName) - 1U] = '\0';
  }
  s_peerLoaded = true;
  Preferences p;
  if (p.begin("gd_link", false)) {
    p.putUChar("ver", kLinkNvsVer);
    p.putString("peer", s_bondedAddr);
    p.putUChar("ptype", s_bondedAddrType);
    if (s_peerName[0] != '\0') p.putString("pname", s_peerName);
    p.end();
  }
  s_stateGen.fetch_add(1U);
}

void wipePeerNvs() {
  loadPeerOnce();
  s_bondedAddr[0]  = '\0';
  s_bondedAddrType = 0U;
  s_peerName[0]    = '\0';
  Preferences p;
  if (p.begin("gd_link", false)) {
    p.remove("peer");
    p.remove("ptype");
    p.remove("pname");
    p.remove("wmode");
    p.end();
  }
  s_stateGen.fetch_add(1U);
}

bool peerKnown() {
  loadPeerOnce();
  return s_bondedAddr[0] != '\0';
}

void superviseInit() {
  if (!s_initInProgress.load() || s_stackFailed.load()) return;
  if ((millis() - s_initStartMs) <= kInitWatchdogMs) return;
  bool expected = false;
  if (!s_stackFailed.compare_exchange_strong(expected, true)) return;
  s_stateGen.fetch_add(1U);
  Serial.printf("[BLE] C6 esp_hosted/NimBLE bring-up exceeded %lu ms -> BLE disabled until reboot\n",
                static_cast<unsigned long>(kInitWatchdogMs));
  if (s_uiWantsResult.load()) postUi(false, "C6 BLE NOT RESPONDING");
}

uint32_t autoRetryIntervalMs() {
  switch (s_autoFailStreak) {
    case 0U: return 0UL;
    case 1U: return 120UL;
    case 2U: return 250UL;
    case 3U: return 500UL;
    case 4U: return 900UL;
    default: return 1500UL;
  }
}

void bumpAutoFail() {
  if (s_autoFailStreak < 0xFFU) s_autoFailStreak = static_cast<uint8_t>(s_autoFailStreak + 1U);
}

bool autoEligible() {
  return s_shellArmed.load() && s_worker.load() != nullptr && !s_usbAttached.load() &&
         s_handheldBleOn.load() && !s_pickerOpen.load() && !s_pickerBusy.load() &&
         s_dongleBleOn.load() && !s_stackFailed.load() && peerKnown();
}

#if GD_P4_BLE_OK
BLEClient*               s_client        = nullptr;
BLERemoteCharacteristic* s_chrRx         = nullptr;
BLERemoteCharacteristic* s_chrTx         = nullptr;
SemaphoreHandle_t        s_peerSem              = nullptr;
SemaphoreHandle_t        s_clientIoMutex        = nullptr;
esp_timer_handle_t       s_connTimer            = nullptr;
esp_timer_handle_t       s_reattemptCancelTimer = nullptr;
std::atomic<bool>        s_connectInFlight{false};
std::atomic<bool>        s_scanWantPeer{false};
std::atomic<bool>        s_peerHit{false};
char                     s_hitAddrStr[20]  = "";
uint8_t                  s_hitAddrType     = 0U;
int8_t                   s_hitRssi         = -60;
char                     s_hitName[28]     = "";
BLEAdvertisedDevice      s_capturedAdv;
#if defined(CONFIG_NIMBLE_ENABLED)
ble_gap_event_listener   s_p4GapListener = {};
bool                     s_p4GapListenerReg = false;
volatile int             s_pendingGapAbortReason = BLE_HS_ETIMEOUT;
std::atomic<uint16_t>    s_fastCobsRxValHandle{0U};
std::atomic<uint16_t>    s_fastCobsTxValHandle{0U};
SemaphoreHandle_t        s_fastGattSem = nullptr;

struct FastCobsGattState {
  volatile uint32_t seq;
  volatile int      doneStatus;
  uint16_t          svcStart;
  uint16_t          svcEnd;
  uint16_t          rxValHandle;
  uint16_t          txValHandle;
  uint16_t          txEndHandle;
  uint16_t          txCccdHandle;
  uint8_t           txProps;
  bool              waitingTxNextDef;
  ble_uuid_any_t    rxUuid;
  ble_uuid_any_t    txUuid;
} s_fastGatt = {};

int fastSvcDiscCb(uint16_t connHandle, const struct ble_gatt_error* error,
                  const struct ble_gatt_svc* service, void* arg) {
  (void)connHandle;
  if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)) != s_fastGatt.seq || !error) {
    return 0;
  }
  if (error->status == 0 && service != nullptr) {
    s_fastGatt.svcStart = service->start_handle;
    s_fastGatt.svcEnd   = service->end_handle;
    return 0;
  }
  s_fastGatt.doneStatus = error->status;
  if (s_fastGattSem) (void)xSemaphoreGive(s_fastGattSem);
  return 0;
}

int fastChrDiscCb(uint16_t connHandle, const struct ble_gatt_error* error,
                  const struct ble_gatt_chr* chr, void* arg) {
  (void)connHandle;
  if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)) != s_fastGatt.seq || !error) {
    return 0;
  }
  if (error->status == 0 && chr != nullptr) {
    if (s_fastGatt.waitingTxNextDef && chr->def_handle > s_fastGatt.txValHandle) {
      s_fastGatt.txEndHandle      = static_cast<uint16_t>(chr->def_handle - 1U);
      s_fastGatt.waitingTxNextDef = false;
    }
    if (ble_uuid_cmp(&chr->uuid.u, &s_fastGatt.rxUuid.u) == 0) {
      s_fastGatt.rxValHandle = chr->val_handle;
    } else if (ble_uuid_cmp(&chr->uuid.u, &s_fastGatt.txUuid.u) == 0) {
      s_fastGatt.txValHandle      = chr->val_handle;
      s_fastGatt.txProps          = chr->properties;
      s_fastGatt.txEndHandle      = s_fastGatt.svcEnd;
      s_fastGatt.waitingTxNextDef = true;
    }
    return 0;
  }
  s_fastGatt.doneStatus = error->status;
  if (s_fastGattSem) (void)xSemaphoreGive(s_fastGattSem);
  return 0;
}

int fastDscDiscCb(uint16_t connHandle, const struct ble_gatt_error* error,
                  uint16_t chrValHandle, const struct ble_gatt_dsc* dsc, void* arg) {
  (void)connHandle;
  (void)chrValHandle;
  if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)) != s_fastGatt.seq || !error) {
    return 0;
  }
  if (error->status == 0 && dsc != nullptr) {
    if (ble_uuid_u16(&dsc->uuid.u) == 0x2902U) {
      s_fastGatt.txCccdHandle = dsc->handle;
    }
    return 0;
  }
  s_fastGatt.doneStatus = error->status;
  if (s_fastGattSem) (void)xSemaphoreGive(s_fastGattSem);
  return 0;
}

int fastWriteCb(uint16_t connHandle, const struct ble_gatt_error* error,
                struct ble_gatt_attr* attr, void* arg) {
  (void)connHandle;
  (void)attr;
  if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)) != s_fastGatt.seq) {
    return 0;
  }
  s_fastGatt.doneStatus = (error != nullptr) ? static_cast<int>(error->status) : BLE_HS_EUNKNOWN;
  if (s_fastGattSem) (void)xSemaphoreGive(s_fastGattSem);
  return 0;
}

bool fastDiscoverAndSubscribeCobs(uint16_t connHandle, uint16_t* rxValOut, uint16_t* txValOut) {
  if (connHandle == BLE_HS_CONN_HANDLE_NONE) return false;
  if (!s_fastGattSem) {
    s_fastGattSem = xSemaphoreCreateBinary();
    if (!s_fastGattSem) return false;
  }

  ble_uuid_any_t svcUuid = {};
  if (ble_uuid_from_str(&svcUuid, GD_BLE_SVC_COBS_UUID) != 0 ||
      ble_uuid_from_str(&s_fastGatt.rxUuid, GD_BLE_CHR_COBS_RX_UUID) != 0 ||
      ble_uuid_from_str(&s_fastGatt.txUuid, GD_BLE_CHR_COBS_TX_UUID) != 0) {
    return false;
  }

  // 1. Single-service discovery by UUID (skips full-table 0x1800/0x1801/0xFFF0/0xFFE0 scan!)
  s_fastGatt.svcStart         = 0U;
  s_fastGatt.svcEnd           = 0U;
  s_fastGatt.rxValHandle      = 0U;
  s_fastGatt.txValHandle      = 0U;
  s_fastGatt.txEndHandle      = 0U;
  s_fastGatt.txCccdHandle     = 0U;
  s_fastGatt.txProps          = 0U;
  s_fastGatt.waitingTxNextDef = false;
  (void)xSemaphoreTake(s_fastGattSem, 0);
  uint32_t stepSeq = ++s_fastGatt.seq;
  s_fastGatt.doneStatus = -1;
  int rc = ble_gattc_disc_svc_by_uuid(connHandle, &svcUuid.u, fastSvcDiscCb,
                                      reinterpret_cast<void*>(static_cast<uintptr_t>(stepSeq)));
  if (rc != 0 || xSemaphoreTake(s_fastGattSem, pdMS_TO_TICKS(1500)) != pdTRUE ||
      s_fastGatt.svcStart == 0U || s_fastGatt.svcEnd < s_fastGatt.svcStart) {
    p4BleLogf("GATT fast disc_svc_by_uuid failed rc=%d st=%d", rc, s_fastGatt.doneStatus);
    return false;
  }

  // 2. Discover COBS RX & TX characteristics within [svcStart..svcEnd]
  (void)xSemaphoreTake(s_fastGattSem, 0);
  stepSeq = ++s_fastGatt.seq;
  s_fastGatt.doneStatus = -1;
  rc = ble_gattc_disc_all_chrs(connHandle, s_fastGatt.svcStart, s_fastGatt.svcEnd, fastChrDiscCb,
                               reinterpret_cast<void*>(static_cast<uintptr_t>(stepSeq)));
  if (rc != 0 || xSemaphoreTake(s_fastGattSem, pdMS_TO_TICKS(1500)) != pdTRUE ||
      s_fastGatt.rxValHandle == 0U || s_fastGatt.txValHandle == 0U) {
    p4BleLogf("GATT fast disc_all_chrs failed rc=%d st=%d rx=%u tx=%u",
              rc, s_fastGatt.doneStatus,
              static_cast<unsigned>(s_fastGatt.rxValHandle),
              static_cast<unsigned>(s_fastGatt.txValHandle));
    return false;
  }

  // 3. Enable CCCD notifications on COBS TX (0 extra packets when [txVal+1..txEnd] is a single CCCD attr!)
  if ((s_fastGatt.txProps & BLE_GATT_CHR_PROP_NOTIFY) != 0U) {
    uint16_t cccdHandle = 0U;
    if (s_fastGatt.txEndHandle == static_cast<uint16_t>(s_fastGatt.txValHandle + 1U)) {
      cccdHandle = static_cast<uint16_t>(s_fastGatt.txValHandle + 1U);
    } else if (s_fastGatt.txEndHandle > static_cast<uint16_t>(s_fastGatt.txValHandle + 1U)) {
      (void)xSemaphoreTake(s_fastGattSem, 0);
      stepSeq = ++s_fastGatt.seq;
      s_fastGatt.doneStatus = -1;
      rc = ble_gattc_disc_all_dscs(connHandle, s_fastGatt.txValHandle, s_fastGatt.txEndHandle,
                                   fastDscDiscCb,
                                   reinterpret_cast<void*>(static_cast<uintptr_t>(stepSeq)));
      if (rc == 0 && xSemaphoreTake(s_fastGattSem, pdMS_TO_TICKS(1200)) == pdTRUE) {
        cccdHandle = s_fastGatt.txCccdHandle;
      }
    }
    if (cccdHandle == 0U) {
      p4BleLogf("GATT fast COBS TX CCCD missing (txVal=%u txEnd=%u)",
                static_cast<unsigned>(s_fastGatt.txValHandle),
                static_cast<unsigned>(s_fastGatt.txEndHandle));
      return false;
    }
    // Arm notification attr filter BEFORE writing 0x0001 so immediate replies are never missed
    s_fastCobsTxValHandle.store(s_fastGatt.txValHandle);
    const uint8_t cccdOn[2] = {0x01U, 0x00U};
    (void)xSemaphoreTake(s_fastGattSem, 0);
    stepSeq = ++s_fastGatt.seq;
    s_fastGatt.doneStatus = -1;
    rc = ble_gattc_write_flat(connHandle, cccdHandle, cccdOn, sizeof(cccdOn), fastWriteCb,
                              reinterpret_cast<void*>(static_cast<uintptr_t>(stepSeq)));
    if (rc != 0 || xSemaphoreTake(s_fastGattSem, pdMS_TO_TICKS(1200)) != pdTRUE ||
        s_fastGatt.doneStatus != 0) {
      s_fastCobsTxValHandle.store(0U);
      p4BleLogf("GATT fast CCCD subscribe failed rc=%d st=%d h=%u",
                rc, s_fastGatt.doneStatus, static_cast<unsigned>(cccdHandle));
      return false;
    }
  }

  *rxValOut = s_fastGatt.rxValHandle;
  *txValOut = s_fastGatt.txValHandle;
  return true;
}

void reattemptCancelTimerCb(void*) {
  // Runs 25 ms after BLE_GAP_EVENT_DISCONNECT (0x23e) outside NimBLE host_task, AFTER
  // ble_gap_conn_broken() and ble_gap_master_connect_reattempt() have finished:
  // 1) Cancel NimBLE's background master reattempt first so ble_gap_conn_active() == 0.
  // 2) Then unblock BLEClient::connect() cleanly with non-zero status (workaround for
  //    arduino-esp32 3.3.12 BLEClient.cpp:1130 dropping disconnect when m_conn_id == 65535).
  if (ble_gap_conn_active()) {
    const int rc = ble_gap_conn_cancel();
    p4BleLogf("GAP cancel wedged reattempt rc=%d", rc);
  }
  if (s_connectInFlight.load() && s_client != nullptr && !s_client->isConnected()) {
    struct ble_gap_event synth = {};
    synth.type                 = BLE_GAP_EVENT_CONNECT;
    synth.connect.status       = (s_pendingGapAbortReason != 0) ? s_pendingGapAbortReason : BLE_HS_ETIMEOUT;
    synth.connect.conn_handle  = BLE_HS_CONN_HANDLE_NONE;
    (void)BLEClient::handleGAPEvent(&synth, s_client);
  }
}

void ensureReattemptCancelTimer() {
  if (s_reattemptCancelTimer != nullptr) return;
  esp_timer_create_args_t args = {};
  args.callback        = &reattemptCancelTimerCb;
  args.arg             = nullptr;
  args.dispatch_method = ESP_TIMER_TASK;
  args.name            = "gd_ble_rcan";
  (void)esp_timer_create(&args, &s_reattemptCancelTimer);
}

int onP4RawGapEvent(struct ble_gap_event* event, void* arg) {
  (void)arg;
  if (!event) return 0;
  // STRICT LOCK-FREE NIMBLE CALLBACK: zero mutexes, zero NVS, zero UI, zero Serial/SD I/O!
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      break;
    case BLE_GAP_EVENT_DISCONNECT: {
      s_lastGapDiscReason = static_cast<uint16_t>(event->disconnect.reason);
      if (s_connectInFlight.load(std::memory_order_relaxed) && s_reattemptCancelTimer != nullptr) {
        s_pendingGapAbortReason = (event->disconnect.reason != 0) ? event->disconnect.reason : BLE_HS_ETIMEOUT;
        (void)esp_timer_stop(s_reattemptCancelTimer);
        (void)esp_timer_start_once(s_reattemptCancelTimer, 25000ULL);
      }
      break;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
      const uint16_t txH = s_fastCobsTxValHandle.load(std::memory_order_relaxed);
      if (txH != 0U && event->notify_rx.attr_handle == txH && event->notify_rx.om != nullptr) {
        uint8_t buf[524];
        uint16_t copiedLen = 0U;
        if (ble_hs_mbuf_to_flat(event->notify_rx.om, buf, sizeof(buf), &copiedLen) == 0 && copiedLen > 0U) {
          pushBleRxRingLockFree(buf, copiedLen);
        }
      }
      break;
    }
    default:
      break;
  }
  return 0;
}
#endif

bool rawHostSynced() {
  if (s_stackFailed.load()) return false;
#if defined(CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE)
  if (!hostedIsInitialized()) return false;
#endif
#if defined(CONFIG_NIMBLE_ENABLED)
  return ble_hs_synced() != 0;
#else
  return BLEDevice::getInitialized();
#endif
}

bool bleHostReady() {
  return s_bleInited.load() && rawHostSynced();
}

void cancelPendingGapConnIfAny() {
#if defined(CONFIG_NIMBLE_ENABLED)
  if (bleHostReady() && ble_gap_conn_active()) {
    (void)ble_gap_conn_cancel();
    vTaskDelay(pdMS_TO_TICKS(40));
  }
#endif
}

void connTimeoutTimerCb(void*) {
#if defined(CONFIG_NIMBLE_ENABLED)
  // Unblock BLEClient::connect() strictly at 3500 ms with non-zero taskData.m_flags so
  // m_isConnected NEVER becomes stuck true with handle=65535.
  if (s_connectInFlight.load()) {
    if (ble_gap_conn_active()) {
      (void)ble_gap_conn_cancel();
    } else if (s_client != nullptr && s_client->getConnId() != BLE_HS_CONN_HANDLE_NONE) {
      (void)ble_gap_terminate(s_client->getConnId(), BLE_ERR_REM_USER_CONN_TERM);
    } else if (s_client != nullptr && !s_client->isConnected()) {
      struct ble_gap_event synth = {};
      synth.type                 = BLE_GAP_EVENT_CONNECT;
      synth.connect.status       = BLE_HS_ETIMEOUT;
      synth.connect.conn_handle  = BLE_HS_CONN_HANDLE_NONE;
      (void)BLEClient::handleGAPEvent(&synth, s_client);
    }
  }
#endif
}

void ensureConnTimeoutTimer() {
#if defined(CONFIG_NIMBLE_ENABLED)
  ensureReattemptCancelTimer();
#endif
  if (s_connTimer != nullptr) return;
  esp_timer_create_args_t args = {};
  args.callback        = &connTimeoutTimerCb;
  args.arg             = nullptr;
  args.dispatch_method = ESP_TIMER_TASK;
  args.name            = "gd_ble_ctmo";
  (void)esp_timer_create(&args, &s_connTimer);
}

bool connectWith3500msTimeout(BLEAdvertisedDevice* adv) {
  if (!s_client || !adv) return false;
  ensureConnTimeoutTimer();
  cancelPendingGapConnIfAny();
  BLEAddress peerAddr = adv->getAddress();
  const uint8_t peerType = adv->getAddressType();
  const String addrStr = peerAddr.toString();
  const uint32_t t0 = millis();
  p4BleLogf("CONNECT start addr=%s addrType=%u timeout=%lums",
            addrStr.c_str(), static_cast<unsigned>(peerType),
            static_cast<unsigned long>(kConnectTimeoutMs));
  s_connectInFlight.store(true);
  if (s_connTimer != nullptr) {
    (void)esp_timer_stop(s_connTimer);
    (void)esp_timer_start_once(s_connTimer, static_cast<uint64_t>(kConnectTimeoutMs) * 1000ULL);
  }
  const bool ok = s_client->connect(peerAddr, peerType, kConnectTimeoutMs);
  s_connectInFlight.store(false);
  if (s_connTimer != nullptr) {
    (void)esp_timer_stop(s_connTimer);
  }
#if defined(CONFIG_NIMBLE_ENABLED)
  if (s_reattemptCancelTimer != nullptr) {
    (void)esp_timer_stop(s_reattemptCancelTimer);
  }
  const uint16_t cid = s_client->getConnId();
  const bool realOk = ok && s_client->isConnected() && (cid != BLE_HS_CONN_HANDLE_NONE);
  if (!realOk && ble_gap_conn_active()) {
    (void)ble_gap_conn_cancel();
  }
#else
  const uint16_t cid = s_client->getConnId();
  const bool realOk = ok && s_client->isConnected();
#endif
  p4BleLogf("CONNECT end ok=%d elapsed=%lums handle=%u mtu=%u",
            realOk ? 1 : 0, static_cast<unsigned long>(millis() - t0),
            static_cast<unsigned>(cid),
            static_cast<unsigned>(realOk ? s_client->getMTU() : 0U));
  return realOk;
}

bool connectAddrWith3500msTimeout(const char* addrStr, uint8_t addrType) {
  if (!s_client || !addrStr || !addrStr[0]) return false;
  ensureConnTimeoutTimer();
  cancelPendingGapConnIfAny();
  BLEAddress peerAddr(addrStr);
  const uint32_t t0 = millis();
  p4BleLogf("CONNECT(direct) start addr=%s addrType=%u timeout=%lums",
            addrStr, static_cast<unsigned>(addrType),
            static_cast<unsigned long>(kConnectTimeoutMs));
  s_connectInFlight.store(true);
  if (s_connTimer != nullptr) {
    (void)esp_timer_stop(s_connTimer);
    (void)esp_timer_start_once(s_connTimer, static_cast<uint64_t>(kConnectTimeoutMs) * 1000ULL);
  }
  const bool ok = s_client->connect(peerAddr, addrType, kConnectTimeoutMs);
  s_connectInFlight.store(false);
  if (s_connTimer != nullptr) {
    (void)esp_timer_stop(s_connTimer);
  }
#if defined(CONFIG_NIMBLE_ENABLED)
  if (s_reattemptCancelTimer != nullptr) {
    (void)esp_timer_stop(s_reattemptCancelTimer);
  }
  const uint16_t cid = s_client->getConnId();
  const bool realOk = ok && s_client->isConnected() && (cid != BLE_HS_CONN_HANDLE_NONE);
  if (!realOk && ble_gap_conn_active()) {
    (void)ble_gap_conn_cancel();
  }
#else
  const uint16_t cid = s_client->getConnId();
  const bool realOk = ok && s_client->isConnected();
#endif
  p4BleLogf("CONNECT(direct) end ok=%d elapsed=%lums handle=%u mtu=%u",
            realOk ? 1 : 0, static_cast<unsigned long>(millis() - t0),
            static_cast<unsigned>(cid),
            static_cast<unsigned>(realOk ? s_client->getMTU() : 0U));
  return realOk;
}

void waitPostDisconnectSettle(uint32_t minSettleMs = kPostDiscSettleMs) {
  const uint32_t lastDisc = s_lastDisconnectMs.load();
  if (lastDisc == 0U) return;
  const uint32_t elapsed = millis() - lastDisc;
  if (elapsed < minSettleMs) {
    vTaskDelay(pdMS_TO_TICKS(minSettleMs - elapsed));
  }
}

bool ensureBleStack(bool manual) {
  if (s_bleInited.load() && rawHostSynced()) return true;
  if (s_stackFailed.load()) return false;

  if (!s_bleInited.load()) {
    s_bleStartedThisBoot.store(true);
    setStage(ST_PRECHECK);
    const size_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (freeInt < kMinFreeInternal || largest < kMinLargestDmaBlock) {
      Serial.printf("[BLE] Refusing esp_hosted/NimBLE init: freeInt=%u (need %u) largestDma=%u (need %u)\n",
                    static_cast<unsigned>(freeInt), static_cast<unsigned>(kMinFreeInternal),
                    static_cast<unsigned>(largest), static_cast<unsigned>(kMinLargestDmaBlock));
      if (manual) {
        postUi(false, "BLE: LOW RAM %uK/%uK", static_cast<unsigned>(freeInt / 1024U),
               static_cast<unsigned>(largest / 1024U));
      }
      setStage(ST_IDLE);
      return false;
    }

    setStage(ST_HOSTED_INIT);
    s_initStartMs = millis();
    s_initInProgress.store(true);
    const bool ok = BLEDevice::init("GunkDiag-P4");
    s_initInProgress.store(false);

    if (!ok) {
      s_stackFailed.store(true);
      setStage(ST_FAILED);
      Serial.println("[BLE] BLEDevice::init() failed");
      if (manual) postUi(false, "C6 BLE INIT FAILED");
      return false;
    }
    if (s_stackFailed.exchange(false)) {
      Serial.println("[BLE] Late C6 sync after watchdog - BLE re-enabled");
    }

    // NOTE: Do NOT call hostedGetSlaveVersion() / esp_hosted_get_coprocessor_fwversion() (RPC 0x15e),
    // which stalls for 15 seconds on stock rev3.x Waveshare C6 co-processor firmware.

    // Wait up to 1500 ms for NimBLE host task sync (ble_hs_synced()) before marking BLE ready.
    const uint32_t syncT0 = millis();
    while (!rawHostSynced() && (millis() - syncT0) < kHostSyncWaitMs) {
      vTaskDelay(pdMS_TO_TICKS(15));
    }
    if (!rawHostSynced()) {
      Serial.println("[BLE] NimBLE host not yet synced after 1500 ms");
      if (manual) postUi(false, "C6 BLE SYNCING...");
      setStage(ST_IDLE);
      return false;
    }

    BLEDevice::setMTU(kWantMtu);
#if defined(CONFIG_NIMBLE_ENABLED)
    // Keep P4 esp_hosted link on rock-solid LE 1M PHY (517 MTU @ 10-15 ms = ~34 KB/s > 5x CAN ISO-TP):
    // stock < v2.6.0 Waveshare C6 esp_hosted slave FW has an LL_PHY_UPDATE_IND 1M->2M instant-switch
    // desync bug that causes 0x208 supervision drops ~6.18 s after connect.
    (void)ble_gap_set_prefered_default_le_phy(BLE_GAP_LE_PHY_1M_MASK, BLE_GAP_LE_PHY_1M_MASK);
    ensureReattemptCancelTimer();
    if (!s_p4GapListenerReg) {
      if (ble_gap_event_listener_register(&s_p4GapListener, onP4RawGapEvent, nullptr) == 0) {
        s_p4GapListenerReg = true;
      }
    }
#endif
    s_bleInited.store(true);
    setStage(ST_SYNCED);
    p4BleLogf("STACK synced in %lums (mtu=%u)",
              static_cast<unsigned long>(millis() - s_initStartMs), static_cast<unsigned>(kWantMtu));
    vTaskDelay(pdMS_TO_TICKS(120));
  }
  return rawHostSynced();
}

class GdBleClientCb : public BLEClientCallbacks {
public:
  void onConnect(BLEClient* c) override {
    (void)c;
  }
  void onDisconnect(BLEClient* c) override {
    (void)c;
    // STRICT LOCK-FREE CALLBACK: atomic state updates only (no Serial/SD/mutex/NVS calls)
    const uint32_t now = nonzeroMs(millis());
    s_connected.store(false, std::memory_order_relaxed);
    s_lastDisconnectMs.store(now, std::memory_order_relaxed);
    s_chrRx = nullptr;
    s_chrTx = nullptr;
#if defined(CONFIG_NIMBLE_ENABLED)
    s_fastCobsRxValHandle.store(0U, std::memory_order_relaxed);
    s_fastCobsTxValHandle.store(0U, std::memory_order_relaxed);
#endif
    s_autoFailStreak = 0U;
    s_lastAutoMs     = now;
    s_stateGen.fetch_add(1U, std::memory_order_relaxed);
  }
};

GdBleClientCb s_cliCb;

// Passive-scan hit detector: strictly matches "Gunk Dongle" prefix and stops the scan immediately.
class GdPeerScanCb : public BLEAdvertisedDeviceCallbacks {
public:
  void onResult(BLEAdvertisedDevice dev) override {
    if (!s_scanWantPeer.load(std::memory_order_relaxed) || s_peerHit.load(std::memory_order_relaxed)) return;
    if (s_scanTargetAddr[0] == '\0') return;
    if (!dev.haveName() || !isGunkDongleName(dev.getName().c_str())) return;
    char addrBuf[20] = "";
    const uint8_t* rawAddr = reinterpret_cast<const uint8_t*>(dev.getAddress().getNative());
    if (rawAddr != nullptr) {
      snprintf(addrBuf, sizeof(addrBuf), "%02x:%02x:%02x:%02x:%02x:%02x",
               rawAddr[5], rawAddr[4], rawAddr[3], rawAddr[2], rawAddr[1], rawAddr[0]);
    }
    const bool addrMatch = (addrBuf[0] != '\0') && (strcasecmp(addrBuf, s_scanTargetAddr) == 0);
    const bool savedFallbackMatch = !addrMatch &&
                                    (strcasecmp(s_scanTargetAddr, s_bondedAddr) == 0) &&
                                    (s_peerName[0] == '\0' || strcasecmp(dev.getName().c_str(), s_peerName) == 0);
    if (!addrMatch && !savedFallbackMatch) return;
    strncpy(s_hitAddrStr, addrBuf, sizeof(s_hitAddrStr) - 1U);
    s_hitAddrStr[sizeof(s_hitAddrStr) - 1U] = '\0';
    s_hitAddrType = dev.getAddressType();
    const int r   = dev.getRSSI();
    s_hitRssi     = static_cast<int8_t>((r < -127) ? -127 : ((r > 0) ? 0 : r));
    strncpy(s_hitName, dev.getName().c_str(), sizeof(s_hitName) - 1U);
    s_hitName[sizeof(s_hitName) - 1U] = '\0';
    s_peerHit.store(true, std::memory_order_release);
    s_scanWantPeer.store(false, std::memory_order_relaxed);
    if (s_peerSem) {
      BaseType_t hpw = pdFALSE;
      if (xPortInIsrContext()) {
        (void)xSemaphoreGiveFromISR(s_peerSem, &hpw);
      } else {
        (void)xSemaphoreGive(s_peerSem);
      }
    }
  }
};

GdPeerScanCb s_peerScanCb;

void onCobsNotifyCb(BLERemoteCharacteristic* chr, uint8_t* data, size_t len, bool isNotify) {
  (void)chr;
  (void)isNotify;
  if (data && len > 0U) {
    pushBleRxRingLockFree(data, len);
  }
}

void tuneLink() {
#if defined(CONFIG_NIMBLE_ENABLED)
  const uint16_t h = s_client->getConnId();
  (void)s_client->setMTU(kWantMtu);
  s_negMtu = s_client->getMTU();
  if (s_negMtu <= 23U && s_client->isConnected()) {
    (void)ble_gattc_exchange_mtu(h, nullptr, nullptr);
  }
  uint32_t t0 = millis();
  bool retriedMtu = false;
  while (s_negMtu < kMinGoodMtu && (millis() - t0) < kMtuNegotiateWaitMs && s_client->isConnected()) {
    if (!retriedMtu && s_negMtu <= 23U && (millis() - t0) >= 150UL) {
      retriedMtu = true;
      (void)ble_gattc_exchange_mtu(h, nullptr, nullptr);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    s_negMtu = s_client->getMTU();
  }
  // Request fast 10-15 ms interval (4.0 s supervision timeout) immediately before GATT discovery
  // so LL_CONNECTION_UPDATE_IND completes cleanly before gd_usb_cli starts HELLO_INFO COBS traffic.
  if (s_client->isConnected()) {
    (void)s_client->updateConnParams(8U, 12U, 0U, 400U);
  }
  uint8_t tx = 1U, rx = 1U;
  (void)ble_gap_read_le_phy(h, &tx, &rx);
  s_txPhy = tx;
  s_rxPhy = rx;
#else
  s_client->setMTU(kWantMtu);
  s_negMtu = s_client->getMTU();
  if (s_client->isConnected()) {
    (void)s_client->updateConnParams(8U, 12U, 0U, 400U);
  }
#endif
  if (s_negMtu < 23U) s_negMtu = 23U;
}

void disconnectPersistentClient() {
  if (s_clientIoMutex) (void)xSemaphoreTake(s_clientIoMutex, pdMS_TO_TICKS(250));
  s_chrRx = nullptr;
  s_chrTx = nullptr;
#if defined(CONFIG_NIMBLE_ENABLED)
  s_fastCobsRxValHandle.store(0U);
  s_fastCobsTxValHandle.store(0U);
#endif
  s_connected.store(false);
  BLEClient* c = s_client;
  if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);

  // Never delete s_client: NimBLE's host_task holds `void* arg = s_client` until
  // BLE_GAP_EVENT_DISCONNECT finishes. Reuse the persistent client after clean teardown.
  if (c != nullptr && bleHostReady()) {
    cancelPendingGapConnIfAny();
    if (c->isConnected()) {
      if (c->getConnId() != ESP_GATT_IF_NONE) {
        c->disconnect();
      }
      const uint32_t t0 = millis();
      while (c->isConnected() && (millis() - t0) < 250UL) {
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      s_lastDisconnectMs.store(nonzeroMs(millis()));
    }
  }
}

#if defined(CONFIG_NIMBLE_ENABLED)
// Widen ONLY BLEClient's initiator scan_itvl / scan_window from 10 ms (16) to 60 ms (96 = 100% duty)
// while preserving BLEClient's default 30-50 ms initial CONNECT_IND interval (so C6's vsSca=1000ppm keeps
// its full +-150 us Slave RX anchor window, and 2-3 ADV_IND packets land cleanly inside each Ch 38 window).
template <typename Tag, typename Tag::type M>
struct BleClientPrivAccess {
  friend typename Tag::type getBleClientPriv(Tag) { return M; }
};
struct BleClientConnParamsTag {
  using type = ble_gap_conn_params BLEClient::*;
  friend type getBleClientPriv(BleClientConnParamsTag);
};
template struct BleClientPrivAccess<BleClientConnParamsTag, &BLEClient::m_pConnParams>;

void configureWideInitiatorWindow(BLEClient* c) {
  if (!c) return;
  ble_gap_conn_params& cp = c->*getBleClientPriv(BleClientConnParamsTag{});
  cp.scan_itvl   = 96U; // 60.0 ms continuous initiator window (100% duty cycle, 6x fewer hop edges than 10 ms)
  cp.scan_window = 96U;
}
#endif

bool ensureClientCreated(bool ensureDisconnected = false) {
  if (s_client != nullptr && (ensureDisconnected || s_client->isConnected())) {
    if (bleHostReady() && s_client->isConnected()) {
      disconnectPersistentClient();
    }
  }
  waitPostDisconnectSettle(kPostDiscSettleMs);

  BLEDevice::setMTU(kWantMtu);
  if (s_client == nullptr) {
    s_client = BLEDevice::createClient();
    if (!s_client) return false;
    s_client->setClientCallbacks(&s_cliCb);
  }
#if defined(CONFIG_NIMBLE_ENABLED)
  configureWideInitiatorWindow(s_client);
#endif
  (void)s_client->setMTU(kWantMtu);
  return true;
}

bool finalizeConnectedGatt(const char* peerNameHint, int8_t rssiHint) {
  if (!s_client || !s_client->isConnected()) {
    return false;
  }
  const uint32_t gattT0 = millis();
  setStage(ST_LINK_TUNE);
  tuneLink();

  if (!s_client || !s_client->isConnected()) {
    s_lastDisconnectMs.store(nonzeroMs(millis()));
    return false;
  }

  setStage(ST_GATT_DISCOVERY);
#if defined(CONFIG_NIMBLE_ENABLED)
  uint16_t fastRxVal = 0U;
  uint16_t fastTxVal = 0U;
  if (!fastDiscoverAndSubscribeCobs(s_client->getConnId(), &fastRxVal, &fastTxVal)) {
    disconnectPersistentClient();
    return false;
  }
  BLERemoteCharacteristic* rxc = nullptr;
  BLERemoteCharacteristic* txc = nullptr;
#else
  BLERemoteService* svc = s_client->getService(BLEUUID(GD_BLE_SVC_COBS_UUID));
  if (!svc) {
    p4BleLogf("GATT getService(COBS) failed");
    disconnectPersistentClient();
    return false;
  }
  BLERemoteCharacteristic* rxc = svc->getCharacteristic(BLEUUID(GD_BLE_CHR_COBS_RX_UUID));
  BLERemoteCharacteristic* txc = svc->getCharacteristic(BLEUUID(GD_BLE_CHR_COBS_TX_UUID));
  if (!rxc || !txc) {
    p4BleLogf("GATT COBS RX/TX chr missing");
    disconnectPersistentClient();
    return false;
  }
  if (txc->canNotify()) {
    txc->registerForNotify(onCobsNotifyCb);
  }
#endif
  if (!s_client || !s_client->isConnected()) {
    disconnectPersistentClient();
    return false;
  }
  const uint16_t postDiscMtu = s_client->getMTU();
  if (postDiscMtu > s_negMtu) {
    s_negMtu = postDiscMtu;
  }
  if (s_negMtu < 23U) s_negMtu = 23U;
#if defined(CONFIG_NIMBLE_ENABLED)
  {
    const uint16_t h = s_client->getConnId();
    uint8_t tx = s_txPhy, rx = s_rxPhy;
    if (ble_gap_read_le_phy(h, &tx, &rx) == 0) {
      s_txPhy = tx;
      s_rxPhy = rx;
    }
  }
#endif

  if (peerNameHint && peerNameHint[0] && isGunkDongleName(peerNameHint)) {
    strncpy(s_peerName, peerNameHint, sizeof(s_peerName) - 1U);
    s_peerName[sizeof(s_peerName) - 1U] = '\0';
  }
  s_rssi.store(rssiHint);
  s_rssiMs         = millis();
  s_connectedAtMs  = nonzeroMs(s_rssiMs);
  s_phy2mRequested = false;
  if (s_clientIoMutex) (void)xSemaphoreTake(s_clientIoMutex, pdMS_TO_TICKS(100));
  s_chrRx = rxc;
  s_chrTx = txc;
#if defined(CONFIG_NIMBLE_ENABLED)
  s_fastCobsRxValHandle.store(fastRxVal);
  s_fastCobsTxValHandle.store(fastTxVal);
#endif
  s_connected.store(true);
  if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
  setStage(ST_CONNECTED);
  p4BleLogf("CONNECTED %s rssi=%d mtu=%u phy=%uM/%uM gattMs=%lu",
            s_peerName[0] ? s_peerName : "Gunk Dongle", static_cast<int>(rssiHint),
            static_cast<unsigned>(s_negMtu), static_cast<unsigned>(s_txPhy),
            static_cast<unsigned>(s_rxPhy), static_cast<unsigned long>(millis() - gattT0));
  return true;
}

void stopActiveScanOnWorker() {
  s_scanWantPeer.store(false);
  if (s_bleInited.load() && rawHostSynced()) {
    BLEScan* sc = BLEDevice::getScan();
    if (sc) {
      if (sc->isScanning()) {
        sc->stop();
      }
      sc->clearResults();
    }
  }
}

void workerDisconnect() {
  stopActiveScanOnWorker();
  const bool wasConn = s_connected.load() || (s_client != nullptr && bleHostReady() && s_client->isConnected());
  disconnectPersistentClient();
  g_dongle.clearBleLiveState();
  if (wasConn) {
    s_lastDisconnectMs.store(nonzeroMs(millis()));
  }
  if (!s_handheldBleOn.load()) {
    s_autoBindingNow.store(false);
    s_bindInFlight.store(false);
    s_pickerBusy.store(false);
    s_busy.store(false);
  }
  // Reset fail streak so HELLO_FAIL_6X / transient disconnects cleanly auto-reconnect after settle
  s_autoFailStreak    = 0U;
  s_passiveMissStreak = 0U;
  s_lastAutoMs        = nonzeroMs(millis());
  setStage(ST_IDLE);
}

// EHM-202-safe passive scan burst (no SCAN_REQ on air) for the saved "peer" MAC.
bool passiveBurstFindPeer(const char* targetAddrOverride = nullptr) {
  const char* want = (targetAddrOverride && targetAddrOverride[0]) ? targetAddrOverride : s_bondedAddr;
  if (!want || !want[0]) return false;
  strncpy(s_scanTargetAddr, want, sizeof(s_scanTargetAddr) - 1U);
  s_scanTargetAddr[sizeof(s_scanTargetAddr) - 1U] = '\0';
  BLEScan* scan = BLEDevice::getScan();
  if (!scan) return false;
  if (!s_peerSem) s_peerSem = xSemaphoreCreateBinary();
  if (!s_peerSem) return false;
  cancelPendingGapConnIfAny();
  if (scan->isScanning()) scan->stop();
  scan->setAdvertisedDeviceCallbacks(&s_peerScanCb, false, true);
  scan->setActiveScan(false);
#if defined(CONFIG_NIMBLE_ENABLED)
  scan->setDuplicateFilter(true);
#endif
  // 100% continuous 45 ms passive window catches 20-22.5 ms C6 Ch 38 ADV_IND on the very first rotation (~20-110 ms)
  scan->setInterval(45);
  scan->setWindow(45);
  (void)xSemaphoreTake(s_peerSem, 0);
  s_peerHit.store(false);
  s_scanWantPeer.store(true);
  setStage(ST_SCANNING);
  const uint32_t scanT0 = millis();
  p4BleLogf("SCAN start (passive, target=%s, peerName=\"%s\")",
            s_scanTargetAddr, s_peerName);
  bool hit = false;
  if (scan->start(0, nullptr, false)) {
    hit = (xSemaphoreTake(s_peerSem, pdMS_TO_TICKS(kPassiveBurstMs)) == pdTRUE) &&
          s_peerHit.load() && s_handheldBleOn.load() && !s_usbAttached.load();
  }
  s_scanWantPeer.store(false);
  if (scan->isScanning()) scan->stop();
  scan->setAdvertisedDeviceCallbacks(nullptr, false, true);
  scan->clearResults();
  s_scanTargetAddr[0] = '\0';
  if (hit) {
    p4BleLogf("SCAN hit name=\"%s\" addr=%s addrType=%u rssi=%d (+%lums) -> settle %lums",
              s_hitName[0] ? s_hitName : "?",
              s_hitAddrStr,
              static_cast<unsigned>(s_hitAddrType),
              static_cast<int>(s_hitRssi),
              static_cast<unsigned long>(millis() - scanT0),
              static_cast<unsigned long>(kPostScanSettleMs));
    vTaskDelay(pdMS_TO_TICKS(kPostScanSettleMs)); // 80 ms esp_hosted SDIO settle before connect()
  }
  return hit;
}

// 1-second active scan fallback on Core 0 when 2 consecutive passive bursts miss the saved MAC
// (e.g. BLEScan state after radio OFF/ON toggle, or seamless migration when a single "Gunk Dongle-XX"
// moved from a legacy/salted MAC back to its factory hardware MAC).
bool activeFallbackFindPeer() {
  if (!peerKnown() || !autoEligible()) return false;
  BLEScan* scan = BLEDevice::getScan();
  if (!scan) return false;
  cancelPendingGapConnIfAny();
  if (scan->isScanning()) scan->stop();
  scan->setAdvertisedDeviceCallbacks(nullptr, false, true);
  scan->setActiveScan(false); // EHM-202-safe: Gunk Dongle broadcasts Complete Local Name in primary ADV_IND
#if defined(CONFIG_NIMBLE_ENABLED)
  scan->setDuplicateFilter(true);
#endif
  scan->setInterval(48);
  scan->setWindow(45);
  setStage(ST_SCANNING);
  BLEScanResults* res = scan->start(1UL, false);
  if (scan->isScanning()) scan->stop();

  bool hit = false;
  if (res && autoEligible()) {
    bool                hasAddrMatch = false;
    bool                hasNameMatch = false;
    int                 gdCount      = 0;
    BLEAdvertisedDevice addrDev;
    BLEAdvertisedDevice nameDev;
    BLEAdvertisedDevice singleGdDev;

    const int cnt = res->getCount();
    for (int i = 0; i < cnt; ++i) {
      BLEAdvertisedDevice d = res->getDevice(i);
      if (!d.haveName() || !isGunkDongleName(d.getName().c_str())) continue;
      ++gdCount;
      if (gdCount == 1) {
        singleGdDev = d;
      }
      const String addr = d.getAddress().toString();
      if (strcasecmp(addr.c_str(), s_bondedAddr) == 0) {
        addrDev      = d;
        hasAddrMatch = true;
        break;
      }
      if (!hasNameMatch && s_peerName[0] != '\0' &&
          strcasecmp(d.getName().c_str(), s_peerName) == 0) {
        nameDev      = d;
        hasNameMatch = true;
      }
    }

    if (hasAddrMatch) {
      s_capturedAdv = addrDev;
      hit           = true;
    } else if (hasNameMatch) {
      s_capturedAdv = nameDev;
      hit           = true;
    } else if (gdCount == 1) {
      s_capturedAdv = singleGdDev;
      hit           = true;
    }
    if (hit) {
      const String aStr = s_capturedAdv.getAddress().toString();
      strncpy(s_hitAddrStr, aStr.c_str(), sizeof(s_hitAddrStr) - 1U);
      s_hitAddrStr[sizeof(s_hitAddrStr) - 1U] = '\0';
      s_hitAddrType = s_capturedAdv.getAddressType();
      const int r   = s_capturedAdv.getRSSI();
      s_hitRssi     = static_cast<int8_t>((r < -127) ? -127 : ((r > 0) ? 0 : r));
      if (s_capturedAdv.haveName()) {
        strncpy(s_hitName, s_capturedAdv.getName().c_str(), sizeof(s_hitName) - 1U);
        s_hitName[sizeof(s_hitName) - 1U] = '\0';
      } else {
        s_hitName[0] = '\0';
      }
    }
  }
  scan->clearResults();
  if (hit) {
    p4BleLogf("SCAN active-fallback hit name=\"%s\" addr=%s addrType=%u rssi=%d -> settle %lums",
              s_hitName[0] ? s_hitName : "?",
              s_hitAddrStr,
              static_cast<unsigned>(s_hitAddrType),
              static_cast<int>(s_hitRssi),
              static_cast<unsigned long>(kPostScanSettleMs));
    vTaskDelay(pdMS_TO_TICKS(kPostScanSettleMs)); // 80 ms esp_hosted SDIO settle before connect()
  }
  return hit;
}

void autoConnectStep() {
  if (!autoEligible() || s_connected.load()) return;
  waitPostDisconnectSettle(kPostDiscSettleMs);
  if (!autoEligible() || s_connected.load()) return;
  const uint32_t now = millis();
  if (s_lastAutoMs != 0U && (now - s_lastAutoMs) < autoRetryIntervalMs()) return;
  s_lastAutoMs = nonzeroMs(now);

  struct BusyGuard {
    BusyGuard() { s_busy.store(true); s_stateGen.fetch_add(1U); }
    ~BusyGuard() { s_busy.store(false); s_stateGen.fetch_add(1U); }
  } guard;

  const uint32_t stepT0 = millis();
  if (!ensureBleStack(false) || !bleHostReady()) {
    bumpAutoFail();
    return;
  }
  if (!autoEligible()) return;

  bool foundPeer = passiveBurstFindPeer();
  if (!foundPeer) {
    if (s_passiveMissStreak < 0xFFU) {
      s_passiveMissStreak = static_cast<uint8_t>(s_passiveMissStreak + 1U);
    }
    if (s_passiveMissStreak >= 2U && autoEligible()) {
      s_passiveMissStreak = 0U;
      foundPeer           = activeFallbackFindPeer();
    }
  } else {
    s_passiveMissStreak = 0U;
  }

  if (!foundPeer) {
    setStage(ST_IDLE);
    bumpAutoFail();
    return;
  }
  if (!autoEligible() || !ensureClientCreated(true)) {
    setStage(ST_IDLE);
    return;
  }
  BLEDevice::setMTU(kWantMtu);
  (void)s_client->setMTU(kWantMtu);
  setStage(ST_CONNECTING);
  bool connOk = connectAddrWith3500msTimeout(s_hitAddrStr, s_hitAddrType);
  for (uint8_t retry = 0U; !connOk && retry < 2U && autoEligible(); ++retry) {
    // Clean 220 ms esp_hosted SDIO VHCI settle after reattemptCancelTimerCb
    disconnectPersistentClient();
    vTaskDelay(pdMS_TO_TICKS(220));
    if (autoEligible() && ensureClientCreated(true)) {
      BLEDevice::setMTU(kWantMtu);
      (void)s_client->setMTU(kWantMtu);
      setStage(ST_CONNECTING);
      connOk = connectAddrWith3500msTimeout(s_hitAddrStr, s_hitAddrType);
    }
  }
  if (!connOk) {
    disconnectPersistentClient();
    s_lastDisconnectMs.store(nonzeroMs(millis()));
    setStage(ST_IDLE);
    bumpAutoFail();
    return;
  }
  const char* nm = (s_hitName[0] != '\0') ? s_hitName : nullptr;
  if (!finalizeConnectedGatt(nm, s_hitRssi)) {
    setStage(ST_IDLE);
    bumpAutoFail();
    return;
  }
  // Persist updated factory MAC, addrType, and "Gunk Dongle-XX" name automatically across migrations
  const uint8_t capType = s_hitAddrType;
  const char*   capName = (nm && nm[0]) ? nm : s_peerName;
  if (s_hitAddrStr[0] != '\0' &&
      (strcasecmp(s_hitAddrStr, s_bondedAddr) != 0 ||
       capType != s_bondedAddrType ||
       (capName && capName[0] && strcasecmp(capName, s_peerName) != 0))) {
    savePeerNvs(s_hitAddrStr, capType, capName);
  }
  if (s_usbAttached.load() || !s_handheldBleOn.load()) {
    workerDisconnect();
    return;
  }
  // Let gd_usb_cli (prio 12, Core 0) own pollHelloInfo() without concurrent COBS TX/RX collision!
  const uint32_t helloWaitT0 = millis();
  while (!g_dongle.isConnected() && s_connected.load() && !s_usbAttached.load() &&
         s_handheldBleOn.load() && (millis() - helloWaitT0) < 950UL) {
    vTaskDelay(pdMS_TO_TICKS(15));
  }
  const bool helloOk = g_dongle.isConnected();
  p4BleLogf("HELLO_INFO ok=%d totalStepMs=%lu name=\"%s\" addr=%s addrType=%u mtu=%u",
            helloOk ? 1 : 0, static_cast<unsigned long>(millis() - stepT0),
            s_peerName, s_hitAddrStr, static_cast<unsigned>(capType),
            static_cast<unsigned>(s_negMtu));
  s_autoFailStreak    = 0U;
  s_passiveMissStreak = 0U;
}

uint8_t pickStatusFor(const String& mfg, const char* addr) {
  (void)mfg;
  if (peerKnown() && strcasecmp(addr, s_bondedAddr) == 0) return GD_PICK_REPAIR;
  return GD_PICK_AVAILABLE;
}

void performBindCore(int idx);

void workerPickerScan() {
  struct PickGuard {
    ~PickGuard() {
      s_pickerBusy.store(false);
      s_busy.store(false);
      if (!s_connected.load() && peerKnown()) {
        s_autoFailStreak = 0U;
        s_lastAutoMs     = 0U;
      }
      s_stateGen.fetch_add(1U);
    }
  } guard;
  if (s_usbAttached.load()) {
    postUi(false, "UNPLUG USB-C TO SCAN BLUETOOTH");
    return;
  }
  if (!s_handheldBleOn.load()) {
    return;
  }
  if (!ensureBleStack(true)) return;
  if (!bleHostReady()) {
    postUi(false, "C6 BLE NOT READY");
    return;
  }

  // If already connected over BLE, disconnect cleanly and wait 400 ms so GunkDong resumes advertising!
  if (s_connected.load() || g_dongle.isConnected() || (s_client != nullptr && s_client->isConnected())) {
    disconnectPersistentClient();
    g_dongle.clearBleLiveState();
    s_lastDisconnectMs.store(nonzeroMs(millis()));
  }
  waitPostDisconnectSettle(kPostDiscSettleMs);
  if (!s_handheldBleOn.load()) return;

  BLEScan* scan = BLEDevice::getScan();
  if (!scan) {
    postUi(false, "BLE SCANNER INIT FAILED");
    return;
  }
  cancelPendingGapConnIfAny();
  if (scan->isScanning()) scan->stop();
  setStage(ST_SCANNING);
  scan->setAdvertisedDeviceCallbacks(nullptr, false, true);
  // CRITICAL EHM-202 FIX: NEVER send active SCAN_REQ bursts with duplicate filter disabled on P4 esp_hosted C6!
  // Gunk Dongle broadcasts Complete Local Name "Gunk Dongle-XX" inside its 25 B primary ADV_IND packet.
  scan->setActiveScan(false);
#if defined(CONFIG_NIMBLE_ENABLED)
  scan->setDuplicateFilter(true);
#endif
  scan->setInterval(48);
  scan->setWindow(45);
  const uint32_t scanSecs = s_autoBindSingle.load() ? 1UL : kPickerScanSecs;
  p4BleLogf("PICKER scan start (passive, secs=%lu, auto=%d, freeInt=%lu)",
            static_cast<unsigned long>(scanSecs), s_autoBindSingle.load() ? 1 : 0,
            static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  BLEScanResults* res = scan->start(scanSecs, false);
  if (scan->isScanning()) scan->stop();

  if (!s_handheldBleOn.load()) {
    scan->clearResults();
    setStage(ST_IDLE);
    return;
  }

  GdBlePickerEntry found[GD_BLE_PICKER_MAX] = {};
  int n = 0;
  if (res) {
    const BLEUUID cobsUuid(GD_BLE_SVC_COBS_UUID);
    const int cnt = res->getCount();
    for (int i = 0; i < cnt && n < GD_BLE_PICKER_MAX; ++i) {
      BLEAdvertisedDevice d = res->getDevice(i);
      const String mfg = d.haveManufacturerData() ? d.getManufacturerData() : String();
      const bool tagOk = false;
      const bool nameOk = d.haveName() && (strncasecmp(d.getName().c_str(), "Gunk Dongle", 11) == 0);
      if (!nameOk) continue;
      GdBlePickerEntry& e = found[n];
      const String addr = d.getAddress().toString();
      strncpy(e.addr, addr.c_str(), sizeof(e.addr) - 1U);
      if (d.haveName()) {
        strncpy(e.name, d.getName().c_str(), sizeof(e.name) - 1U);
      } else {
        snprintf(e.name, sizeof(e.name), "Gunk Dongle-%.5s", (addr.length() >= 17U) ? addr.c_str() + 12 : "????");
      }
      e.addrType = d.getAddressType();
      const int r = d.getRSSI();
      e.rssi     = static_cast<int8_t>((r < -127) ? -127 : ((r > 0) ? 0 : r));
      e.status   = tagOk ? pickStatusFor(mfg, e.addr) : GD_PICK_AVAILABLE;
      ++n;
    }
  }
  scan->clearResults();

  // Strongest first
  for (int i = 1; i < n; ++i) {
    GdBlePickerEntry key = found[i];
    int j = i - 1;
    while (j >= 0 && found[j].rssi < key.rssi) {
      found[j + 1] = found[j];
      --j;
    }
    found[j + 1] = key;
  }
  portENTER_CRITICAL(&s_pickMux);
  memcpy(s_pick, found, sizeof(s_pick));
  s_pickCount = n;
  portEXIT_CRITICAL(&s_pickMux);

  p4BleLogf("PICKER scan done found=%d (top=\"%s\" %s)",
            n, (n > 0) ? found[0].name : "NOT_FOUND_OR_BUSY", (n > 0) ? found[0].addr : "");
  if (n == 0 && s_uiWantsResult.exchange(false)) {
    postUi(false, "NO DONGLE FOUND (NOT_FOUND_OR_BUSY)");
  }
  vTaskDelay(pdMS_TO_TICKS(120)); // 120 ms esp_hosted SDIO VHCI settle after scan teardown
  const bool wantAuto = s_autoBindSingle.exchange(false);
  if (wantAuto && n == 1 && found[0].status != GD_PICK_IN_USE &&
      !s_usbAttached.load() && s_handheldBleOn.load()) {
    s_autoBindingNow.store(true);
    s_bindInFlight.store(true);
    s_stateGen.fetch_add(1U);
    performBindCore(0);
    s_autoBindingNow.store(false);
    s_bindInFlight.store(false);
    return;
  }
  setStage(ST_IDLE);
}

void workerBind(int idx) {
  struct BindGuard {
    ~BindGuard() {
      s_autoBindingNow.store(false);
      s_bindInFlight.store(false);
      s_pickerBusy.store(false);
      s_busy.store(false);
      if (!s_connected.load() && peerKnown()) {
        s_autoFailStreak = 0U;
        s_lastAutoMs     = 0U;
      }
      s_stateGen.fetch_add(1U);
    }
  } guard;
  performBindCore(idx);
}

void performBindCore(int idx) {
  GdBlePickerEntry e = {};
  bool valid = false;
  portENTER_CRITICAL(&s_pickMux);
  if (idx >= 0 && idx < s_pickCount) {
    e     = s_pick[idx];
    valid = true;
  }
  portEXIT_CRITICAL(&s_pickMux);
  if (!valid || !s_handheldBleOn.load()) return;
  if (e.status == GD_PICK_IN_USE) {
    postUi(false, "DONGLE IN USE BY ANOTHER UNIT");
    return;
  }
  if (s_usbAttached.load()) {
    postUi(false, "UNPLUG USB-C TO PAIR BLUETOOTH");
    return;
  }
  if (!ensureBleStack(true) || !bleHostReady()) {
    postUi(false, "C6 BLE NOT READY");
    return;
  }
  stopActiveScanOnWorker();
  if (s_connected.load() || (s_client != nullptr && s_client->isConnected())) {
    disconnectPersistentClient();
  }
  waitPostDisconnectSettle(kPostDiscSettleMs);
  if (!ensureClientCreated(true)) {
    postUi(false, "BLE CLIENT ALLOC FAILED");
    return;
  }
  const uint32_t bindT0 = millis();
  vTaskDelay(pdMS_TO_TICKS(kPostScanSettleMs));
  bool gattOk = false;
  if (ensureClientCreated(false)) {
    BLEDevice::setMTU(kWantMtu);
    (void)s_client->setMTU(kWantMtu);
    setStage(ST_CONNECTING);
    gattOk = connectAddrWith3500msTimeout(e.addr, e.addrType) && finalizeConnectedGatt(e.name, e.rssi);
  }
  if (!gattOk && s_handheldBleOn.load()) {
    disconnectPersistentClient();
    s_lastDisconnectMs.store(nonzeroMs(millis()));
    waitPostDisconnectSettle(kForceResetSettleMs);
    if (ensureClientCreated(true)) {
      BLEDevice::setMTU(kWantMtu);
      (void)s_client->setMTU(kWantMtu);
      setStage(ST_CONNECTING);
      gattOk = connectAddrWith3500msTimeout(e.addr, e.addrType) && finalizeConnectedGatt(e.name, e.rssi);
    }
  }
  if (!gattOk) {
    disconnectPersistentClient();
    setStage(ST_IDLE);
    postUi(false, "DONGLE CONNECT FAILED");
    return;
  }
  savePeerNvs(e.addr, e.addrType, e.name);

  // Wait briefly for gd_usb_cli (prio 12) to complete pollHelloInfo() without concurrent COBS collision
  const uint32_t bindHelloT0 = millis();
  while (!g_dongle.isConnected() && s_connected.load() && (millis() - bindHelloT0) < 450UL) {
    vTaskDelay(pdMS_TO_TICKS(15));
  }
  bool helloOk = g_dongle.isConnected();
  if (!helloOk) {
    helloOk = g_dongle.pollHelloInfo();
  }
  p4BleLogf("BIND HELLO_INFO ok=%d bindMs=%lu name=\"%s\" addr=%s addrType=%u",
            helloOk ? 1 : 0, static_cast<unsigned long>(millis() - bindT0),
            e.name, e.addr, static_cast<unsigned>(e.addrType));
  GdBleConfig cfg{};
  cfg.ble_enabled     = 1U;
  cfg.elm_ble_mode    = 1U;
  cfg.require_bonding = GD_BLE_BIND_HOST_REQ;
  cfg.passkey         = gdLocalHostBindId();
  (void)g_dongle.setDongleBleConfig(cfg); // best-effort LED hint; never reject or disconnect
  savePeerNvs(e.addr, e.addrType, e.name);
  s_dongleBleOn.store(true);
  {
    Preferences p;
    if (p.begin("gd_link", false)) {
      p.putUChar("dble", 1U);
      p.end();
    }
  }
  s_autoFailStreak = 0U;
  postUi(true, "CONNECTED %s", e.name);
}

void workerUnpair() {
  stopActiveScanOnWorker();
  if (g_dongle.isConnected() || s_connected.load()) {
    GdBleConfig cfg{};
    cfg.ble_enabled     = 1U;
    cfg.elm_ble_mode    = 1U;
    cfg.require_bonding = 0U;
    cfg.clear_bonds     = 1U;   // C6: bound_host_id = 0 (unbound)
    cfg.passkey         = 0U;
    (void)g_dongle.setDongleBleConfig(cfg);
  }
  wipePeerNvs();
  s_dongleBleOn.store(true);
  {
    Preferences p;
    if (p.begin("gd_link", false)) {
      p.putUChar("dble", 1U);
      p.end();
    }
  }
  portENTER_CRITICAL(&s_pickMux);
  s_pickCount = 0;
  portEXIT_CRITICAL(&s_pickMux);
  disconnectPersistentClient();
  g_dongle.clearBleLiveState();
  setStage(ST_IDLE);
  postUi(true, "DONGLE UNPAIRED");
}

void sampleRssiOnWorker() {
  const uint32_t now = millis();
  if (!s_connected.load() || !s_client || !bleHostReady() || (now - s_rssiMs) < 1000UL) return;
  if (s_client->isConnected()) {
    s_rssiMs = now;
#if defined(CONFIG_NIMBLE_ENABLED)
    (void)s_phy2mRequested;
    {
      uint8_t tx = s_txPhy, rx = s_rxPhy;
      if (ble_gap_read_le_phy(s_client->getConnId(), &tx, &rx) == 0) {
        s_txPhy = tx;
        s_rxPhy = rx;
      }
    }
#endif
    const uint16_t liveMtu = s_client->getMTU();
    if (liveMtu > 23U) {
      s_negMtu = liveMtu;
    }
    const int r = s_client->getRssi();
    if (r < 0 && r > -120) {
      s_rssi.store(static_cast<int8_t>(r));
    }
  }
}

void bleWorkerTask(void*) {
  vTaskDelay(pdMS_TO_TICKS(kShellSettleMs));
  loadPeerOnce();
  p4BleLogf("WORKER start paired=%d peer=\"%s\" addr=%s type=%u hble=%d",
            peerKnown() ? 1 : 0, s_peerName, s_bondedAddr,
            static_cast<unsigned>(s_bondedAddrType), s_handheldBleOn.load() ? 1 : 0);
  if (!s_usbAttached.load() && s_dongleBleOn.load() && s_handheldBleOn.load()) {
    if (ensureBleStack(false)) {
      autoConnectStep(); // Connect immediately on boot without an extra idle loop wait!
    }
  }
  for (;;) {
    superviseInit();
    sampleRssiOnWorker();
    if (!s_connectInFlight.load() && !s_scanWantPeer.load()) {
      flushBleLogToMountedSd();
    }

    const bool looking = autoEligible() && !s_connected.load();
    uint32_t waitMs = kIdlePollMs;
    if (looking) {
      uint32_t iv = autoRetryIntervalMs();
      const uint32_t lastDisc = s_lastDisconnectMs.load();
      if (lastDisc != 0U) {
        const uint32_t sinceDisc = millis() - lastDisc;
        if (sinceDisc < kPostDiscSettleMs) {
          const uint32_t rem = kPostDiscSettleMs - sinceDisc;
          if (rem > iv) iv = rem;
        }
      }
      waitMs = (iv == 0U) ? 10U : iv;
    }
    uint32_t bits = 0U;
    (void)xTaskNotifyWait(0U, 0xFFFFFFFFUL, &bits, pdMS_TO_TICKS(waitMs));
    if ((bits & kCmdDisconnect) || !s_handheldBleOn.load()) {
      if ((bits & kCmdDisconnect) || s_connected.load() ||
          (s_client != nullptr && bleHostReady() && s_client->isConnected())) {
        workerDisconnect();
        if (!s_radioReenablePending.load() && autoEligible()) {
          vTaskDelay(pdMS_TO_TICKS(kForceResetSettleMs));
        }
      } else if (!s_handheldBleOn.load()) {
        stopActiveScanOnWorker();
        g_dongle.clearBleLiveState();
        s_autoBindingNow.store(false);
        s_bindInFlight.store(false);
        s_pickerBusy.store(false);
        s_busy.store(false);
        setStage(ST_IDLE);
      }
    }
    if (s_radioReenablePending.exchange(false)) {
      if (s_handheldBleOn.load() && !s_usbAttached.load()) {
        // Only wait remaining time up to 170 ms if we just disconnected (so C6's 150 ms adv settle finishes);
        // if BT was already OFF >= 170 ms, C6 is already advertising -> 0 ms wait for instant < 2.0 s reconnect!
        const uint32_t lastDisc = s_lastDisconnectMs.load();
        if (lastDisc != 0U) {
          const uint32_t sinceDisc = millis() - lastDisc;
          if (sinceDisc < 170UL) {
            vTaskDelay(pdMS_TO_TICKS(170UL - sinceDisc));
          }
        }
        s_autoFailStreak    = 0U;
        s_passiveMissStreak = 0U;
        s_lastAutoMs        = 0U;
        s_lastDisconnectMs.store(0U);
      }
    }
    if (bits & kCmdUnpair) {
      workerUnpair();
    }
    if (bits & kCmdPickerScan) {
      workerPickerScan();
    }
    if (bits & kCmdBind) {
      workerBind(s_bindIdx.exchange(-1));
    }
    if ((s_usbAttached.load() || !s_handheldBleOn.load()) &&
        (s_connected.load() || (s_client != nullptr && bleHostReady() && s_client->isConnected()))) {
      workerDisconnect();
    }
    if (s_handheldBleOn.load() && !s_usbAttached.load()) {
      autoConnectStep();
    }
  }
}

bool postWorker(uint32_t cmd) {
  TaskHandle_t w = s_worker.load();
  if (!w) return false;
  (void)xTaskNotify(w, cmd, eSetBits);
  return true;
}
#else
bool postWorker(uint32_t cmd) {
  (void)cmd;
  return false;
}
#endif // GD_P4_BLE_OK

} // namespace

// =================================================================================================
// Lifecycle
// =================================================================================================
uint32_t gdLocalHostBindId() {
  static uint32_t s_id = 0U;
  if (s_id == 0U) {
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
      (void)esp_read_mac(mac, ESP_MAC_BASE);
    }
    uint32_t id = gunkdong_crc32_ieee(mac, sizeof(mac));
    s_id = (id == 0U) ? 0x47444831UL : id;
  }
  return s_id;
}

void gunkdongBleClientEarlyHeapReserve() {
#if GD_P4_BLE_OK
  if (s_shellArmed.load()) return;
  if (!s_clientIoMutex) {
    s_clientIoMutex = xSemaphoreCreateMutex();
  }
  if (!s_peerSem) {
    s_peerSem = xSemaphoreCreateBinary();
  }
  if (!s_bleRxRing) {
    s_bleRxRing = static_cast<uint8_t*>(
        heap_caps_calloc(1, kBleRxRingCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_bleRxRing) {
      s_bleRxRing = static_cast<uint8_t*>(
          heap_caps_calloc(1, kBleRxRingCap, MALLOC_CAP_8BIT));
    }
  }
  if (!s_workerStack) {
    s_workerStack = static_cast<StackType_t*>(
        heap_caps_aligned_alloc(16U, kWorkerStackBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  if (!s_sdLogRing) {
    s_sdLogRing = static_cast<char*>(
        heap_caps_calloc(1, kBleSdRingCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  if (!s_sdFlushChunk) {
    s_sdFlushChunk = static_cast<char*>(
        heap_caps_calloc(1, kBleFlushChunkCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  if (!s_workerTcb) {
    s_workerTcb = static_cast<StaticTask_t*>(
        heap_caps_calloc(1, sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  if (s_workerStack && s_workerTcb) {
    loadPeerOnce();
    s_shellArmed.store(true);
  } else {
    Serial.println("[BLE] Worker stack reserve failed (internal RAM) -> BLE shell disabled");
  }
#endif
}

void gunkdongBleClientStartShell() {
#if GD_P4_BLE_OK
  if (!s_shellArmed.load() || s_worker.load() != nullptr) return;
  if (s_rxDrainTask.load() == nullptr) {
    TaskHandle_t dh = nullptr;
    if (xTaskCreatePinnedToCore(bleRxDrainTaskEntry, "Task_BleRxDrain",
                                kRxDrainStackBytes / sizeof(StackType_t), nullptr,
                                kRxDrainPrio, &dh, kWorkerCore) == pdPASS) {
      s_rxDrainTask.store(dh);
    }
  }
  TaskHandle_t h = xTaskCreateStaticPinnedToCore(
      bleWorkerTask, "Task_BleWorker", kWorkerStackBytes / sizeof(StackType_t), nullptr,
      kWorkerPrio, s_workerStack, s_workerTcb, kWorkerCore);
  if (!h) {
    s_shellArmed.store(false);
    Serial.println("[BLE] Task_BleWorker create failed");
    return;
  }
  s_worker.store(h);
  s_stateGen.fetch_add(1U);
#endif
}

bool gunkdongBleClientShellActive() {
  return s_worker.load() != nullptr;
}

// =================================================================================================
// Lifetime 1-to-1 pairing & Thread-Safe Handheld Radio Control
// =================================================================================================
bool gunkdongBleClientHasPairedPeer() {
  return peerKnown();
}

bool gunkdongBleClientIsAutoConnecting() {
  return autoEligible() && !s_connected.load();
}

void gunkdongBleClientSetDongleBleEnabled(bool enabled) {
  loadPeerOnce();
  if (s_dongleBleOn.exchange(enabled) == enabled) return;
  Preferences p;
  if (p.begin("gd_link", false)) {
    p.putUChar("dble", enabled ? 1U : 0U);
    p.end();
  }
  if (enabled) {
    s_autoFailStreak = 0U;
    s_lastAutoMs     = 0U;
    (void)postWorker(kCmdKick);
  }
  s_stateGen.fetch_add(1U);
}

bool gunkdongBleClientDongleBleEnabled() {
  loadPeerOnce();
  return s_dongleBleOn.load();
}

void gunkdongBleClientSetHandheldBleEnabled(bool enabled) {
  loadPeerOnce();
  const bool prev = s_handheldBleOn.exchange(enabled);
  if (prev != enabled) {
    saveHandheldBleNvs(enabled);
    p4BleLogf("RADIO toggle enabled=%d", enabled ? 1 : 0);
  }
  if (!enabled) {
    s_radioReenablePending.store(false);
    // STRICT CORE-1 THREAD SAFETY: never touch BLEScan::stop() or BLEClient::disconnect() here;
    // wake passive scan semaphore, cancel any in-flight GAP connect timer, clear live BLE state,
    // and notify Core 0 Task_BleWorker to tear down and park cleanly with s_busy = false.
#if GD_P4_BLE_OK
    s_scanWantPeer.store(false);
    s_autoBindSingle.store(false);
    s_autoBindingNow.store(false);
    s_bindInFlight.store(false);
    s_pickerBusy.store(false);
    if (s_connectInFlight.load() && s_connTimer != nullptr) {
      (void)esp_timer_stop(s_connTimer);
      (void)esp_timer_start_once(s_connTimer, 50ULL);
    }
    if (s_peerSem) (void)xSemaphoreGive(s_peerSem);
#endif
    s_connected.store(false);
    requestBleRxRingFlush();
    g_dongle.clearBleLiveState();
    (void)postWorker(kCmdDisconnect);
  } else if (!prev) {
    s_autoFailStreak    = 0U;
    s_passiveMissStreak = 0U;
    s_lastAutoMs        = 0U;
    s_radioReenablePending.store(true);
    (void)postWorker(kCmdKick);
  }
  s_stateGen.fetch_add(1U);
}

bool gunkdongBleClientHandheldBleEnabled() {
  loadPeerOnce();
  return s_handheldBleOn.load();
}

void gunkdongBleClientSetHandheldPaused(bool paused) {
  gunkdongBleClientSetHandheldBleEnabled(!paused);
}

bool gunkdongBleClientIsHandheldPaused() {
  return !gunkdongBleClientHandheldBleEnabled();
}

void gunkdongBleClientSetPickerOpen(bool open) {
  const bool wasOpen = s_pickerOpen.exchange(open);
  if (wasOpen && !open && !s_connected.load() && peerKnown() && s_handheldBleOn.load()) {
    s_autoFailStreak = 0U;
    s_lastAutoMs     = 0U;
    (void)postWorker(kCmdKick);
  }
  s_stateGen.fetch_add(1U);
}

bool gunkdongBleClientRunPickerScan(bool autoBindSingle) {
  if (s_worker.load() == nullptr) {
    postUi(false, "BLE UNAVAILABLE IN THIS MODE");
    return false;
  }
  if (!gunkdongBleClientHandheldBleEnabled()) {
    gunkdongBleClientSetHandheldBleEnabled(true);
  }
  if (autoBindSingle) s_autoBindSingle.store(true);
  bool expected = false;
  if (!s_pickerBusy.compare_exchange_strong(expected, true)) return true;
  s_autoBindSingle.store(autoBindSingle);
  s_busy.store(true);
  s_uiWantsResult.store(true);
  s_stateGen.fetch_add(1U);
  return postWorker(kCmdPickerScan);
}

bool gunkdongBleClientPickerBusy() {
  return s_pickerBusy.load();
}

bool gunkdongBleClientIsAutoBinding() {
  return s_autoBindingNow.load();
}

bool gunkdongBleClientIsStackReady() {
  return s_bleInited.load();
}

int gunkdongBleClientGetPickerResults(GdBlePickerEntry* out, int maxOut) {
  int n = 0;
  portENTER_CRITICAL(&s_pickMux);
  n = s_pickCount;
  if (out && maxOut > 0) {
    const int cp = (n < maxOut) ? n : maxOut;
    memcpy(out, s_pick, static_cast<size_t>(cp) * sizeof(GdBlePickerEntry));
  }
  portEXIT_CRITICAL(&s_pickMux);
  return (maxOut > 0 && n > maxOut) ? maxOut : n;
}

bool gunkdongBleClientBindPeer(int idx) {
  if (s_worker.load() == nullptr || idx < 0 || idx >= GD_BLE_PICKER_MAX) return false;
  bool expBind = false;
  if (!s_bindInFlight.compare_exchange_strong(expBind, true)) return false;
  if (!gunkdongBleClientHandheldBleEnabled()) {
    gunkdongBleClientSetHandheldBleEnabled(true);
  }
  s_pickerBusy.store(true);
  s_busy.store(true);
  s_uiWantsResult.store(true);
  s_bindIdx.store(idx);
#if GD_P4_BLE_OK
  s_scanWantPeer.store(false);
  if (s_peerSem) (void)xSemaphoreGive(s_peerSem);
#endif
  s_stateGen.fetch_add(1U);
  return postWorker(kCmdBind);
}

void gunkdongBleClientUnpairPeer() {
  if (s_worker.load() != nullptr && postWorker(kCmdUnpair)) {
    return;
  }
  wipePeerNvs();
  s_connected.store(false);
  postUi(true, "DONGLE UNPAIRED");
}

void gunkdongBleClientSaveUsbPairedPeer(const char* addr, uint8_t addrType, const char* name) {
  if (!addr || !addr[0]) return;
  loadPeerOnce();
  if (strcasecmp(s_bondedAddr, addr) == 0 && s_bondedAddrType == addrType &&
      (!name || !name[0] || strcasecmp(s_peerName, name) == 0)) {
    return;
  }
  savePeerNvs(addr, addrType, name);
  p4BleLogf("USB-C auto-saved BLE peer name=\"%s\" addr=%s type=%u",
            s_peerName, s_bondedAddr, static_cast<unsigned>(s_bondedAddrType));
}

// =================================================================================================
// Legacy API
// =================================================================================================
GdWirelessBleMode gunkdongBleClientGetMode() {
  return (s_worker.load() != nullptr && gunkdongBleClientHandheldBleEnabled()) ? GD_WBLE_AUTO : GD_WBLE_OFF;
}

void gunkdongBleClientSetMode(GdWirelessBleMode mode, bool saveNvs) {
  (void)mode;
  (void)saveNvs;
}

bool gunkdongBleClientWasStartedThisBoot() {
  return s_bleStartedThisBoot.load();
}

bool gunkdongBleClientGetPairedPeer(char* macOut, size_t macCap, uint8_t* addrTypeOut) {
  loadPeerOnce();
  if (addrTypeOut) *addrTypeOut = s_bondedAddrType;
  if (macOut && macCap > 0U) {
    strncpy(macOut, s_bondedAddr, macCap - 1U);
    macOut[macCap - 1U] = '\0';
  }
  return s_bondedAddr[0] != '\0';
}

void gunkdongBleClientForgetPeer() {
  gunkdongBleClientUnpairPeer();
}

void gunkdongBleClientSetQuickDtcSession(bool active) {
  if (active) {
    s_autoFailStreak = 0U;
    s_lastAutoMs     = 0U;
    (void)postWorker(kCmdKick);
  }
}

bool gunkdongBleClientIsQuickDtcSessionActive() {
  return gunkdongBleClientIsAutoConnecting();
}

bool gunkdongBleClientRequestQuickDtcConnect(char* statusOut, size_t statusCap) {
  char dummy[4];
  if (!statusOut || statusCap == 0U) {
    statusOut = dummy;
    statusCap = sizeof(dummy);
  }
  if (s_connected.load()) {
    snprintf(statusOut, statusCap, "CONNECTED");
    return true;
  }
  if (!gunkdongBleClientHandheldBleEnabled()) {
    snprintf(statusOut, statusCap, "HANDHELD BT OFF");
    return false;
  }
  if (!peerKnown()) {
    snprintf(statusOut, statusCap, "CONNECT DONGLE");
    return false;
  }
  s_autoFailStreak = 0U;
  s_lastAutoMs     = 0U;
  (void)postWorker(kCmdKick);
  snprintf(statusOut, statusCap, "BLUETOOTH CONNECTING");
  return true;
}

bool gunkdongBleClientRequestPair(char* statusOut, size_t statusCap) {
  const bool ok = gunkdongBleClientRunPickerScan();
  if (statusOut && statusCap) {
    snprintf(statusOut, statusCap, ok ? "SCANNING FOR GUNK DONGLE..." : "BLE UNAVAILABLE");
  }
  return ok;
}

bool gunkdongBleClientIsConnected() {
  return s_connected.load();
}

bool gunkdongBleClientIsConnecting() {
  if (!s_handheldBleOn.load() || s_connected.load()) return false;
  if (s_pickerBusy.load()) return true;
  const uint32_t st = s_stage.load();
  return (st == ST_CONNECTING || st == ST_LINK_TUNE || st == ST_GATT_DISCOVERY);
}

bool gunkdongBleClientIsScanning() {
  return s_busy.load();
}

bool gunkdongBleClientIsReconnecting(bool usbAttached) {
  return !usbAttached && gunkdongBleClientIsAutoConnecting();
}

uint32_t gunkdongBleClientStateGen() {
  return s_stateGen.load();
}

const char* gunkdongBleClientStatusLabel() {
  loadPeerOnce();
  if (s_stackFailed.load()) return "C6 OFFLINE";
  if (!s_handheldBleOn.load()) return "BT OFF";
  if (s_connected.load()) return "CONNECTED";
  if (s_busy.load()) {
    switch (s_stage.load()) {
      case ST_PRECHECK:
      case ST_HOSTED_INIT:    return "STARTING C6...";
      case ST_CONNECTING:
      case ST_LINK_TUNE:
      case ST_GATT_DISCOVERY: return "CONNECTING...";
      default:                return "SCANNING...";
    }
  }
  if (s_bondedAddr[0] != '\0') {
    strncpy(s_statusLabel, s_bondedAddr, sizeof(s_statusLabel) - 1U);
    s_statusLabel[sizeof(s_statusLabel) - 1U] = '\0';
    return s_statusLabel;
  }
  return "NOT PAIRED";
}

int8_t gunkdongBleClientGetRssi() {
  return s_connected.load() ? s_rssi.load() : 0;
}

const char* gunkdongBleClientGetPeerName() {
  return s_peerName[0] ? s_peerName : "Gunk Dongle";
}

uint16_t gunkdongBleClientGetMtu() {
  return s_connected.load() ? s_negMtu : 0U;
}

bool gunkdongBleClientIs2MPhy() {
  return s_connected.load() && s_txPhy == kHciPhy2M && s_rxPhy == kHciPhy2M;
}

void gunkdongBleClientDisconnect() {
  // Core-safe: never touch BLEClient directly; signal Core 0 Task_BleWorker to disconnect & settle
#if GD_P4_BLE_OK
  s_scanWantPeer.store(false);
  if (s_peerSem) (void)xSemaphoreGive(s_peerSem);
#endif
  s_connected.store(false);
  requestBleRxRingFlush();
  (void)postWorker(kCmdDisconnect);
  s_stateGen.fetch_add(1U);
}

void gunkdongBleClientDisconnectForReboot() {
  // Disarm worker immediately so Core 0 never starts a new scan/connect mid-reboot
  s_shellArmed.store(false);
#if GD_P4_BLE_OK
  s_scanWantPeer.store(false);
  if (s_peerSem) (void)xSemaphoreGive(s_peerSem);
  const bool wasConn = s_connected.exchange(false);
  if (s_bleInited.load() && bleHostReady()) {
    BLEScan* sc = BLEDevice::getScan();
    if (sc && sc->isScanning()) {
      sc->stop();
    }
    if (s_clientIoMutex) (void)xSemaphoreTake(s_clientIoMutex, pdMS_TO_TICKS(100));
    BLEClient* c = s_client;
    s_chrRx = nullptr;
    s_chrTx = nullptr;
#if defined(CONFIG_NIMBLE_ENABLED)
    s_fastCobsRxValHandle.store(0U);
    s_fastCobsTxValHandle.store(0U);
#endif
    if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
    if (c && (wasConn || c->isConnected())) {
      c->disconnect();
      const uint32_t t0 = millis();
      while (c->isConnected() && (millis() - t0) < 120UL) {
        delay(5);
      }
      delay(60); // 60 ms HCI/SDIO flush so GunkDong resumes fast advertising immediately
    }
  }
#endif
  s_stateGen.fetch_add(1U);
}

bool gunkdongBleClientTakeUiEvent(char* msgOut, size_t msgCap, bool* okOut) {
  superviseInit();
  if (s_evtSeq == s_evtTakenSeq) return false;
  char tmp[sizeof(s_evtMsg)];
  bool ok = false;
  portENTER_CRITICAL(&s_evtMux);
  memcpy(tmp, s_evtMsg, sizeof(tmp));
  ok            = s_evtOk;
  s_evtTakenSeq = s_evtSeq;
  portEXIT_CRITICAL(&s_evtMux);
  tmp[sizeof(tmp) - 1U] = '\0';
  if (msgOut && msgCap) {
    strncpy(msgOut, tmp, msgCap - 1U);
    msgOut[msgCap - 1U] = '\0';
  }
  if (okOut) *okOut = ok;
  return true;
}

bool gunkdongBleClientWriteCobs(const uint8_t* wireBytes, size_t wireLen) {
#if !GD_P4_BLE_OK
  (void)wireBytes; (void)wireLen;
  return false;
#else
  if (!s_connected.load() || !wireBytes || wireLen == 0U || !bleHostReady()) {
    return false;
  }
  if (s_clientIoMutex && xSemaphoreTake(s_clientIoMutex, pdMS_TO_TICKS(60)) != pdTRUE) {
    return false;
  }
  BLEClient*               c   = s_client;
#if defined(CONFIG_NIMBLE_ENABLED)
  const uint16_t           rxH = s_fastCobsRxValHandle.load();
  if (!s_connected.load() || !c || rxH == 0U || !c->isConnected()) {
    s_connected.store(false);
    if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
    return false;
  }
  const uint16_t connH = c->getConnId();
  if (connH == BLE_HS_CONN_HANDLE_NONE) {
    s_connected.store(false);
    if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
    return false;
  }
#else
  BLERemoteCharacteristic* chr = s_chrRx;
  if (!s_connected.load() || !c || !chr || !c->isConnected()) {
    s_connected.store(false);
    if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
    return false;
  }
#endif
  // Dynamically refresh ATT MTU on every write so late MTU updates seamlessly upgrade from 20 B to 508 B!
  const uint16_t liveMtu = c->getMTU();
  if (liveMtu > 23U && liveMtu != s_negMtu) {
    s_negMtu = liveMtu;
  }
  const uint16_t effMtu = (liveMtu >= 23U) ? liveMtu : s_negMtu;
  uint16_t maxChunk = (effMtu > 23U) ? static_cast<uint16_t>(effMtu - 3U) : 20U;
  if (maxChunk > 508U) maxChunk = 508U;

  bool ok = true;
  size_t off = 0U;
  while (off < wireLen) {
    const size_t n = ((wireLen - off) > maxChunk) ? maxChunk : (wireLen - off);
#if defined(CONFIG_NIMBLE_ENABLED)
    int wrc = BLE_HS_ENOMEM;
    for (uint8_t attempt = 0U; attempt < 8U; ++attempt) {
      wrc = ble_gattc_write_no_rsp_flat(connH, rxH, wireBytes + off, static_cast<uint16_t>(n));
      if (wrc != BLE_HS_ENOMEM) break;
      vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (wrc != 0) {
      ok = false;
      break;
    }
#else
    if (!chr->writeValue(const_cast<uint8_t*>(wireBytes + off), n, false)) {
      ok = false;
      break;
    }
#endif
    off += n;
    if (off < wireLen) delayMicroseconds(500);
  }
  if (s_clientIoMutex) (void)xSemaphoreGive(s_clientIoMutex);
  return ok;
#endif
}

void gunkdongBleClientService(bool usbAttached) {
  superviseInit();
  const bool wasUsb = s_usbAttached.exchange(usbAttached);
  if (usbAttached) {
    if (!wasUsb) {
      requestBleRxRingFlush();            // M-3: immediately flush stale BLE SPSC ring on USB attach!
      if (s_connected.load()) {
        gunkdongBleClientDisconnect();    // wired USB-C GunkDong -> pure USB mode
      }
    }
    return;
  }
  if (wasUsb) {
    s_autoFailStreak = 0U;                // USB-C unplugged -> resume paired auto-connect now
    s_lastAutoMs     = 0U;
    (void)postWorker(kCmdKick);
    s_stateGen.fetch_add(1U);
  }
}

void gunkdongBleClientGetRxStats(uint32_t& outNotifsTotal, uint32_t& outRingDrops, bool resetCounts) {
  if (resetCounts) {
    outNotifsTotal = s_bleNotifTotal.exchange(0U, std::memory_order_relaxed);
    outRingDrops   = s_bleRxDrops.exchange(0U, std::memory_order_relaxed);
  } else {
    outNotifsTotal = s_bleNotifTotal.load(std::memory_order_relaxed);
    outRingDrops   = s_bleRxDrops.load(std::memory_order_relaxed);
  }
}

// ---- Boot helpers -------------------------------------------------------------------------------
void gunkdongBleClientBootDiagCapture() {
  if (s_crumb.magic == kCrumbMagic && s_crumb.stage < ST_COUNT) {
    s_prevCrumb   = s_crumb;
    s_prevCrumbOk = true;
  }
  memset(&s_crumb, 0, sizeof(s_crumb));
  s_crumb.magic = kCrumbMagic;
  s_crumb.stage = ST_IDLE;
  (void)esp_register_shutdown_handler(bleShutdownHook);
}

void gunkdongBleClientPrintBootDiag(Print& out) {
  if (!s_prevCrumbOk || s_prevCrumb.stage == ST_IDLE) {
    out.println("[BOOT] BLE breadcrumb: idle");
    return;
  }
  out.printf("[BOOT] BLE breadcrumb: last stage=%s at %lu ms, freeInt=%lu largestDma=%lu, esp_restart()=%s\n",
             stageName(s_prevCrumb.stage), static_cast<unsigned long>(s_prevCrumb.ms),
             static_cast<unsigned long>(s_prevCrumb.freeInt), static_cast<unsigned long>(s_prevCrumb.largestDma),
             s_prevCrumb.swRestart ? "YES" : "no");
}
