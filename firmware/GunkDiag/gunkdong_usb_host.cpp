#include <esp_system.h>
#include "gunkdong_usb_host.h"
#include "gunkdong_ble_client.h"
#include "gunkdong_blkx_host.h"
#include "error_log.h"
#include "board_hal.h"

#include <Preferences.h>
#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "usb/usb_host.h"
#include <stdio.h>
#include <string.h>

GunkDongUsbHost g_dongle;

namespace {

constexpr uint8_t kUsbClassCdcData = 0x0AU;
constexpr size_t  kMaxCobsRawLen   = sizeof(GunkCobsHdr) + sizeof(GunkIsotpPduHdr) + GD_ISOTP_MAX_LEN + 16U;
constexpr size_t  kMaxCobsWireLen  = kMaxCobsRawLen + (kMaxCobsRawLen / 254U) + 16U;
constexpr size_t  kUsbInBufSize    = 512U; // Exact multiple of both 64 (FS) and 512 (HS) MPS
constexpr size_t  kUsbOutBufSize   = 1024U;
constexpr size_t  kSnifferCap      = 96U;
constexpr size_t  kCanRxQueueDepth = 96U;
constexpr size_t  kKlineRxCap      = 512U;

usb_host_client_handle_t s_clientHdl     = nullptr;
volatile usb_device_handle_t s_devHdl    = nullptr;
usb_transfer_t*          s_ctrlXfer      = nullptr;
usb_transfer_t*          s_inXfer        = nullptr;
usb_transfer_t*          s_outXfer       = nullptr;

volatile uint8_t         s_pendingAddr   = 0;
volatile bool            s_devGoneFlag   = false;
volatile bool            s_ctrlDone      = false;
volatile bool            s_outBusy       = false;
volatile bool            s_needBusInit   = false;
// Persist 0.0V Desk Override across intentional ESP_RST_SW soft-reboots (Flasher / TCM / Gunk68K / Bench)
// while resetting to OFF on cold power-on or hardware pin reset.
static constexpr uint32_t kRtcBenchOvrMagic = 0x4744424FUL; // 'GDBO'
RTC_NOINIT_ATTR uint32_t  s_rtcBenchOvrMagic;
RTC_NOINIT_ATTR uint8_t   s_rtcBenchOvrFlag;
bool                      s_rtcBenchRestored = false;

inline bool gdResolveRtcBenchOverride(volatile bool* memberPtr) {
  if (!s_rtcBenchRestored) {
    s_rtcBenchRestored = true;
    if (esp_reset_reason() == ESP_RST_SW && s_rtcBenchOvrMagic == kRtcBenchOvrMagic) {
      *memberPtr = (s_rtcBenchOvrFlag != 0U);
    } else {
      s_rtcBenchOvrMagic = kRtcBenchOvrMagic;
      s_rtcBenchOvrFlag  = 0U;
      *memberPtr         = false;
    }
  }
  return *memberPtr;
}

inline void gdStoreRtcBenchOverride(volatile bool* memberPtr, bool enable) {
  s_rtcBenchRestored = true;
  *memberPtr         = enable;
  s_rtcBenchOvrMagic = kRtcBenchOvrMagic;
  s_rtcBenchOvrFlag  = enable ? 1U : 0U;
}

volatile uint8_t         s_uiWantedPolicy  = 0U;   // 0=QuietMain, 1=PassiveStats, 2=ActiveSubmenu
volatile bool            s_uiExclusiveAct  = false;
volatile bool            s_uiPolicyManaged = true;  // Silence-by-default on main-shell cold boot; overridden only by standalone/Tech2
uint8_t                  s_appliedPolicy   = 0xFFU;
bool                     s_appliedCarConn  = false;
bool                     s_exclArmed       = false;
bool                     s_busListenOnly[2] = {true, true};
volatile uint32_t        s_connectMs     = 0;

SemaphoreHandle_t        s_txMutex       = nullptr;
SemaphoreHandle_t        s_cmdMutex      = nullptr;
SemaphoreHandle_t        s_cacheMutex    = nullptr;
SemaphoreHandle_t        s_rspSem        = nullptr;
SemaphoreHandle_t        s_isotpSem      = nullptr;
SemaphoreHandle_t        s_isotpDoneSem  = nullptr;
SemaphoreHandle_t        s_outDoneSem    = nullptr;
portMUX_TYPE             s_stateMux      = portMUX_INITIALIZER_UNLOCKED;

uint8_t                  s_ctrlIntfNum   = 0;
uint8_t                  s_dataIntfNum   = 0;
bool                     s_claimedCtrl   = false;
bool                     s_claimedData   = false;
uint8_t                  s_epInAddr      = 0;
uint8_t                  s_epOutAddr     = 0;
uint16_t                 s_epInMps       = 64;
uint16_t                 s_epOutMps      = 64;

uint8_t                  s_seqCounter    = 1;

// Synchronous response waiter slot (sized for 1024 B Cable Bench echo + GdJobRecoveryState)
volatile uint8_t         s_waitSeq       = 0;
volatile uint8_t         s_waitCmd       = 0;
EXT_RAM_BSS_ATTR uint8_t s_waitBuf[1200];
volatile uint16_t        s_waitLen       = 0;
volatile bool            s_waitMatched   = false;

// Asynchronous 4-slot ISO-TP RX PDU ring (supports full 4,095 B blocks & lossless 0x78 + 0x74 bursts)
static constexpr uint8_t kIsotpHostRingCap = 4U;
static constexpr size_t  kIsotpSlotStride  = GD_ISOTP_MAX_LEN + 16U;
struct IsotpHostRxMeta {
  uint16_t len;
  uint32_t canId;
  uint8_t  bus;
};
uint8_t*                 s_isotpRxBuf      = nullptr;
IsotpHostRxMeta          s_isotpRingMeta[kIsotpHostRingCap]{};
volatile uint8_t         s_isotpRingHead   = 0U;
volatile uint8_t         s_isotpRingTail   = 0U;
volatile uint8_t         s_isotpRingCount  = 0U;
volatile uint8_t         s_isotpDoneStatus = GD_STATUS_OK;

// Raw CAN queues for SaabDiagVM::canReceiveFrame
QueueHandle_t            s_canRxQ[2]     = { nullptr, nullptr };
GunkDongUsbHost::RawCanRxHook   s_rawRxHook    = nullptr;
GunkDongUsbHost::Burst646RxHook s_burst646Hook = nullptr;
void*                           s_burst646Ctx  = nullptr;

// K-Line byte ring
EXT_RAM_BSS_ATTR uint8_t s_klineRing[kKlineRxCap];
volatile size_t          s_klineHead     = 0;
volatile size_t          s_klineTail     = 0;

// Sniffer ring & live state
GunkSnifferLine*         s_snifferRing   = nullptr;
size_t                   s_snifferWrite  = 0;
size_t                   s_snifferCount  = 0;

EXT_RAM_BSS_ATTR GunkDongLiveState s_live;
uint32_t                 s_lastPbusMs    = 0;
uint32_t                 s_lastIbusMs    = 0;
uint32_t                 s_lastKlineMs   = 0;
uint32_t                 s_lastEcmMs     = 0;
uint32_t                 s_fpsAccum      = 0;
uint32_t                 s_fpsWindowMs   = 0;
uint8_t                  s_baseline380[8]{};
bool                     s_hasBase380    = false;
uint8_t                  s_dongleBaseMac[6]{};
volatile bool            s_bleBindReqSeen = false;

// M-3: Isolated per-transport COBS streaming RX contexts (PSRAM-backed) + decode mutex
struct CobsRxCtx {
  uint8_t* encBuf = nullptr;
  size_t   encLen = 0U;
  uint8_t* decBuf = nullptr;
};
CobsRxCtx                s_usbRx{};
CobsRxCtx                s_bleRx{};
SemaphoreHandle_t        s_rxDecodeMutex = nullptr;
uint8_t*                 s_cobsTxRaw     = nullptr;
uint8_t*                 s_cobsTxWire    = nullptr;

// MicroSD CAN Log File
File                     s_sdLogFile;

// ---- Offline Dongle Settings Cache ("gd_dcache") -----------------------------------------------
constexpr uint32_t       kDongleCacheMagic = 0x47444331UL; // "GDC1"
bool                     s_dcacheLoaded    = false;
uint8_t                  s_dcacheDirty     = 0U;
bool                     s_dcacheHasLed    = false;
bool                     s_dcacheHasAuto   = false;
GdLedConfig              s_dcacheLed       = {};
GdAutonomousConfig       s_dcacheAuto      = {};
std::atomic<bool>        s_dcacheSyncEvt{false};

void ensureDongleCacheLoadedLocked() {
  if (s_dcacheLoaded) return;
  s_dcacheLoaded = true;
  Preferences p;
  if (p.begin("gd_dcache", true)) {
    if (p.getUInt("magic", 0U) == kDongleCacheMagic) {
      s_dcacheDirty   = p.getUChar("dirty", 0U);
      s_dcacheHasLed  = (p.getUChar("has_led", 0U) != 0U) &&
                        (p.getBytes("led", &s_dcacheLed, sizeof(s_dcacheLed)) == sizeof(s_dcacheLed));
      s_dcacheHasAuto = (p.getUChar("has_auto", 0U) != 0U) &&
                        (p.getBytes("auto", &s_dcacheAuto, sizeof(s_dcacheAuto)) == sizeof(s_dcacheAuto));
    }
    p.end();
  }
}

void saveDongleCacheNvsLocked(bool writeLed, bool writeAuto) {
  Preferences p;
  if (p.begin("gd_dcache", false)) {
    p.putUInt("magic", kDongleCacheMagic);
    p.putUChar("dirty", s_dcacheDirty);
    if (writeLed && s_dcacheHasLed) {
      p.putUChar("has_led", 1U);
      p.putBytes("led", &s_dcacheLed, sizeof(s_dcacheLed));
    }
    if (writeAuto && s_dcacheHasAuto) {
      p.putUChar("has_auto", 1U);
      p.putBytes("auto", &s_dcacheAuto, sizeof(s_dcacheAuto));
    }
    p.end();
  }
}

void healBusErrorsOnLiveRx(uint8_t busMask) {
  bool hadLatch = false;
  portENTER_CRITICAL(&s_stateMux);
  if ((s_live.timeoutBusMask & busMask) != 0U) {
    s_live.timeoutBusMask = static_cast<uint8_t>(s_live.timeoutBusMask & ~busMask);
    if (s_live.timeoutBusMask == 0U) {
      s_live.lastCmdTimeoutMs = 0U;
    }
    hadLatch = true;
  }
  if ((busMask & GD_ACT_PBUS) != 0U && s_live.pbusErrFlags != 0U) {
    s_live.pbusErrFlags = 0U;
    hadLatch = true;
  }
  if ((busMask & GD_ACT_IBUS) != 0U && s_live.ibusErrFlags != 0U) {
    s_live.ibusErrFlags = 0U;
    hadLatch = true;
  }
  portEXIT_CRITICAL(&s_stateMux);
  static uint32_t s_lastHealCheckMs = 0U;
  const uint32_t now = millis();
  if (hadLatch || (errorLogActiveAlertCount() > 0U && (now - s_lastHealCheckMs) >= 1000UL)) {
    s_lastHealCheckMs = (now != 0U) ? now : 1U;
    errorLogClearTransientBusErrors();
  }
}

size_t cobsEncode(const uint8_t* input, size_t length, uint8_t* output) {
  size_t readIdx  = 0;
  size_t writeIdx = 1;
  size_t codeIdx  = 0;
  uint8_t code    = 1;

  while (readIdx < length) {
    if (input[readIdx] == 0U) {
      output[codeIdx] = code;
      code = 1;
      codeIdx = writeIdx++;
      readIdx++;
    } else {
      output[writeIdx++] = input[readIdx++];
      code++;
      if (code == 0xFFU) {
        output[codeIdx] = code;
        code = 1;
        codeIdx = writeIdx++;
      }
    }
  }
  output[codeIdx] = code;
  return writeIdx;
}

size_t cobsDecode(const uint8_t* input, size_t length, uint8_t* output, size_t maxOut) {
  if (length == 0U) return 0U;
  size_t readIdx  = 0;
  size_t writeIdx = 0;

  while (readIdx < length) {
    const uint8_t code = input[readIdx];
    if (code == 0U || (readIdx + code) > length + 1U) {
      return 0U;
    }
    readIdx++;
    for (uint8_t i = 1; i < code; ++i) {
      if (readIdx >= length || writeIdx >= maxOut) return 0U;
      output[writeIdx++] = input[readIdx++];
    }
    if (code != 0xFFU && readIdx < length) {
      if (writeIdx >= maxOut) return 0U;
      output[writeIdx++] = 0U;
    }
  }
  return writeIdx;
}

void ctrlTransferCb(usb_transfer_t* xfer) {
  (void)xfer;
  s_ctrlDone = true;
}

void bulkOutTransferCb(usb_transfer_t* xfer) {
  (void)xfer;
  s_outBusy = false;
  if (s_outDoneSem) {
    xSemaphoreGive(s_outDoneSem);
  }
}

void bulkInTransferCb(usb_transfer_t* xfer) {
  if (!xfer) return;
  if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && xfer->actual_num_bytes > 0) {
    g_dongle.onBulkInBytes(xfer->data_buffer, static_cast<size_t>(xfer->actual_num_bytes));
  }
  usb_device_handle_t dev = s_devHdl;
  if (dev != nullptr && !s_devGoneFlag &&
      xfer->status != USB_TRANSFER_STATUS_NO_DEVICE &&
      xfer->status != USB_TRANSFER_STATUS_CANCELED) {
    xfer->device_handle    = dev;
    xfer->bEndpointAddress = s_epInAddr;
    xfer->num_bytes        = usb_round_up_to_mps(static_cast<int>(kUsbInBufSize), static_cast<int>(s_epInMps));
    (void)usb_host_transfer_submit(xfer);
  }
}

void clientEventCb(const usb_host_client_event_msg_t* eventMsg, void* arg) {
  (void)arg;
  if (!eventMsg) return;
  if (eventMsg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    esp_rom_printf("[GD-USB] NEW_DEV addr=%u\n", static_cast<unsigned>(eventMsg->new_dev.address));
    if (s_devHdl == nullptr) {
      s_pendingAddr = eventMsg->new_dev.address;
    }
  } else if (eventMsg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
    if (eventMsg->dev_gone.dev_hdl == s_devHdl) {
      esp_rom_printf("[GD-USB] DEV_GONE\n");
      s_devGoneFlag = true;
    }
  }
}

void closeActiveUsbDevice() {
  usb_device_handle_t dev = s_devHdl;
  if (!dev) return;
  s_devHdl = nullptr;

  if (s_epInAddr) {
    (void)usb_host_endpoint_halt(dev, s_epInAddr);
    (void)usb_host_endpoint_flush(dev, s_epInAddr);
  }
  if (s_epOutAddr) {
    (void)usb_host_endpoint_halt(dev, s_epOutAddr);
    (void)usb_host_endpoint_flush(dev, s_epOutAddr);
  }
  if (s_claimedData) {
    (void)usb_host_interface_release(s_clientHdl, dev, s_dataIntfNum);
    s_claimedData = false;
  }
  if (s_claimedCtrl && s_ctrlIntfNum != s_dataIntfNum) {
    (void)usb_host_interface_release(s_clientHdl, dev, s_ctrlIntfNum);
  }
  s_claimedCtrl = false;
  (void)usb_host_device_close(s_clientHdl, dev);
  s_epInAddr    = 0;
  s_epOutAddr   = 0;
  s_devGoneFlag = false;
  s_needBusInit = false;
  g_dongle.onUsbDisconnect();
}

bool tryOpenGunkDongAtAddr(uint8_t addr) {
  usb_device_handle_t dev = nullptr;
  if (usb_host_device_open(s_clientHdl, addr, &dev) != ESP_OK || !dev) {
    return false;
  }

  const usb_device_desc_t* devDesc = nullptr;
  if (usb_host_get_device_descriptor(dev, &devDesc) != ESP_OK || !devDesc) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }
  esp_rom_printf("[GD-USB] Probe addr=%u VID=0x%04X PID=0x%04X\n",
                 static_cast<unsigned>(addr),
                 static_cast<unsigned>(devDesc->idVendor),
                 static_cast<unsigned>(devDesc->idProduct));

  if (devDesc->idVendor != GUNKDONG_USB_VID || devDesc->idProduct != GUNKDONG_USB_PID) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  const usb_config_desc_t* cfgDesc = nullptr;
  if (usb_host_get_active_config_descriptor(dev, &cfgDesc) != ESP_OK || !cfgDesc) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  // Locate CDC Comm interface (0x02) and CDC Data interface (0x0A) Bulk IN/OUT endpoints
  // (explicitly preferring class 0x0A so ESP32-C6's composite 0xFF JTAG interface is never picked)
  int offset = 0;
  const usb_standard_desc_t* cur = reinterpret_cast<const usb_standard_desc_t*>(cfgDesc);
  uint8_t  foundCtrlIntf = 0;
  bool     haveCtrlIntf  = false;
  uint8_t  curIntfNum    = 0;
  uint8_t  curAlt        = 0;
  uint8_t  curClass      = 0;

  uint8_t  cdcDataIntf = 0, cdcDataAlt = 0, cdcEpIn = 0, cdcEpOut = 0;
  uint16_t cdcMpsIn    = 64, cdcMpsOut = 64;
  uint8_t  fbDataIntf  = 0, fbDataAlt  = 0, fbEpIn  = 0, fbEpOut  = 0;
  uint16_t fbMpsIn     = 64, fbMpsOut  = 64;

  while ((cur = usb_parse_next_descriptor(cur, cfgDesc->wTotalLength, &offset)) != nullptr) {
    if (cur->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
      const usb_intf_desc_t* intf = reinterpret_cast<const usb_intf_desc_t*>(cur);
      curIntfNum = intf->bInterfaceNumber;
      curAlt     = intf->bAlternateSetting;
      curClass   = intf->bInterfaceClass;
      if (intf->bInterfaceClass == USB_CLASS_COMM && !haveCtrlIntf) {
        foundCtrlIntf = intf->bInterfaceNumber;
        haveCtrlIntf  = true;
      }
    } else if (cur->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
      const usb_ep_desc_t* ep = reinterpret_cast<const usb_ep_desc_t*>(cur);
      if (USB_EP_DESC_GET_XFERTYPE(ep) == USB_TRANSFER_TYPE_BULK) {
        const bool isIn = USB_EP_DESC_GET_EP_DIR(ep) != 0;
        const uint16_t mps = USB_EP_DESC_GET_MPS(ep);
        if (curClass == kUsbClassCdcData) {
          if (isIn && cdcEpIn == 0) {
            cdcEpIn = ep->bEndpointAddress; cdcMpsIn = mps;
            cdcDataIntf = curIntfNum; cdcDataAlt = curAlt;
          } else if (!isIn && cdcEpOut == 0) {
            cdcEpOut = ep->bEndpointAddress; cdcMpsOut = mps;
            cdcDataIntf = curIntfNum; cdcDataAlt = curAlt;
          }
        } else {
          if (isIn && fbEpIn == 0) {
            fbEpIn = ep->bEndpointAddress; fbMpsIn = mps;
            fbDataIntf = curIntfNum; fbDataAlt = curAlt;
          } else if (!isIn && fbEpOut == 0) {
            fbEpOut = ep->bEndpointAddress; fbMpsOut = mps;
            fbDataIntf = curIntfNum; fbDataAlt = curAlt;
          }
        }
      }
    }
  }

  const bool useCdcData = (cdcEpIn != 0 && cdcEpOut != 0);
  const uint8_t  epIn          = useCdcData ? cdcEpIn     : fbEpIn;
  const uint8_t  epOut         = useCdcData ? cdcEpOut    : fbEpOut;
  const uint16_t mpsIn         = useCdcData ? cdcMpsIn    : fbMpsIn;
  const uint16_t mpsOut        = useCdcData ? cdcMpsOut   : fbMpsOut;
  const uint8_t  foundDataIntf = useCdcData ? cdcDataIntf : fbDataIntf;
  const uint8_t  foundDataAlt  = useCdcData ? cdcDataAlt  : fbDataAlt;

  if (epIn == 0 || epOut == 0) {
    esp_rom_printf("[GD-USB] Bulk endpoints missing\n");
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  s_ctrlIntfNum = haveCtrlIntf ? foundCtrlIntf : foundDataIntf;
  s_dataIntfNum = foundDataIntf;
  s_claimedCtrl = false;
  s_claimedData = false;

  if (usb_host_interface_claim(s_clientHdl, dev, s_dataIntfNum, foundDataAlt) != ESP_OK) {
    esp_rom_printf("[GD-USB] Failed to claim data intf %u\n", static_cast<unsigned>(s_dataIntfNum));
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }
  s_claimedData = true;

  if (s_ctrlIntfNum != s_dataIntfNum) {
    if (usb_host_interface_claim(s_clientHdl, dev, s_ctrlIntfNum, 0) == ESP_OK) {
      s_claimedCtrl = true;
    }
  } else {
    s_claimedCtrl = true;
  }

  s_epInAddr    = epIn;
  s_epOutAddr   = epOut;
  s_epInMps     = (mpsIn  > 0 && mpsIn  <= 512) ? mpsIn  : 64;
  s_epOutMps    = (mpsOut > 0 && mpsOut <= 512) ? mpsOut : 64;
  s_devGoneFlag = false;
  if (s_rxDecodeMutex) xSemaphoreTake(s_rxDecodeMutex, portMAX_DELAY);
  s_usbRx.encLen = 0U;
  if (s_rxDecodeMutex) xSemaphoreGive(s_rxDecodeMutex);
  s_devHdl      = dev;

  esp_rom_printf("[GD-USB] Claimed ctrl=%u data=%u epIn=0x%02X epOut=0x%02X\n",
                 static_cast<unsigned>(s_ctrlIntfNum),
                 static_cast<unsigned>(s_dataIntfNum),
                 static_cast<unsigned>(s_epInAddr),
                 static_cast<unsigned>(s_epOutAddr));

  // Assert CDC-ACM SET_CONTROL_LINE_STATE (0x22): wValue = 0x0001 (DTR=1, RTS=0)
  if (s_ctrlXfer) {
    usb_setup_packet_t* setup = reinterpret_cast<usb_setup_packet_t*>(s_ctrlXfer->data_buffer);
    setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    setup->bRequest      = 0x22;   // CDC SET_CONTROL_LINE_STATE
    setup->wValue        = 0x0001; // DTR = 1, RTS = 0 (do not pulse RTS reset)
    setup->wIndex        = s_ctrlIntfNum;
    setup->wLength       = 0;

    s_ctrlXfer->device_handle    = dev;
    s_ctrlXfer->bEndpointAddress = 0;
    s_ctrlXfer->callback         = ctrlTransferCb;
    s_ctrlXfer->num_bytes        = USB_SETUP_PACKET_SIZE;
    s_ctrlDone                   = false;
    if (usb_host_transfer_submit_control(s_clientHdl, s_ctrlXfer) == ESP_OK) {
      const uint32_t t0 = millis();
      while (!s_ctrlDone && (millis() - t0) < 250UL) {
        usb_host_client_handle_events(s_clientHdl, pdMS_TO_TICKS(5));
      }
    }
  }

  // Start Bulk IN continuous reader
  if (s_inXfer) {
    s_inXfer->device_handle    = dev;
    s_inXfer->bEndpointAddress = s_epInAddr;
    s_inXfer->callback         = bulkInTransferCb;
    s_inXfer->num_bytes        = usb_round_up_to_mps(static_cast<int>(kUsbInBufSize), static_cast<int>(s_epInMps));
    (void)usb_host_transfer_submit(s_inXfer);
  }

  portENTER_CRITICAL(&s_stateMux);
  s_live.usbAttached = true;
  portEXIT_CRITICAL(&s_stateMux);

  s_connectMs   = millis();
  s_needBusInit = true;
  return true;
}

// Dedicated non-blocking USB Host Client event pump so bulkOutTransferCb & bulkInTransferCb
// NEVER deadlock while pollHelloInfo() or app threads await synchronous COBS responses!
void usbEventPumpTaskEntry(void* arg) {
  usb_host_client_config_t cliCfg = {};
  cliCfg.is_synchronous    = false;
  cliCfg.max_num_event_msg = 8;
  cliCfg.async.client_event_callback = clientEventCb;
  cliCfg.async.callback_arg          = arg;

  if (usb_host_client_register(&cliCfg, &s_clientHdl) != ESP_OK) {
    esp_rom_printf("[GD-USB] usb_host_client_register FAILED\n");
    vTaskDelete(nullptr);
    return;
  }

  uint8_t addrList[4] = {};
  int numDevs = 0;
  if (usb_host_device_addr_list_fill(4, addrList, &numDevs) == ESP_OK && numDevs > 0) {
    s_pendingAddr = addrList[0];
  }

  uint32_t lastScanMs = 0;
  while (true) {
    (void)usb_host_client_handle_events(s_clientHdl, pdMS_TO_TICKS(15));

    if (s_devGoneFlag) {
      if (s_outDoneSem)   xSemaphoreGive(s_outDoneSem);
      if (s_rspSem)       xSemaphoreGive(s_rspSem);
      if (s_isotpDoneSem) xSemaphoreGive(s_isotpDoneSem);
      if (s_isotpSem)     xSemaphoreGive(s_isotpSem);
      const bool gotTx = (s_txMutex != nullptr) && (xSemaphoreTake(s_txMutex, pdMS_TO_TICKS(650)) == pdTRUE);
      closeActiveUsbDevice();
      if (gotTx)          xSemaphoreGive(s_txMutex);
      if (s_outDoneSem)   xSemaphoreGive(s_outDoneSem);
      if (s_rspSem)       xSemaphoreGive(s_rspSem);
      if (s_isotpDoneSem) xSemaphoreGive(s_isotpDoneSem);
      if (s_isotpSem)     xSemaphoreGive(s_isotpSem);
    }

    if (s_devHdl == nullptr && s_pendingAddr != 0) {
      const uint8_t addr = s_pendingAddr;
      s_pendingAddr = 0;
      (void)tryOpenGunkDongAtAddr(addr);
    }

    const uint32_t now = millis();
    if (s_devHdl == nullptr && (now - lastScanMs) >= 600UL) {
      lastScanMs = now;
      int n = 0;
      if (usb_host_device_addr_list_fill(4, addrList, &n) == ESP_OK && n > 0) {
        for (int i = 0; i < n; ++i) {
          if (tryOpenGunkDongAtAddr(addrList[i])) {
            break;
          }
        }
      }
    }
  }
}

void usbLibTaskEntry(void* arg) {
  static_cast<GunkDongUsbHost*>(arg)->usbLibTaskLoop();
}

void usbClientTaskEntry(void* arg) {
  static_cast<GunkDongUsbHost*>(arg)->usbClientTaskLoop();
}

} // namespace
#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
static bool allowAllUsbDevicesCb(const usb_device_desc_t* devDesc, uint8_t* bConfigurationValue) {
  (void)devDesc;
  (void)bConfigurationValue;
  return true;
}
#endif
bool GunkDongUsbHost::begin() {
  if (!s_txMutex)       s_txMutex       = xSemaphoreCreateMutex();
  if (!s_cmdMutex)      s_cmdMutex      = xSemaphoreCreateMutex();
  if (!s_cacheMutex)    s_cacheMutex    = xSemaphoreCreateMutex();
  if (!s_rxDecodeMutex) s_rxDecodeMutex = xSemaphoreCreateMutex();
  if (!s_rspSem)       s_rspSem       = xSemaphoreCreateBinary();
  if (!s_isotpSem)     s_isotpSem     = xSemaphoreCreateCounting(8, 0);
  if (!s_isotpDoneSem) s_isotpDoneSem = xSemaphoreCreateBinary();
  if (!s_outDoneSem)   s_outDoneSem   = xSemaphoreCreateBinary();
  if (!s_canRxQ[0])  s_canRxQ[0]  = xQueueCreate(kCanRxQueueDepth, sizeof(GunkRawCanFrame));
  if (!s_canRxQ[1])  s_canRxQ[1]  = xQueueCreate(kCanRxQueueDepth, sizeof(GunkRawCanFrame));

  auto allocPsram = [](size_t sz) -> uint8_t* {
    uint8_t* p = static_cast<uint8_t*>(heap_caps_calloc(1, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!p) p = static_cast<uint8_t*>(heap_caps_calloc(1, sz, MALLOC_CAP_8BIT));
    return p;
  };
  if (!s_usbRx.encBuf) s_usbRx.encBuf = allocPsram(kMaxCobsWireLen);
  if (!s_usbRx.decBuf) s_usbRx.decBuf = allocPsram(kMaxCobsRawLen);
  if (!s_bleRx.encBuf) s_bleRx.encBuf = allocPsram(kMaxCobsWireLen);
  if (!s_bleRx.decBuf) s_bleRx.decBuf = allocPsram(kMaxCobsRawLen);
  if (!s_cobsTxRaw)    s_cobsTxRaw    = allocPsram(kMaxCobsRawLen);
  if (!s_cobsTxWire)   s_cobsTxWire   = allocPsram(kMaxCobsWireLen);
  if (!s_isotpRxBuf)  s_isotpRxBuf  = allocPsram(kIsotpHostRingCap * kIsotpSlotStride);
  if (!s_snifferRing) {
    s_snifferRing = static_cast<GunkSnifferLine*>(
        heap_caps_calloc(kSnifferCap, sizeof(GunkSnifferLine), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_snifferRing) {
      s_snifferRing = static_cast<GunkSnifferLine*>(
          heap_caps_calloc(kSnifferCap, sizeof(GunkSnifferLine), MALLOC_CAP_8BIT));
    }
  }

usb_host_config_t hostCfg = {};
  hostCfg.skip_phy_setup = false;
  hostCfg.intr_flags     = ESP_INTR_FLAG_LEVEL1;
#ifdef CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
  hostCfg.enum_filter_cb = allowAllUsbDevicesCb;
#endif
  const esp_err_t err = usb_host_install(&hostCfg);

  (void)usb_host_transfer_alloc(64, 0, &s_ctrlXfer);
  (void)usb_host_transfer_alloc(kUsbInBufSize, 0, &s_inXfer);
  (void)usb_host_transfer_alloc(kUsbOutBufSize, 0, &s_outXfer);

  gdBlkxHostInit();
  xTaskCreatePinnedToCore(usbLibTaskEntry,       "gd_usb_lib", 8192, this, 18, nullptr, 0);
  xTaskCreatePinnedToCore(usbEventPumpTaskEntry, "gd_usb_evt", 8192, this, 17, nullptr, 0);
  xTaskCreatePinnedToCore(usbClientTaskEntry,    "gd_usb_cli", 8192, this, 12, nullptr, 0);
  return true;
}

void GunkDongUsbHost::usbLibTaskLoop() {
  while (true) {
    uint32_t eventFlags = 0;
    (void)usb_host_lib_handle_events(pdMS_TO_TICKS(50), &eventFlags);
  }
}

void GunkDongUsbHost::usbClientTaskLoop() {
  uint32_t lastHelloPollMs = 0;
  uint32_t lastHbPollMs    = 0;
  bool     wasReady        = false;
  uint8_t  lastLinkKind    = 0;     // 0 = none, 1 = USB, 2 = BLE (BLKX handshake is per link)
  uint32_t lastBlkxTryMs      = 0;
  uint32_t lastCacheSyncTryMs = 0;
  uint8_t  bleHelloFails   = 0;     // BLE peer refusing our bind id (re-bound elsewhere) -> drop link

  while (true) {
    const bool usbReady = (s_devHdl != nullptr && !s_devGoneFlag);
    if (usbReady && gunkdongBleClientIsConnected()) {
      // v2.4.6 Safety Rule: Immediately preempt/pause BLE client transport the instant wired USB-C OTG connects
      gunkdongBleClientDisconnect();
    }
    gunkdongBleClientService(usbReady);
    const bool bleReady = gunkdongBleClientIsConnected();
    const uint8_t linkKind = isBleLinkActive() ? 2U : (usbReady ? 1U : 0U);
    if (linkKind != lastLinkKind) {
      lastLinkKind       = linkKind;
      lastHelloPollMs    = 0;
      lastHbPollMs       = 0;
      lastBlkxTryMs      = 0;
      lastCacheSyncTryMs = 0;
      bleHelloFails      = 0;
      wasReady           = false;
      gdBlkxHostInvalidate();
    }

    if (!usbReady && !bleReady) {
      lastHelloPollMs = 0;
      lastHbPollMs    = 0;
      if (wasReady) {
        wasReady = false;
        liveDiagRawMode_ = false;
        streamRawReq_    = false;
        clearBleLiveState();
        errorLogRecord(GD_EVT_WARN, "DONGLE", "Gunk Dongle Disconnected", "USB-C OTG / BLE link dropped");
      }
      vTaskDelay(pdMS_TO_TICKS(40));
      continue;
    }

    const uint32_t now = millis();
    if (usbReady && (now - s_connectMs) < 80UL) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

      const bool needHello     = s_needBusInit || !wasReady || lastHelloPollMs == 0;
      // Over BLE (linkKind == 2U), C6 pushes compact 4 Hz GD_EVT_PIK_HEARTBEAT (24 B wire = <100 B/s);
      // only poll full GD_CMD_HEARTBEAT_STATUS every 4,000 ms for silicon temp / VIN / 0x380 fields!
      const uint32_t hbIntervalMs = (linkKind == 2U) ? 4000UL : 500UL;
      const bool needHb        = needHello || lastHbPollMs == 0 || (now - lastHbPollMs) >= hbIntervalMs;
    if (needHello || needHb) {
      bool linkOk = true;
      if (needHello) {
        lastHelloPollMs = (now != 0U) ? now : 1U;
        linkOk = pollHelloInfo();
      }
      if (linkOk && needHb) {
        lastHbPollMs = (now != 0U) ? now : 1U;
        linkOk = pollHeartbeatStatus(nullptr) || !needHello;
      }
      if (linkOk) {
        bleHelloFails = 0;
        if (!wasReady) {
          wasReady = true;
          portENTER_CRITICAL(&s_stateMux);
          s_live.lastConnectEdgeMs = (now != 0U) ? now : 1U;
          portEXIT_CRITICAL(&s_stateMux);
        }
        // Push offline-cached dirty Dongle Settings once on connect (15s retry cap prevents toast loops)
        if (getCachedDirtyMask() != 0U && isDongleWritableNow() &&
            (lastCacheSyncTryMs == 0U || (now - lastCacheSyncTryMs) >= 15000UL)) {
          lastCacheSyncTryMs = (now != 0U) ? now : 1U;
          (void)syncDirtyCacheToDongle();
        } else if (getCachedDirtyMask() == 0U) {
          lastCacheSyncTryMs = 0U;
        }
        if (s_needBusInit) {
          s_needBusInit   = false;
          s_appliedPolicy = 0xFFU;
          if (linkKind == 1U) {
            GdBleConfig bcfg = {};
            if (getDongleBleConfig(bcfg)) {
              gunkdongBleClientSetDongleBleEnabled(bcfg.ble_enabled != 0U);
              if (strncasecmp(bcfg.ble_name, "Gunk Dongle-", 12) == 0) {
                unsigned int tailByte = 0U;
                if (sscanf(bcfg.ble_name + 12, "%02x", &tailByte) == 1) {
                  uint64_t m48 = (static_cast<uint64_t>(s_dongleBaseMac[0]) << 40) |
                                 (static_cast<uint64_t>(s_dongleBaseMac[1]) << 32) |
                                 (static_cast<uint64_t>(s_dongleBaseMac[2]) << 24) |
                                 (static_cast<uint64_t>(s_dongleBaseMac[3]) << 16) |
                                 (static_cast<uint64_t>(s_dongleBaseMac[4]) << 8)  |
                                 static_cast<uint64_t>(s_dongleBaseMac[5]);
                  uint64_t bt48 = ((m48 + 2ULL) & 0xFFULL) == (tailByte & 0xFFU)
                                      ? (m48 + 2ULL)
                                      : ((m48 & ~0xFFULL) | (tailByte & 0xFFU));
                  char btMac[20] = {};
                  snprintf(btMac, sizeof(btMac), "%02x:%02x:%02x:%02x:%02x:%02x",
                           static_cast<unsigned>((bt48 >> 40) & 0xFFULL),
                           static_cast<unsigned>((bt48 >> 32) & 0xFFULL),
                           static_cast<unsigned>((bt48 >> 24) & 0xFFULL),
                           static_cast<unsigned>((bt48 >> 16) & 0xFFULL),
                           static_cast<unsigned>((bt48 >> 8)  & 0xFFULL),
                           static_cast<unsigned>(bt48 & 0xFFULL));
                  gunkdongBleClientSaveUsbPairedPeer(btMac, 0U, bcfg.ble_name);
                }
              }
            }
          }
        }
        // Enforce VBAT >= 8.0V car-presence gate + silent Main Menu + Submenu / Tech2 / Tool arming
        const bool carNow = isCarConnectedNow();
        if (s_uiPolicyManaged && !s_uiExclusiveAct) {
          const bool leavingTool = s_exclArmed;
          s_exclArmed = false;
          const uint8_t pol = carNow ? s_uiWantedPolicy : 0U;
          if (leavingTool || carNow != s_appliedCarConn || pol != s_appliedPolicy) {
            const bool enteringQuiet = leavingTool || (pol == 0U && s_appliedPolicy != 0U);
            s_appliedCarConn = carNow;
            s_appliedPolicy  = pol;
            // Release leftover app hwIsotp/$3E keepalives & diagLock whenever backing out to menus
            if (enteringQuiet) {
              (void)configureHwIsotp(0U, 0U, 0U, false, true, 0x00U, false, 2000U);
              (void)configureHwIsotp(1U, 0U, 0U, false, true, 0x00U, false, 2000U);
              (void)setDiagLock(false, false);
            }
            if (!carNow) {
              liveDiagRawMode_ = false;
              streamRawReq_    = false;
              (void)configureCanBus(0, 500000UL, false, true, false);
              (void)configureCanBus(1, 33333UL, false, true, false);
              (void)setSwcanMode(0, false, 0, 0, 0);
            } else {
              const bool listenOnly = (pol < 2U);
              const bool rawStream  = (linkKind != 2U) && (pol >= 1U);
              (void)configureCanBus(0, 500000UL, true, listenOnly, rawStream);
              (void)setSwcanMode(3, false, 0, 0, 0);
              (void)configureCanBus(1, 33333UL, true, listenOnly, rawStream);
            }
          }
        } else {
          // Gunk68K Card Emulator, Standalone Flasher/TCM/SaabDiag, or active diagnostic/flasher tool screen:
          // Keep transceivers asleep if unplugged (!carNow); arm active TX/RX + rawStream ONCE when carNow!
          s_appliedPolicy = 0xFFU;
          if (!carNow) {
            liveDiagRawMode_ = false;
            streamRawReq_    = false;
            if (s_exclArmed || s_appliedCarConn) {
              s_exclArmed      = false;
              s_appliedCarConn = false;
              (void)configureCanBus(0, 500000UL, false, true, false);
              (void)configureCanBus(1, 33333UL, false, true, false);
              (void)setSwcanMode(0, false, 0, 0, 0);
            }
          } else if (!s_exclArmed) {
            s_exclArmed      = true;
            s_appliedCarConn = true;
            const bool rawStream = (linkKind != 2U) && liveDiagRawMode_;
            (void)configureCanBus(0, 500000UL, true, false, rawStream);
            (void)setSwcanMode(3, false, 0, 0, 0);
            (void)configureCanBus(1, 33333UL, true, false, rawStream);
          }
        }
        // BLKX C6-local ISO-TP handshake (immediate on BLE Quick DTC connect when GD_CAP_BLKX is advertised)
        if (!gdBlkxHostIsVerified()) {
          GunkDongLiveState ls = {};
          getLiveState(ls);
          const uint32_t retryMs = (ls.capFlags & GD_CAP_BLKX) ? 1500UL : 15000UL;
          if (lastBlkxTryMs == 0 || (now - lastBlkxTryMs) >= retryMs) {
            lastBlkxTryMs = (now != 0U) ? now : 1U;
            (void)gdBlkxHostHello(linkKind == 2U);
          }
        }
      } else {
        if (linkKind == 2U && ++bleHelloFails >= 6U) {
          bleHelloFails = 0;
          wasReady      = false;
          clearBleLiveState();
          if (s_bleBindReqSeen) {
            s_bleBindReqSeen = false;
            Serial.println("[BLE] Dongle returned 0xB1D0 BIND_REQUIRED -> tap Dongle BOOT btn (<0.4s) or plug USB-C once!");
            errorLogRecord(GD_EVT_WARN, "BLE", "Tap Dongle BOOT Btn", "Tap Dongle BOOT (<0.4s) or plug USB-C once to pair");
          } else {
            Serial.println("[BLE] Disconnected (stage=HELLO_FAIL_6X)");
          }
          gunkdongBleClientDisconnect();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
      }
    }

    vTaskDelay(pdMS_TO_TICKS(40));
  }
}

void GunkDongUsbHost::clearBleLiveState() {
  s_appliedPolicy = 0xFFU;
  s_appliedCarConn = false;
  s_exclArmed = false;
  liveDiagRawMode_ = false;
  streamRawReq_ = false;
  if (s_devHdl != nullptr && !s_devGoneFlag) return;
  resetBleRxDecoder();
  portENTER_CRITICAL(&s_stateMux);
  const bool keepOverride = benchOverride_;
  memset(&s_live, 0, sizeof(s_live));
  benchOverride_ = keepOverride;
  s_lastPbusMs   = 0U;
  s_lastIbusMs   = 0U;
  s_lastKlineMs  = 0U;
  s_lastEcmMs    = 0U;
  portEXIT_CRITICAL(&s_stateMux);
}

void GunkDongUsbHost::resetBleRxDecoder() {
  if (s_rxDecodeMutex) (void)xSemaphoreTake(s_rxDecodeMutex, portMAX_DELAY);
  s_bleRx.encLen = 0U;
  if (s_rxDecodeMutex) (void)xSemaphoreGive(s_rxDecodeMutex);
}

void GunkDongUsbHost::onUsbDisconnect() {
  s_appliedPolicy = 0xFFU;
  s_appliedCarConn = false;
  s_exclArmed = false;
  liveDiagRawMode_ = false;
  streamRawReq_ = false;
  if (s_rxDecodeMutex) (void)xSemaphoreTake(s_rxDecodeMutex, portMAX_DELAY);
  s_usbRx.encLen = 0U;
  if (s_rxDecodeMutex) (void)xSemaphoreGive(s_rxDecodeMutex);
  portENTER_CRITICAL(&s_stateMux);
  const bool keepOverride = benchOverride_;
  memset(&s_live, 0, sizeof(s_live));
  benchOverride_ = keepOverride;
  portEXIT_CRITICAL(&s_stateMux);
}

namespace {
void feedCobsBytesToCtx(CobsRxCtx& ctx, const uint8_t* data, size_t len,
                        void (*onFrame)(void* self, const uint8_t* raw, size_t decLen),
                        void* self) {
  if (!ctx.encBuf || !ctx.decBuf || !data) return;
  for (size_t i = 0; i < len; ++i) {
    const uint8_t b = data[i];
    if (b == 0x00U) {
      if (ctx.encLen > 0U) {
        const size_t decLen = cobsDecode(ctx.encBuf, ctx.encLen, ctx.decBuf, kMaxCobsRawLen);
        if (decLen >= (sizeof(GunkCobsHdr) + sizeof(uint16_t))) {
          onFrame(self, ctx.decBuf, decLen);
        }
        ctx.encLen = 0U;
      }
    } else {
      if (ctx.encLen < kMaxCobsWireLen) {
        ctx.encBuf[ctx.encLen++] = b;
      } else {
        ctx.encLen = 0U;
      }
    }
  }
}
} // namespace

void GunkDongUsbHost::onBulkInBytes(const uint8_t* data, size_t len) {
  if (s_rxDecodeMutex) (void)xSemaphoreTake(s_rxDecodeMutex, portMAX_DELAY);
  feedCobsBytesToCtx(s_usbRx, data, len,
                     [](void* self, const uint8_t* raw, size_t decLen) {
                       static_cast<GunkDongUsbHost*>(self)->handleDecodedFrame(raw, decLen);
                     },
                     this);
  if (s_rxDecodeMutex) (void)xSemaphoreGive(s_rxDecodeMutex);
}

void GunkDongUsbHost::onBleRxBytes(const uint8_t* data, size_t len) {
  if (s_rxDecodeMutex) (void)xSemaphoreTake(s_rxDecodeMutex, portMAX_DELAY);
  feedCobsBytesToCtx(s_bleRx, data, len,
                     [](void* self, const uint8_t* raw, size_t decLen) {
                       static_cast<GunkDongUsbHost*>(self)->handleDecodedFrame(raw, decLen);
                     },
                     this);
  if (s_rxDecodeMutex) (void)xSemaphoreGive(s_rxDecodeMutex);
}

void GunkDongUsbHost::handleDecodedFrame(const uint8_t* raw, size_t len) {
  GunkCobsHdr hdr = {};
  memcpy(&hdr, raw, sizeof(hdr));
  if (hdr.magic0 != GD_COBS_MAGIC0 || hdr.magic1 != GD_COBS_MAGIC1 ||
      hdr.magic2 != GD_COBS_MAGIC2 || hdr.version != GD_COBS_VERSION) {
    return;
  }
  const size_t expectedTotal = sizeof(GunkCobsHdr) + static_cast<size_t>(hdr.payload_len) + sizeof(uint16_t);
  if (len != expectedTotal) return;

  uint16_t rxCrc = 0;
  memcpy(&rxCrc, raw + sizeof(GunkCobsHdr) + hdr.payload_len, sizeof(uint16_t));
  const uint16_t calcCrc = gunkdong_crc16_ccitt(raw, static_cast<uint32_t>(sizeof(GunkCobsHdr) + hdr.payload_len));
  if (rxCrc != calcCrc) return;

  const uint8_t* pay = raw + sizeof(GunkCobsHdr);
  const uint16_t payLen = hdr.payload_len;

  /* TX-only activity indicators */

  // BLKX asynchronous events (chunks / job seed / job done / stream ACK) go to the block client.
  if (hdr.cmd >= GD_EVT_BLKX_CHUNK && hdr.cmd <= GD_EVT_BLKX_STRM_ACK &&
      gdBlkxHostOnFrame(hdr.cmd, hdr.seq, pay, payLen)) {
    pulseRxTrafficFlash(GD_ACT_PBUS);
    return;
  }

  if (hdr.cmd == GD_EVT_PIK_HEARTBEAT && payLen >= sizeof(GunkPikHeartbeatEvt)) {
    GunkPikHeartbeatEvt hb = {};
    memcpy(&hb, pay, sizeof(hb));
    const uint32_t now = millis();
    const uint32_t nz  = (now != 0U) ? now : 1U;
    static uint16_t s_prevPrx16 = 0U;
    static uint16_t s_prevIrx16 = 0U;
    static uint8_t  s_prevKl8   = 0U;
    static bool     s_pikSeeded = false;
    uint16_t dPrx = 0U, dIrx = 0U;
    uint8_t  dKl  = 0U;
    if (!s_pikSeeded) {
      s_pikSeeded = true;
    } else {
      dPrx = static_cast<uint16_t>(hb.pbus_rx_cnt16 - s_prevPrx16);
      dIrx = static_cast<uint16_t>(hb.ibus_rx_cnt16 - s_prevIrx16);
      dKl  = static_cast<uint8_t>(hb.kline_cnt8 - s_prevKl8);
    }
    s_prevPrx16 = hb.pbus_rx_cnt16;
    s_prevIrx16 = hb.ibus_rx_cnt16;
    s_prevKl8   = hb.kline_cnt8;

    portENTER_CRITICAL(&s_stateMux);
    s_live.vbatMv  = hb.vbat_mv;
    s_live.hbFlags = hb.hb_flags;
    if ((hb.act_mask & (GD_PIK_ACT_PBUS_RX | GD_PIK_ACT_PBUS_ALIVE)) != 0U) {
      s_lastPbusMs = nz;
      s_live.pbusRxCount += dPrx;
    }
    if ((hb.act_mask & (GD_PIK_ACT_IBUS_RX | GD_PIK_ACT_IBUS_ALIVE)) != 0U) {
      s_lastIbusMs = nz;
      s_live.ibusRxCount += dIrx;
    }
    if ((hb.act_mask & (GD_PIK_ACT_KLINE_RX | GD_PIK_ACT_KLINE_TX)) != 0U) {
      s_lastKlineMs = nz;
      s_live.klineRxCount += dKl;
    }
    s_live.framesPerSec = static_cast<uint32_t>(dPrx + dIrx) * 4UL;
    portEXIT_CRITICAL(&s_stateMux);

    uint8_t rxAct = 0U;
    uint8_t txAct = 0U;
    if ((hb.act_mask & (GD_PIK_ACT_PBUS_RX | GD_PIK_ACT_PBUS_ALIVE)) != 0U) rxAct |= GD_ACT_PBUS;
    if ((hb.act_mask & (GD_PIK_ACT_IBUS_RX | GD_PIK_ACT_IBUS_ALIVE)) != 0U) rxAct |= GD_ACT_IBUS;
    if ((hb.act_mask & GD_PIK_ACT_KLINE_RX) != 0U)                          rxAct |= GD_ACT_K1;
    if ((hb.act_mask & GD_PIK_ACT_PBUS_TX) != 0U)                           txAct |= GD_ACT_PBUS;
    if ((hb.act_mask & GD_PIK_ACT_IBUS_TX) != 0U)                           txAct |= GD_ACT_IBUS;
    if ((hb.act_mask & GD_PIK_ACT_KLINE_TX) != 0U)                          txAct |= GD_ACT_K1;
    if (rxAct != 0U) {
      pulseRxTrafficFlash(rxAct);
      noteBusActivity(rxAct, 1200U);
      healBusErrorsOnLiveRx(rxAct);
    }
    if (txAct != 0U) {
      pulseTrafficFlash(txAct);
      noteBusActivity(txAct, 1200U);
    }
    return;
  }

  auto ingestOneRawCanFrame = [&](const GunkRawCanFrame& f) {
    const uint8_t actBit = (f.bus == GD_BUS_PBUS_500K) ? GD_ACT_PBUS : GD_ACT_IBUS;
    pulseRxTrafficFlash(actBit);
    noteBusActivity(actBit, 1200U);
    healBusErrorsOnLiveRx(actBit);
    recordSnifferAndSnoop(f);
    if (f.bus == GD_BUS_PBUS_500K && (f.can_id & 0x7FFU) == 0x646U) {
      Burst646RxHook bHook = nullptr;
      void*          bCtx  = nullptr;
      portENTER_CRITICAL(&s_stateMux);
      bHook = s_burst646Hook;
      bCtx  = s_burst646Ctx;
      portEXIT_CRITICAL(&s_stateMux);
      if (bHook) {
        bHook(f, bCtx);
        return;
      }
    }
    const RawCanRxHook hook = s_rawRxHook;
    if (hook) {
      hook(f);
    }
    if (f.bus <= 1U && s_canRxQ[f.bus]) {
      if (uxQueueSpacesAvailable(s_canRxQ[f.bus]) == 0) {
        GunkRawCanFrame drop;
        (void)xQueueReceive(s_canRxQ[f.bus], &drop, 0);
      }
      (void)xQueueSend(s_canRxQ[f.bus], &f, 0);
    }
  };

  if (hdr.cmd == GD_EVT_RAW_CAN_BATCH && payLen >= sizeof(GunkRawCanBatchHdr)) {
    GunkRawCanBatchHdr bh = {};
    memcpy(&bh, pay, sizeof(bh));
    const size_t availFrames = (payLen - sizeof(bh)) / sizeof(GunkRawCanFrame);
    const size_t nFrames     = (bh.count <= availFrames) ? bh.count : availFrames;
    for (size_t i = 0U; i < nFrames; ++i) {
      GunkRawCanFrame f = {};
      memcpy(&f, pay + sizeof(bh) + i * sizeof(GunkRawCanFrame), sizeof(f));
      ingestOneRawCanFrame(f);
    }
    return;
  }

  if (hdr.cmd == GD_EVT_RAW_CAN_RX && payLen >= sizeof(GunkRawCanFrame)) {
    GunkRawCanFrame f = {};
    memcpy(&f, pay, sizeof(f));
    ingestOneRawCanFrame(f);
    return;
  }

  if (hdr.cmd == GD_EVT_ISOTP_DONE && payLen >= sizeof(GunkStatusRsp)) {
    GunkStatusRsp dr = {};
    memcpy(&dr, pay, sizeof(dr));
    s_isotpDoneStatus = dr.status;
    if (s_isotpDoneSem) xSemaphoreGive(s_isotpDoneSem);
    return;
  }

  if (hdr.cmd == GD_EVT_ISOTP_RX && payLen >= sizeof(GunkIsotpPduHdr)) {
    GunkIsotpPduHdr ph = {};
    memcpy(&ph, pay, sizeof(ph));
    const uint16_t pduBytes = ph.pdu_len;
    if (pduBytes <= GD_ISOTP_MAX_LEN && (sizeof(ph) + pduBytes) <= payLen && s_isotpRxBuf) {
      const uint8_t actBit = (ph.bus == GD_BUS_PBUS_500K) ? GD_ACT_PBUS : GD_ACT_IBUS;
      pulseRxTrafficFlash(actBit);
      noteBusActivity(actBit, 1200U);
      healBusErrorsOnLiveRx(actBit);
      portENTER_CRITICAL(&s_stateMux);
      if (s_isotpRingCount >= kIsotpHostRingCap) {
        s_isotpRingHead = static_cast<uint8_t>((s_isotpRingHead + 1U) % kIsotpHostRingCap);
        s_isotpRingCount--;
      }
      const uint8_t wIdx = s_isotpRingTail;
      s_isotpRingTail = static_cast<uint8_t>((s_isotpRingTail + 1U) % kIsotpHostRingCap);
      s_isotpRingMeta[wIdx].len   = pduBytes;
      s_isotpRingMeta[wIdx].canId = ph.can_id;
      s_isotpRingMeta[wIdx].bus   = ph.bus;
      uint8_t* dst = s_isotpRxBuf + (static_cast<size_t>(wIdx) * kIsotpSlotStride);
      if (pduBytes > 0U) memcpy(dst, pay + sizeof(ph), pduBytes);
      s_isotpRingCount++;
      portEXIT_CRITICAL(&s_stateMux);
      if (s_isotpSem) xSemaphoreGive(s_isotpSem);
    }
    return;
  }

  if (hdr.cmd == GD_EVT_KLINE_RX && payLen >= sizeof(GunkKlineDataHdr)) {
    GunkKlineDataHdr kh = {};
    memcpy(&kh, pay, sizeof(kh));
    const uint16_t dlen = kh.data_len;
    if ((sizeof(kh) + dlen) <= payLen) {
      pulseRxTrafficFlash((kh.obd_pin == 8U) ? GD_ACT_K2 : GD_ACT_K1);
      const uint8_t* kb = pay + sizeof(kh);
      const uint32_t now = millis();
      portENTER_CRITICAL(&s_stateMux);
      s_lastKlineMs = now;
      if (kh.obd_pin == 8U) s_live.k2ActiveUntilMs = (now + 1200U) ? (now + 1200U) : 1U;
      else                  s_live.k1ActiveUntilMs = (now + 1200U) ? (now + 1200U) : 1U;
      s_live.klineRxCount += dlen;
      s_fpsAccum++;
      for (uint16_t i = 0; i < dlen; ++i) {
        const size_t nxt = (s_klineHead + 1U) % kKlineRxCap;
        if (nxt != s_klineTail) {
          s_klineRing[s_klineHead] = kb[i];
          s_klineHead = nxt;
        }
      }
      if (s_snifferRing) {
        GunkSnifferLine& sl = s_snifferRing[s_snifferWrite];
        sl.tsMs = now;
        sl.bus  = (kh.obd_pin == 8U) ? 3U : 2U;
        sl.id   = kh.obd_pin;
        sl.dlc  = (dlen > 12U) ? 12U : static_cast<uint8_t>(dlen);
        memcpy(sl.data, kb, sl.dlc);
        s_snifferWrite = (s_snifferWrite + 1U) % kSnifferCap;
        if (s_snifferCount < kSnifferCap) s_snifferCount++;
      }
      portEXIT_CRITICAL(&s_stateMux);
      healBusErrorsOnLiveRx((kh.obd_pin == 8U) ? GD_ACT_K2 : GD_ACT_K1);
    }
    return;
  }

  if (hdr.cmd == GD_RSP_HELLO_INFO && payLen >= sizeof(GunkHelloInfoRsp)) {
    GunkHelloInfoRsp info = {};
    memcpy(&info, pay, sizeof(info));
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_stateMux);
    s_live.usbAttached    = (s_devHdl != nullptr && !s_devGoneFlag);
    s_live.bleConnected   = gunkdongBleClientIsConnected();
    if (!s_live.protoReady) {
      s_live.lastConnectEdgeMs = (now != 0U) ? now : 1U;
    }
    s_live.protoReady     = true;
    s_live.fwMajor        = info.fw_major;
    s_live.fwMinor        = info.fw_minor;
    s_live.fwPatch        = info.fw_patch;
    s_live.hwRev          = info.hw_rev;
    s_live.capFlags       = info.cap_flags;
    s_live.vbatMv         = info.vbat_mv;
    memcpy(s_dongleBaseMac, info.mac, 6U);
    s_live.isOfficial     = (info.attest_tier == 1U) || ((info.cap_flags & GD_CAP_OFFICIAL_HW) != 0U);
    s_live.hasKline7      = (info.cap_flags & GD_CAP_KLINE7_POP) != 0U;
    s_live.hasKline8      = (info.cap_flags & GD_CAP_KLINE8_POP) != 0U;
    s_live.hasHvwu        = (info.cap_flags & GD_CAP_SWCAN_HVWU) != 0U;
    s_live.hasHwIsotp     = (info.cap_flags & GD_CAP_ISOTP_HW) != 0U;
    s_live.swcanMode      = info.swcan_mode;
    s_live.serialNum      = info.serial_num;
    s_live.pbusBitrate    = info.pbus_bitrate;
    s_live.ibusBitrate    = info.ibus_bitrate;
    s_live.activeKlinePin = info.active_kline_pin;
    memcpy(s_live.deviceName, info.device_name, sizeof(s_live.deviceName) - 1U);
    s_live.deviceName[sizeof(s_live.deviceName) - 1U] = '\0';
    portEXIT_CRITICAL(&s_stateMux);
  }

  if (hdr.cmd == GD_RSP_HEARTBEAT_STATUS && payLen >= sizeof(GunkDongTelemetryRsp)) {
    GunkDongTelemetryRsp t = {};
    memcpy(&t, pay, sizeof(t));
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_stateMux);
    s_live.activeMode      = t.active_mode;
    s_live.hbFlags         = t.hb_flags;
    s_live.vehProfile      = t.veh_profile;
    memcpy(s_live.detectedVehLabel, t.detected_veh_label, sizeof(s_live.detectedVehLabel) - 1U);
    s_live.detectedVehLabel[sizeof(s_live.detectedVehLabel) - 1U] = '\0';
    s_live.dongleTempC10   = t.mcu_temp_c10;
    s_live.mcuTempC10      = t.mcu_temp_c10;
    s_live.vbatMv          = t.vbat_mv;
    s_live.bleRssi         = (t.ble_rssi != 0) ? t.ble_rssi : gunkdongBleClientGetRssi();
    s_live.hasKline7       = (t.k1_hw_present != 0U);
    s_live.hasKline8       = (t.k2_hw_present != 0U);
    if (t.pbus_active) {
      s_lastPbusMs = now;
      s_lastEcmMs  = now;
      s_live.pbusActiveUntilMs = (now + 1200U) ? (now + 1200U) : 1U;
    }
    if (t.ibus_active) {
      s_lastIbusMs = now;
      s_live.ibusActiveUntilMs = (now + 1200U) ? (now + 1200U) : 1U;
    }
    s_live.pbusErrFlags    = t.pbus_active ? 0U : t.pbus_err_flags;
    s_live.ibusErrFlags    = t.ibus_active ? 0U : t.ibus_err_flags;
    s_live.autoKillLayer   = t.auto_kill_layer;
    s_live.autoCooldownSec = t.auto_cooldown_sec;
    s_live.activeLedRgb    = t.active_led_rgb;
    s_live.ign060Word      = t.ign060_word;
    s_live.ignKeyOn        = (t.ign060_word != 0U) && (t.pbus_active != 0U || t.ibus_active != 0U);
    if (t.rpm > 0U) {
      s_lastEcmMs    = now;
      s_live.liveRpm = t.rpm;
    } else if (!s_live.usbAttached || (now - s_lastEcmMs) >= 1200UL) {
      s_live.liveRpm = 0U;
    }
    s_live.liveSpeedKph10  = t.speed_kph10;
    s_live.coolantC        = t.coolant_c;
    s_live.ambientC        = t.ambient_c;
    s_live.fuelPct         = t.fuel_pct;
    s_live.gearPrndm       = t.gear_prndm;
    s_live.doorMask        = t.door_mask;
    memcpy(s_live.last0x380, t.bulb380, 8U);
    if (t.snooped_vin[0] != '\0') {
      memcpy(s_live.snoopedVin, t.snooped_vin, 17U);
      s_live.snoopedVin[17] = '\0';
    }
    portEXIT_CRITICAL(&s_stateMux);
    uint8_t healMask = 0U;
    if (t.pbus_active) healMask |= GD_ACT_PBUS;
    if (t.ibus_active) healMask |= GD_ACT_IBUS;
    if (healMask != 0U) {
      healBusErrorsOnLiveRx(healMask);
    }
  }

  if (hdr.cmd == GD_RSP_STATUS && payLen >= sizeof(GunkStatusRsp)) {
    GunkStatusRsp srChk = {};
    memcpy(&srChk, pay, sizeof(srChk));
    if (srChk.status == GD_STATUS_ERR_BUSY && srChk.detail == GD_DETAIL_BIND_REQUIRED) {
      s_bleBindReqSeen = true;
    }
  }
  if (hdr.seq == s_waitSeq && (hdr.cmd == s_waitCmd || hdr.cmd == GD_RSP_STATUS)) {
    const uint16_t cp = (payLen > sizeof(s_waitBuf)) ? sizeof(s_waitBuf) : payLen;
    if (cp > 0) memcpy(s_waitBuf, pay, cp);
    s_waitLen     = cp;
    s_waitCmd     = hdr.cmd;
    s_waitMatched = true;
    if (s_rspSem) xSemaphoreGive(s_rspSem);
  }
}

void GunkDongUsbHost::recordSnifferAndSnoop(const GunkRawCanFrame& f) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_stateMux);
  s_fpsAccum++;
  if ((now - s_fpsWindowMs) >= 1000UL) {
    s_live.framesPerSec = s_fpsAccum;
    s_fpsAccum    = 0;
    s_fpsWindowMs = now;
  }

  if (f.bus == 0U) {
    s_lastPbusMs = now;
    s_live.pbusRxCount++;
    if (f.can_id == 0x110U && f.dlc >= 4U) {
      s_lastEcmMs = now;
      const uint16_t rawRpm = static_cast<uint16_t>((static_cast<uint16_t>(f.data[1]) << 8) | f.data[2]);
      s_live.liveRpm = (rawRpm < 32000U) ? (rawRpm / 4U) : 0U;
      s_live.ignKeyOn = true;
    } else if (f.can_id == 0x1A0U && f.dlc >= 4U) {
      s_lastEcmMs = now;
      s_live.liveSpeedKph10 = static_cast<uint16_t>((static_cast<uint16_t>(f.data[2]) << 8) | f.data[3]);
    } else if (f.can_id == 0x7E8U) {
      s_lastEcmMs = now;
    }
  } else {
    s_lastIbusMs = now;
    s_live.ibusRxCount++;
    if (f.can_id == 0x060U && f.dlc >= 3U) {
      s_live.ignKeyOn = ((f.data[1] & 0xC0U) != 0U) || (f.data[0] != 0U);
    }
  }

  if (f.can_id == 0x380U && f.dlc >= 4U) {
    s_live.seen0x380 = true;
    memcpy(s_live.last0x380, f.data, 8);
    if (!s_hasBase380) {
      memcpy(s_baseline380, f.data, 8);
      s_hasBase380 = true;
    } else {
      uint32_t diff = 0;
      for (uint8_t i = 0; i < 4U && i < f.dlc; ++i) {
        const uint8_t newlyAsserted = static_cast<uint8_t>(f.data[i] & ~s_baseline380[i]);
        diff |= (static_cast<uint32_t>(newlyAsserted) << (i * 8U));
      }
      s_live.bulbFaultMask380 |= diff;
    }
  }

  if (s_snifferRing) {
    GunkSnifferLine& sl = s_snifferRing[s_snifferWrite];
    sl.tsMs = now;
    sl.bus  = f.bus;
    sl.id   = f.can_id;
    sl.dlc  = (f.dlc > 8U) ? 8U : f.dlc;
    memcpy(sl.data, f.data, 8);
    s_snifferWrite = (s_snifferWrite + 1U) % kSnifferCap;
    if (s_snifferCount < kSnifferCap) s_snifferCount++;
  }
  portEXIT_CRITICAL(&s_stateMux);

  if (sdLogActive_ && s_sdLogFile) {
    char line[96];
    const int n = snprintf(line, sizeof(line), "%lu,%s,0x%03lX,%u,%02X%02X%02X%02X%02X%02X%02X%02X\n",
                           static_cast<unsigned long>(now),
                           (f.bus == 0U) ? "PBUS" : "IBUS",
                           static_cast<unsigned long>(f.can_id),
                           static_cast<unsigned>(f.dlc),
                           f.data[0], f.data[1], f.data[2], f.data[3],
                           f.data[4], f.data[5], f.data[6], f.data[7]);
    if (n > 0) {
      s_sdLogFile.write(reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
    }
  }
}

bool GunkDongUsbHost::sendCobsPacket(uint8_t cmd, uint8_t seq, const void* payload, uint16_t payloadLen) {
  const bool useBle = (!s_devHdl || s_devGoneFlag || gunkdongBleClientGetMode() == GD_WBLE_BLE_ONLY) &&
                      gunkdongBleClientIsConnected();
  if (!useBle && (!s_devHdl || s_devGoneFlag || !s_outXfer)) {
    return false;
  }
  if (!s_cobsTxRaw || !s_cobsTxWire || !s_txMutex) {
    return false;
  }
  if ((sizeof(GunkCobsHdr) + payloadLen + sizeof(uint16_t)) > kMaxCobsRawLen) {
    return false;
  }
  if (xSemaphoreTake(s_txMutex, pdMS_TO_TICKS(600)) != pdTRUE) {
    return false;
  }

  GunkCobsHdr hdr = {};
  hdr.magic0      = GD_COBS_MAGIC0;
  hdr.magic1      = GD_COBS_MAGIC1;
  hdr.magic2      = GD_COBS_MAGIC2;
  hdr.version     = GD_COBS_VERSION;
  hdr.cmd         = cmd;
  hdr.seq         = seq;
  hdr.payload_len = payloadLen;

  memcpy(s_cobsTxRaw, &hdr, sizeof(hdr));
  if (payloadLen > 0 && payload != nullptr) {
    memcpy(s_cobsTxRaw + sizeof(hdr), payload, payloadLen);
  }
  const uint32_t crcSpan = static_cast<uint32_t>(sizeof(hdr) + payloadLen);
  const uint16_t crc     = gunkdong_crc16_ccitt(s_cobsTxRaw, crcSpan);
  memcpy(s_cobsTxRaw + crcSpan, &crc, sizeof(crc));

  // Prepend 0x00 sync delimiter to flush boot noise and arm COBS auto-detection cleanly
  size_t wireLen = 0;
  s_cobsTxWire[wireLen++] = 0x00U;
  wireLen += cobsEncode(s_cobsTxRaw, crcSpan + sizeof(crc), s_cobsTxWire + wireLen);
  s_cobsTxWire[wireLen++] = 0x00U;

  if (useBle) {
    const bool bleOk = gunkdongBleClientWriteCobs(s_cobsTxWire, wireLen);
    if (bleOk && cmd != GD_CMD_HEARTBEAT_STATUS) {
      pulseTrafficFlash(GD_ACT_BLE);
    }
    xSemaphoreGive(s_txMutex);
    return bleOk;
  }

  usb_device_handle_t dev = s_devHdl;
  if (!dev || s_devGoneFlag) {
    xSemaphoreGive(s_txMutex);
    return false;
  }

  bool ok = true;
  size_t sent = 0;
  while (sent < wireLen) {
    dev = s_devHdl;
    if (!dev || s_devGoneFlag) { ok = false; break; }
    const size_t chunk = ((wireLen - sent) > kUsbOutBufSize) ? kUsbOutBufSize : (wireLen - sent);
    memcpy(s_outXfer->data_buffer, s_cobsTxWire + sent, chunk);
    s_outXfer->device_handle    = dev;
    s_outXfer->bEndpointAddress = s_epOutAddr;
    s_outXfer->callback         = bulkOutTransferCb;
    const bool isLastChunk = ((sent + chunk) >= wireLen);
    const uint16_t mps = (s_epOutMps != 0U) ? s_epOutMps : 64U;
    s_outXfer->num_bytes        = static_cast<int>(chunk);
    s_outXfer->flags            = (isLastChunk && ((chunk % mps) == 0U)) ? USB_TRANSFER_FLAG_ZERO_PACK : 0U;

    (void)xSemaphoreTake(s_outDoneSem, 0);
    s_outBusy = true;
    if (usb_host_transfer_submit(s_outXfer) != ESP_OK) {
      s_outBusy = false;
      ok = false;
      break;
    }
    if (xSemaphoreTake(s_outDoneSem, pdMS_TO_TICKS(500)) != pdTRUE ||
        s_outXfer->status != USB_TRANSFER_STATUS_COMPLETED) {
      s_outBusy = false;
      ok = false;
      break;
    }
    sent += chunk;
  }

  xSemaphoreGive(s_txMutex);
  return ok;
}

bool GunkDongUsbHost::sendOneWay(uint8_t cmd, const void* req, uint16_t reqLen) {
  const bool linkUp = ((s_devHdl != nullptr && !s_devGoneFlag) || gunkdongBleClientIsConnected());
  if (!linkUp || !s_cmdMutex) return false;
  if (xSemaphoreTake(s_cmdMutex, pdMS_TO_TICKS(1500)) != pdTRUE) return false;
  uint8_t seq = ++s_seqCounter;
  if (seq == 0U) seq = ++s_seqCounter;
  const bool ok = sendCobsPacket(cmd, seq, req, reqLen);
  xSemaphoreGive(s_cmdMutex);
  return ok;
}

bool GunkDongUsbHost::sendCmdWaitRsp(uint8_t cmd, const void* reqPayload, uint16_t reqLen,
                                     uint8_t expectedRspCmd, void* rspBuf, uint16_t rspCap,
                                     uint16_t& outRspLen, uint32_t timeoutMs) {
  outRspLen = 0;
  const bool linkUp = ((s_devHdl != nullptr && !s_devGoneFlag) || gunkdongBleClientIsConnected());
  if (!linkUp || !s_cmdMutex) return false;
  if (isBleLinkActive() && timeoutMs < 1000UL) timeoutMs = 1000UL;
  if (xSemaphoreTake(s_cmdMutex, pdMS_TO_TICKS(2500)) != pdTRUE) return false;

  uint8_t seq = ++s_seqCounter;
  if (seq == 0U) seq = ++s_seqCounter;
  (void)xSemaphoreTake(s_rspSem, 0);
  s_waitMatched = false;
  s_waitLen     = 0;
  s_waitCmd     = expectedRspCmd;
  s_waitSeq     = seq;

  bool ok = sendCobsPacket(cmd, seq, reqPayload, reqLen);
  if (ok) {
    if (xSemaphoreTake(s_rspSem, pdMS_TO_TICKS(timeoutMs)) == pdTRUE && s_waitMatched) {
      const uint16_t n = (s_waitLen > rspCap) ? rspCap : s_waitLen;
      if (n > 0 && rspBuf) memcpy(rspBuf, s_waitBuf, n);
      outRspLen = n;
      if (s_waitCmd == GD_RSP_STATUS && expectedRspCmd == GD_RSP_STATUS && s_waitLen >= sizeof(GunkStatusRsp)) {
        GunkStatusRsp sr = {};
        memcpy(&sr, s_waitBuf, sizeof(sr));
        ok = (sr.status == GD_STATUS_OK);
      }
    } else {
      ok = false;
    }
  }
  s_waitSeq = 0;
  xSemaphoreGive(s_cmdMutex);
  return ok;
}

void GunkDongUsbHost::setRawCanRxHook(RawCanRxHook fn) {
  s_rawRxHook = fn;
}

void GunkDongUsbHost::setBurst646RxHook(Burst646RxHook fn, void* ctx) {
  portENTER_CRITICAL(&s_stateMux);
  s_burst646Hook = fn;
  s_burst646Ctx  = ctx;
  portEXIT_CRITICAL(&s_stateMux);
}

void GunkDongUsbHost::getBurst646Hook(Burst646RxHook& fn, void*& ctx) const {
  portENTER_CRITICAL(&s_stateMux);
  fn  = s_burst646Hook;
  ctx = s_burst646Ctx;
  portEXIT_CRITICAL(&s_stateMux);
}

void GunkDongUsbHost::getLiveState(GunkDongLiveState& out) const {
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_stateMux);
  out = s_live;
  out.usbAttached    = (s_devHdl != nullptr && !s_devGoneFlag);
  out.bleConnected   = gunkdongBleClientIsConnected();
  out.pbusActive     = (s_lastPbusMs  != 0U) && ((now - s_lastPbusMs)  < 1200UL);
  out.ibusActive     = (s_lastIbusMs  != 0U) && ((now - s_lastIbusMs)  < 1200UL);
  out.klineActive    = (s_lastKlineMs != 0U) && ((now - s_lastKlineMs) < 1200UL);
  out.pbusOnline     = (s_lastPbusMs  != 0U) && ((now - s_lastPbusMs)  < 2500UL);
  out.ibusOnline     = (s_lastIbusMs  != 0U) && ((now - s_lastIbusMs)  < 2500UL);
  out.ecmTrafficSeen = (s_lastEcmMs   != 0U) && ((now - s_lastEcmMs)   < 2500UL);
  if (!out.pbusActive && !out.ibusActive) {
    out.framesPerSec = 0;
  }
  if (!out.pbusOnline && !out.ibusOnline) {
    out.ignKeyOn       = false;
    out.ign060Word     = 0U;
    out.liveRpm        = 0U;
    out.liveSpeedKph10 = 0U;
  }
  if (!out.ecmTrafficSeen && (now - s_lastEcmMs) >= 2500UL) {
    out.liveRpm = 0;
  }
  portEXIT_CRITICAL(&s_stateMux);
}

bool GunkDongUsbHost::isBleLinkActive() const {
  const bool usbUp = (s_devHdl != nullptr && !s_devGoneFlag);
  return !usbUp && gunkdongBleClientIsConnected();
}

bool GunkDongUsbHost::isWiredUsbReady(char* errOut, size_t errCap) const {
  GunkDongLiveState st = {};
  getLiveState(st);
  if (isBleLinkActive()) {
    if (errOut && errCap) {
      snprintf(errOut, errCap,
               "WIRED USB-C CABLE REQUIRED FOR FLASHING - Bluetooth is for Diagnostics, Gauges & <1s Option Toggles only");
    }
    return false;
  }
  if (!st.usbAttached || !st.protoReady) {
    if (errOut && errCap) {
      snprintf(errOut, errCap, "WIRED USB-C CABLE REQUIRED FOR FLASHING - Connect GunkDong USB-C");
    }
    return false;
  }
  return true;
}

bool GunkDongUsbHost::isFlashTransportReady(char* errOut, size_t errCap) const {
  if (!isBleLinkActive()) {
    return isWiredUsbReady(errOut, errCap);
  }
  GunkDongLiveState st = {};
  getLiveState(st);
  if (!st.bleConnected || !st.protoReady) {
    if (errOut && errCap) {
      snprintf(errOut, errCap, "CONNECT GUNKDONG USB-C OR WIRELESS BLE FIRST");
    }
    return false;
  }
  if ((st.hbFlags & GD_HB_FLG_ELM_BLE_MODE) != 0U) {
    if (errOut && errCap) {
      snprintf(errOut, errCap, "CLOSE PHONE ELM327 APP BEFORE FLASHING");
    }
    return false;
  }
  const uint16_t mtu = gunkdongBleClientGetMtu();
  if (mtu < 247U) {
    if (errOut && errCap) {
      snprintf(errOut, errCap, "BLE MTU TOO SMALL (%u < 247) - RECONNECT DONGLE", static_cast<unsigned>(mtu));
    }
    return false;
  }
  return gdBlkxStageFlashReady(errOut, errCap);
}

void GunkDongUsbHost::recordBusTimeout(uint8_t busBitMask) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_stateMux);
  s_live.lastCmdTimeoutMs = (now != 0U) ? now : 1U;
  s_live.timeoutBusMask   = static_cast<uint8_t>(s_live.timeoutBusMask | busBitMask);
  portEXIT_CRITICAL(&s_stateMux);
  errorLogRecordBusTimeout(busBitMask);
}

void GunkDongUsbHost::clearBusErrorLatch(uint8_t busBitMask) {
  healBusErrorsOnLiveRx(busBitMask);
}

bool GunkDongUsbHost::isDongleWritableNow() const {
  GunkDongLiveState ls = {};
  getLiveState(ls);
  if (ls.usbAttached && ls.protoReady) return true;
  if (ls.bleConnected && ls.protoReady && ((ls.hbFlags & GD_HB_FLG_ELM_BLE_MODE) == 0U)) {
    return true;
  }
  return false;
}

uint8_t GunkDongUsbHost::getCachedDirtyMask() const {
  if (!s_cacheMutex) return s_dcacheDirty;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  const uint8_t d = s_dcacheDirty;
  xSemaphoreGive(s_cacheMutex);
  return d;
}

bool GunkDongUsbHost::loadCachedLedConfig(GdLedConfig& outCfg) {
  if (!s_cacheMutex) return false;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  const bool ok = s_dcacheHasLed;
  if (ok) outCfg = s_dcacheLed;
  xSemaphoreGive(s_cacheMutex);
  return ok;
}

void GunkDongUsbHost::storeCachedLedConfig(const GdLedConfig& cfg, bool markDirty) {
  if (!s_cacheMutex) return;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  s_dcacheLed    = cfg;
  s_dcacheHasLed = true;
  if (markDirty) s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty | DIRTY_LED);
  else           s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty & ~DIRTY_LED);
  saveDongleCacheNvsLocked(true, false);
  xSemaphoreGive(s_cacheMutex);
}

bool GunkDongUsbHost::loadCachedAutoConfig(GdAutonomousConfig& outCfg) {
  if (!s_cacheMutex) return false;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  const bool ok = s_dcacheHasAuto;
  if (ok) outCfg = s_dcacheAuto;
  xSemaphoreGive(s_cacheMutex);
  return ok;
}

void GunkDongUsbHost::storeCachedAutoConfig(const GdAutonomousConfig& cfg, bool markDirty) {
  if (!s_cacheMutex) return;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  s_dcacheAuto    = cfg;
  s_dcacheHasAuto = true;
  if (markDirty) s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty | DIRTY_AUTO);
  else           s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty & ~DIRTY_AUTO);
  saveDongleCacheNvsLocked(false, true);
  xSemaphoreGive(s_cacheMutex);
}

void GunkDongUsbHost::markCachedUnpairPhonesDirty(bool dirty) {
  if (!s_cacheMutex) return;
  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  if (dirty) s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty | DIRTY_UNPAIR_PHONES);
  else       s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty & ~DIRTY_UNPAIR_PHONES);
  saveDongleCacheNvsLocked(false, false);
  xSemaphoreGive(s_cacheMutex);
}

bool GunkDongUsbHost::syncDirtyCacheToDongle() {
  if (!s_cacheMutex || !isDongleWritableNow()) return false;

  uint8_t            dirty = 0U;
  bool               hasLed = false;
  bool               hasAuto = false;
  GdLedConfig        ledCfg = {};
  GdAutonomousConfig autoCfg = {};

  xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
  ensureDongleCacheLoadedLocked();
  dirty   = s_dcacheDirty;
  hasLed  = s_dcacheHasLed;
  hasAuto = s_dcacheHasAuto;
  ledCfg  = s_dcacheLed;
  autoCfg = s_dcacheAuto;
  xSemaphoreGive(s_cacheMutex);

  if (dirty == 0U) return false;

  uint8_t cleared = 0U;
  if ((dirty & DIRTY_UNPAIR_PHONES) != 0U) {
    GdBleConfig bcfg = {};
    if (!getDongleBleConfig(bcfg)) {
      bcfg.ble_enabled  = 1U;
      bcfg.elm_ble_mode = 1U;
    }
    bcfg.require_bonding = 0U;
    bcfg.clear_bonds     = 2U;
    bcfg.passkey         = 0U;
    if (setDongleBleConfig(bcfg)) {
      cleared |= DIRTY_UNPAIR_PHONES;
    }
  }
  if ((dirty & DIRTY_LED) != 0U) {
    if (!hasLed || setLedConfig(ledCfg)) {
      cleared |= DIRTY_LED;
    }
  }
  if ((dirty & DIRTY_AUTO) != 0U) {
    GunkStatus st = GD_STATUS_OK;
    if (!hasAuto || setAutonomousConfig(autoCfg, &st) || st == GD_STATUS_VEH_UNSUPPORTED) {
      cleared |= DIRTY_AUTO;
    }
  }

  if (cleared != 0U) {
    xSemaphoreTake(s_cacheMutex, portMAX_DELAY);
    s_dcacheDirty = static_cast<uint8_t>(s_dcacheDirty & ~cleared);
    saveDongleCacheNvsLocked(false, false);
    const bool allClean = (s_dcacheDirty == 0U);
    xSemaphoreGive(s_cacheMutex);
    if (allClean) {
      s_dcacheSyncEvt.store(true);
    }
    return allClean;
  }
  return false;
}

bool GunkDongUsbHost::takeCacheSyncedEvent() {
  return s_dcacheSyncEvt.exchange(false);
}

void GunkDongUsbHost::noteBusActivity(uint8_t busMask, uint32_t holdMs) {
  uint32_t until = millis() + ((holdMs != 0U) ? holdMs : 1U);
  if (until == 0U) until = 1U;
  portENTER_CRITICAL(&s_stateMux);
  if (busMask & GD_ACT_PBUS) s_live.pbusActiveUntilMs = until;
  if (busMask & GD_ACT_IBUS) s_live.ibusActiveUntilMs = until;
  if (busMask & GD_ACT_K1)   s_live.k1ActiveUntilMs   = until;
  if (busMask & GD_ACT_K2)   s_live.k2ActiveUntilMs   = until;
  portEXIT_CRITICAL(&s_stateMux);
}

namespace {
uint32_t s_flashUntilMs[5]{};
uint32_t s_flashCooldownUntilMs[5]{};
} // namespace

void GunkDongUsbHost::pulseTrafficFlash(uint8_t actMask) {
  const uint32_t now = millis();
  static constexpr uint32_t kOnMs   = 60UL;
  static constexpr uint32_t kCoolMs = 60UL;
  portENTER_CRITICAL(&s_stateMux);
  for (uint8_t bit = 0U; bit < 5U; ++bit) {
    if ((actMask & (1U << bit)) == 0U) continue;
    if (s_flashCooldownUntilMs[bit] != 0U &&
        static_cast<int32_t>(now - s_flashCooldownUntilMs[bit]) < 0) {
      continue; // Inside cooldown window -> let pill extinguish cleanly between rapid bursts!
    }
    s_flashUntilMs[bit]         = (now + kOnMs) | 1UL;
    s_flashCooldownUntilMs[bit] = (now + kOnMs + kCoolMs) | 1UL;
  }
  portEXIT_CRITICAL(&s_stateMux);
}

uint8_t GunkDongUsbHost::getTrafficFlashMask(uint32_t nowMs) const {
  uint8_t out = 0U;
  portENTER_CRITICAL(&s_stateMux);
  for (uint8_t bit = 0U; bit < 5U; ++bit) {
    if (s_flashUntilMs[bit] != 0U && static_cast<int32_t>(s_flashUntilMs[bit] - nowMs) > 0) {
      out |= static_cast<uint8_t>(1U << bit);
    }
  }
  portEXIT_CRITICAL(&s_stateMux);
  return out;
}

bool GunkDongUsbHost::setBenchOverride(bool enable, char* errOut, size_t errCap) {
  GunkDongLiveState st = {};
  getLiveState(st);
  if (enable && (st.ecmTrafficSeen || st.liveRpm > 0U)) {
    if (errOut && errCap) {
      snprintf(errOut, errCap, "BLOCKED: LIVE ECM CAR TRAFFIC DETECTED");
    }
    return false;
  }
  gdStoreRtcBenchOverride(const_cast<volatile bool*>(&benchOverride_), enable);
  s_appliedPolicy = 0xFFU; // force re-eval
  s_exclArmed     = false;
  if (errOut && errCap) {
    snprintf(errOut, errCap, enable ? "BENCH OVERRIDE ARMED (DESK ONLY)" : "BENCH OVERRIDE OFF");
  }
  return true;
}

bool GunkDongUsbHost::isCarConnectedNow() const {
  if (gdResolveRtcBenchOverride(const_cast<volatile bool*>(&benchOverride_))) return true;
  GunkDongLiveState ls = {};
  getLiveState(ls);
  if (!((ls.usbAttached || ls.bleConnected) && ls.protoReady)) return false;
  const bool hasAdc = (ls.capFlags & GD_CAP_VBAT_ADC_POP) != 0U;
  if (hasAdc) {
    return ls.vbatMv >= 8000U;
  }
  return (ls.vbatMv >= 8000U) || ls.pbusOnline || ls.ibusOnline || (ls.vehProfile != VEH_DISCONNECTED);
}

void GunkDongUsbHost::setUiBusPolicy(uint8_t mode, bool exclusiveSessionActive) {
  s_uiWantedPolicy  = mode;
  s_uiExclusiveAct  = exclusiveSessionActive;
  s_uiPolicyManaged = true;
}

bool GunkDongUsbHost::checkFlashVoltagePreFlight(char* errOut, size_t errCap) const {
  GunkDongLiveState st = {};
  getLiveState(st);
  if (!st.protoReady) {
    if (errOut && errCap) snprintf(errOut, errCap, "CONNECT GUNKDONG USB-C FIRST");
    return false;
  }
  if (st.liveRpm > 0U) {
    if (errOut && errCap) snprintf(errOut, errCap, "STOP ENGINE (RPM=%u > 0)", st.liveRpm);
    return false;
  }
  if (st.vbatMv >= 10700U) {
    return true;
  }
  if (gdResolveRtcBenchOverride(const_cast<volatile bool*>(&benchOverride_)) && !st.ecmTrafficSeen) {
    return true;
  }
  if (errOut && errCap) {
    snprintf(errOut, errCap, "VBAT %.2fV < 10.70V GUARD (CHARGE OR BENCH OVR)", st.vbatMv / 1000.0f);
  }
  return false;
}

bool GunkDongUsbHost::pollHelloInfo() {
  GunkHelloInfoRsp rsp = {};
  GdHelloAuthReq auth = {};
  auth.host_bind_id = gdLocalHostBindId();   // 1-to-1 lifetime binding authentication (BLE)
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_HELLO_INFO, &auth, sizeof(auth), GD_RSP_HELLO_INFO, &rsp, sizeof(rsp), got, 300) &&
         (got >= sizeof(GunkHelloInfoRsp));
}

bool GunkDongUsbHost::pollHeartbeatStatus(GunkDongTelemetryRsp* outRsp) {
  GunkDongTelemetryRsp rsp = {};
  uint16_t got = 0;
  const bool ok = sendCmdWaitRsp(GD_CMD_HEARTBEAT_STATUS, nullptr, 0,
                                 GD_RSP_HEARTBEAT_STATUS, &rsp, sizeof(rsp), got, 300) &&
                  (got >= sizeof(GunkDongTelemetryRsp));
  if (ok && outRsp) *outRsp = rsp;
  return ok;
}

bool GunkDongUsbHost::armPowerlossJob(const GdJobCheckpoint& cp) {
  GunkStatusRsp sr{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_JOB_ARM, &cp, sizeof(cp), GD_RSP_STATUS, &sr, sizeof(sr), got, 350);
}

bool GunkDongUsbHost::tagPowerlossProgress(const GdJobProgressTag& tag) {
  GunkStatusRsp sr{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_JOB_PROGRESS, &tag, sizeof(tag), GD_RSP_STATUS, &sr, sizeof(sr), got, 250);
}

bool GunkDongUsbHost::queryPowerlossState(GdJobRecoveryState& outState) {
  memset(&outState, 0, sizeof(outState));
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_JOB_QUERY, nullptr, 0, GD_RSP_JOB_STATE,
                        &outState, sizeof(outState), got, 300) &&
         (got >= sizeof(GdJobRecoveryState));
}

bool GunkDongUsbHost::resumePowerlossJob() {
  GdJobRecoveryState st{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_JOB_RESUME, nullptr, 0, GD_RSP_JOB_STATE,
                        &st, sizeof(st), got, 350);
}

bool GunkDongUsbHost::disarmPowerlossJob() {
  GunkStatusRsp sr{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_JOB_DISARM, nullptr, 0, GD_RSP_STATUS, &sr, sizeof(sr), got, 300);
}

bool GunkDongUsbHost::setDiagLock(bool diagLock, bool flashSafe) {
  GdDiagLockReq req{ static_cast<uint8_t>(diagLock ? 1U : 0U),
                     static_cast<uint8_t>(flashSafe ? 1U : 0U) };
  GunkStatusRsp sr{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_SET_DIAG_LOCK, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 200);
}

bool GunkDongUsbHost::getLedConfig(GdLedConfig& outCfg) {
  memset(&outCfg, 0, sizeof(outCfg));
  outCfg.txrx_rgb = GD_LED_DEFAULT_TXRX_RGB;
  uint16_t got = 0;
  const bool ok = sendCmdWaitRsp(GD_CMD_LED_GET_CFG, nullptr, 0, GD_RSP_LED_CFG, &outCfg, sizeof(outCfg), got, 300) &&
                  (got >= GD_LED_CFG_LEGACY_SIZE);
  if (ok && got < sizeof(GdLedConfig)) {
    outCfg.txrx_rgb = GD_LED_DEFAULT_TXRX_RGB;
  }
  return ok;
}

bool GunkDongUsbHost::setLedConfig(const GdLedConfig& cfg) {
  GdLedConfig ack{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_LED_SET_CFG, &cfg, sizeof(cfg), GD_RSP_LED_CFG, &ack, sizeof(ack), got, 350) &&
         (got >= GD_LED_CFG_LEGACY_SIZE);
}

bool GunkDongUsbHost::resetLedDefaults() {
  GdLedConfig ack{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_LED_SET_CFG, nullptr, 0, GD_RSP_LED_CFG, &ack, sizeof(ack), got, 350) &&
         (got >= GD_LED_CFG_LEGACY_SIZE);
}

bool GunkDongUsbHost::previewLedRgb(uint32_t rgb24, uint16_t holdMs) {
  GdLedPreviewReq req{ rgb24, holdMs };
  GunkStatusRsp sr{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_PREVIEW_LED_RGB, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 150);
}

bool GunkDongUsbHost::getAutonomousConfig(GdAutonomousConfig& outCfg) {
  memset(&outCfg, 0, sizeof(outCfg));
  outCfg.win_parked_only = 1U;
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_AUTO_GET_CFG, nullptr, 0, GD_RSP_AUTO_CFG, &outCfg, sizeof(outCfg), got, 300) &&
         (got >= GD_AUTO_CFG_LEGACY_SIZE);
}

bool GunkDongUsbHost::setAutonomousConfig(const GdAutonomousConfig& cfg, GunkStatus* outStatus) {
  uint8_t buf[64]{};
  uint16_t got = 0;
  const bool ok = sendCmdWaitRsp(GD_CMD_AUTO_SET_CFG, &cfg, sizeof(cfg), GD_RSP_AUTO_CFG, buf, sizeof(buf), got, 350);
  if (ok && got >= sizeof(GdAutonomousConfig)) {
    if (outStatus) *outStatus = GD_STATUS_OK;
    return true;
  }
  if (got >= sizeof(GunkStatusRsp)) {
    GunkStatusRsp sr{};
    memcpy(&sr, buf, sizeof(sr));
    if (outStatus) *outStatus = static_cast<GunkStatus>(sr.status);
  } else if (outStatus) {
    *outStatus = GD_STATUS_ERR_TIMEOUT;
  }
  return false;
}

bool GunkDongUsbHost::getDongleBleConfig(GdBleConfig& outCfg) {
  memset(&outCfg, 0, sizeof(outCfg));
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_BLE_GET_CFG, nullptr, 0, GD_RSP_BLE_CFG, &outCfg, sizeof(outCfg), got, 300) &&
         (got >= sizeof(GdBleConfig));
}

bool GunkDongUsbHost::setDongleBleConfig(const GdBleConfig& cfg) {
  GdBleConfig ack{};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_BLE_SET_CFG, &cfg, sizeof(cfg), GD_RSP_BLE_CFG, &ack, sizeof(ack), got, 450) &&
         (got >= sizeof(GdBleConfig));
}

bool GunkDongUsbHost::cableBenchPing(GdCablePingPayload& inoutPing, uint32_t timeoutMs) {
  GdCablePingPayload rsp{};
  uint16_t got = 0;
  if (!sendCmdWaitRsp(GD_CMD_CABLE_BENCH_PING, &inoutPing, sizeof(inoutPing),
                      GD_RSP_CABLE_BENCH_PING, &rsp, sizeof(rsp), got, timeoutMs) ||
      got < sizeof(GdCablePingPayload) || rsp.seq32 != inoutPing.seq32) {
    return false;
  }
  inoutPing = rsp;
  return true;
}

bool GunkDongUsbHost::cableBenchStream(const GdCableStreamReq& req, const uint8_t* txChunk,
                                       GdCableStreamRsp& outRsp, uint8_t* outEcho, uint16_t echoCap,
                                       uint32_t timeoutMs) {
  uint8_t reqWire[sizeof(GdCableStreamReq) + 1024U];
  const uint16_t chunkLen = (txChunk && req.chunk_len <= 1024U) ? req.chunk_len : 0U;
  memcpy(reqWire, &req, sizeof(req));
  if (chunkLen > 0U) {
    memcpy(&reqWire[sizeof(req)], txChunk, chunkLen);
  }

  uint8_t rspWire[sizeof(GdCableStreamRsp) + 1024U];
  uint16_t got = 0;
  if (!sendCmdWaitRsp(GD_CMD_CABLE_BENCH_STREAM, reqWire, static_cast<uint16_t>(sizeof(req) + chunkLen),
                      GD_RSP_CABLE_BENCH_STREAM, rspWire, sizeof(rspWire), got, timeoutMs) ||
      got < sizeof(GdCableStreamRsp)) {
    return false;
  }
  memcpy(&outRsp, rspWire, sizeof(outRsp));
  if (outEcho && echoCap > 0U && outRsp.echo_len > 0U &&
      got >= (sizeof(GdCableStreamRsp) + outRsp.echo_len)) {
    const uint16_t n = (outRsp.echo_len <= echoCap) ? outRsp.echo_len : echoCap;
    memcpy(outEcho, &rspWire[sizeof(GdCableStreamRsp)], n);
  }
  return true;
}

bool GunkDongUsbHost::configureCanBus(uint8_t bus, uint32_t bitrate, bool enable,
                                      bool listenOnly, bool streamRaw) {
  if (bus < 2U) s_busListenOnly[bus] = (!enable || listenOnly);
  // Over BLE, NEVER allow unfiltered raw CAN streaming unless liveDiagRawMode_ / explicit filter is active!
  const bool effStreamRaw = isBleLinkActive() ? (streamRaw && liveDiagRawMode_) : streamRaw;
  streamRawReq_ = enable && effStreamRaw;
  GunkBusCfgReq req = {};
  req.bus         = bus;
  req.enable = static_cast<uint8_t>((enable ? 1U : 0U) | (gdResolveRtcBenchOverride(const_cast<volatile bool*>(&benchOverride_)) ? 0x80U : 0U));
  req.listen_only = listenOnly ? 1U : 0U;
  req.stream_raw  = effStreamRaw ? 1U : 0U;
  req.bitrate     = bitrate;
  req.filter_id   = 0;
  req.filter_mask = 0;
  req.filter_ext  = 0;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_BUS_CFG, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 400);
}

bool GunkDongUsbHost::configureRawCanFilter(uint8_t flags, uint8_t maxNotifHz,
                                            const uint16_t* ids, uint8_t idCount) {
  GunkRawFilterCfgReq req = {};
  req.flags        = flags;
  req.max_notif_hz = (maxNotifHz > 20U) ? 20U : maxNotifHz;
  req.id_count     = (idCount <= GD_RAW_FILTER_MAX_IDS) ? idCount : GD_RAW_FILTER_MAX_IDS;
  for (uint8_t i = 0U; i < req.id_count && ids != nullptr; ++i) {
    req.ids[i] = static_cast<uint16_t>(ids[i] & 0x7FFU);
  }
  streamRawReq_ = (flags != 0U);
  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_RAW_FILTER_CFG, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 400) &&
         (got >= sizeof(sr)) && (sr.status == GD_STATUS_OK);
}

bool GunkDongUsbHost::disableRawCanStream() {
  liveDiagRawMode_ = false;
  streamRawReq_    = false;
  return configureRawCanFilter(0U, 0U, nullptr, 0U);
}

void GunkDongUsbHost::setLiveDiagRawMode(bool enable) {
  liveDiagRawMode_ = enable;
  if (!isConnected()) {
    if (!enable) streamRawReq_ = false;
    return;
  }
  if (!enable) {
    (void)disableRawCanStream();
    return;
  }
  if (isBleLinkActive()) {
    static const uint16_t kSaab93LiveDiagWhitelist[12] = {
      0x060U, 0x110U, 0x120U, 0x170U, 0x1A0U, 0x280U,
      0x290U, 0x300U, 0x320U, 0x370U, 0x380U, 0x460U
    };
    (void)configureCanBus(0U, 500000UL, true, false, false);
    (void)setSwcanMode(3U, false, 0, 0, 0);
    (void)configureCanBus(1U, 33333UL, true, false, false);
    (void)configureRawCanFilter(
        GD_RAW_FLT_ENABLE_PBUS | GD_RAW_FLT_ENABLE_IBUS | GD_RAW_FLT_ALLOW_DIAG | GD_RAW_FLT_USE_EXPLICIT,
        16U, kSaab93LiveDiagWhitelist, 12U);
  } else {
    (void)configureCanBus(0U, 500000UL, true, false, true);
    (void)setSwcanMode(3U, false, 0, 0, 0);
    (void)configureCanBus(1U, 33333UL, true, false, true);
  }
}

bool GunkDongUsbHost::setSwcanMode(uint8_t mode, bool runHvwuPulse,
                                   uint16_t pulseMs, uint16_t settleMs, uint32_t wakeCanId) {
  GunkSwcanModeReq req = {};
  req.mode           = mode;
  req.run_hvwu_pulse = runHvwuPulse ? 1U : 0U;
  req.pulse_ms       = pulseMs;
  req.settle_ms      = settleMs;
  req.wake_can_id    = wakeCanId;

  if (runHvwuPulse) {
    if (!isCarConnectedNow()) return false;
    if (s_busListenOnly[1]) (void)configureCanBus(1U, 33333UL, true, false, !isBleLinkActive());
    pulseTrafficFlash(GD_ACT_IBUS);
  }
  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_SWCAN_MODE, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 650);
}

bool GunkDongUsbHost::sendRawCan(uint8_t bus, uint32_t canId, const uint8_t* data, uint8_t dlc, bool ext29) {
  if (!isCarConnectedNow()) return false;
  if (bus < 2U && s_busListenOnly[bus]) {
    if (bus == 1U) (void)setSwcanMode(3U, false, 0, 0, 0);
    (void)configureCanBus(bus, (bus == 0U) ? 500000UL : 33333UL, true, false, !isBleLinkActive());
  }
  GunkRawCanFrame f = {};
  f.bus    = bus;
  f.flags  = ext29 ? 0x01U : 0x00U;
  f.dlc    = (dlc > 8U) ? 8U : dlc;
  f.can_id = canId;
  if (data && f.dlc > 0) memcpy(f.data, data, f.dlc);
  const uint8_t actBit = (bus == GD_BUS_PBUS_500K) ? GD_ACT_PBUS : GD_ACT_IBUS;
  pulseTrafficFlash(actBit);
  noteBusActivity(actBit);

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_RAW_CAN_TX, &f, sizeof(f), GD_RSP_STATUS, &sr, sizeof(sr), got, 250);
}

bool GunkDongUsbHost::configureHwIsotp(uint8_t bus, uint32_t txId, uint32_t rxId,
                                       bool enable, bool padEnable, uint8_t padByte,
                                       bool tpEnable, uint16_t tpIntervalMs) {
  GunkIsotpCfgReq req = {};
  req.bus            = bus;
  req.enable = static_cast<uint8_t>((enable ? 1U : 0U) | (gdResolveRtcBenchOverride(const_cast<volatile bool*>(&benchOverride_)) ? 0x80U : 0U));
  req.is_ext         = 0;
  req.pad_enable     = padEnable ? 1U : 0U;
  req.pad_byte       = padByte;
  req.fc_bs          = 0;
  req.fc_stmin       = (bus == 0U) ? 0x02U : 0x05U;
  req.tp_enable      = tpEnable ? 1U : 0U;
  req.tx_id          = txId;
  req.rx_id          = rxId;
  req.stmin_floor_us = (bus == 0U) ? 1500U : 5000U;
  req.tp_interval_ms = tpIntervalMs;
  req.tp_len         = 8;
  req.tp_data[0]     = 0x01;
  req.tp_data[1]     = 0x3E;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_ISOTP_CFG, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 400);
}

bool GunkDongUsbHost::transceiveHwIsotp(uint8_t bus, uint32_t txId, uint32_t rxId,
                                        const uint8_t* txPdu, uint16_t txLen,
                                        uint8_t* rxPdu, uint16_t rxCap, uint16_t& outRxLen,
                                        uint32_t timeoutMs, bool handleNrc78,
                                        uint8_t* outLastNrc) {
  outRxLen = 0;
  if (outLastNrc) *outLastNrc = 0;
  if (!txPdu || txLen == 0 || txLen > GD_ISOTP_MAX_LEN || !s_isotpSem) return false;
  if (!isCarConnectedNow()) return false;
  if (bus < 2U && s_busListenOnly[bus]) {
    if (bus == 1U) (void)setSwcanMode(3U, false, 0, 0, 0);
    (void)configureCanBus(bus, (bus == 0U) ? 500000UL : 33333UL, true, false, !isBleLinkActive());
  }
  const uint8_t actBit = (bus == 0U) ? GD_ACT_PBUS : GD_ACT_IBUS;
  pulseTrafficFlash(actBit);
  noteBusActivity(actBit, 1200U);

  if (!configureHwIsotp(bus, txId, rxId, true, true, 0x00, false, 2000)) {
    return false;
  }

  uint8_t* pkt = static_cast<uint8_t*>(heap_caps_malloc(sizeof(GunkIsotpPduHdr) + txLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!pkt) pkt = static_cast<uint8_t*>(heap_caps_malloc(sizeof(GunkIsotpPduHdr) + txLen, MALLOC_CAP_8BIT));
  if (!pkt) return false;

  GunkIsotpPduHdr ph = {};
  ph.bus     = bus;
  ph.flags   = 0;
  ph.can_id  = txId;
  ph.pdu_len = txLen;
  memcpy(pkt, &ph, sizeof(ph));
  memcpy(pkt + sizeof(ph), txPdu, txLen);

  portENTER_CRITICAL(&s_stateMux);
  s_isotpRingHead  = 0U;
  s_isotpRingTail  = 0U;
  s_isotpRingCount = 0U;
  portEXIT_CRITICAL(&s_stateMux);
  while (xSemaphoreTake(s_isotpSem, 0) == pdTRUE) {}
  if (s_isotpDoneSem) (void)xSemaphoreTake(s_isotpDoneSem, 0);
  s_isotpDoneStatus = GD_STATUS_OK;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  const uint32_t txWait = (txLen > 256U) ? 4500UL : 1000UL;
  bool txOk = sendCmdWaitRsp(GD_CMD_ISOTP_TX, pkt, static_cast<uint16_t>(sizeof(ph) + txLen),
                             GD_RSP_STATUS, &sr, sizeof(sr), got, txWait);
  heap_caps_free(pkt);
  if (txOk && txLen > 7U && s_isotpDoneSem) {
    // Wait for multi-frame CF completion event on C6; fast SF replies arriving concurrently
    // are safely queued in s_isotpRing without losing s_isotpSem counts!
    if (xSemaphoreTake(s_isotpDoneSem, pdMS_TO_TICKS(txWait)) != pdTRUE ||
        s_isotpDoneStatus != GD_STATUS_OK) {
      txOk = false;
    }
  }
  if (!txOk) {
    if (txWait >= 3000UL || timeoutMs >= 3000UL) {
      recordBusTimeout((bus == 0U) ? 0x01U : 0x02U);
    }
    return false;
  }

  uint32_t waitBudget = timeoutMs;
  const uint32_t tStart = millis();
  static constexpr uint32_t kMaxEraseBudgetMs = 60000UL; // >= 45,000 ms M16C flash erase budget
  while ((millis() - tStart) < kMaxEraseBudgetMs) {
    bool hasSlot = false;
    uint8_t rIdx = 0U;
    uint16_t rlen = 0U;
    portENTER_CRITICAL(&s_stateMux);
    if (s_isotpRingCount > 0U) {
      hasSlot = true;
      rIdx = s_isotpRingHead;
      rlen = s_isotpRingMeta[rIdx].len;
      s_isotpRingHead = static_cast<uint8_t>((s_isotpRingHead + 1U) % kIsotpHostRingCap);
      s_isotpRingCount--;
    }
    portEXIT_CRITICAL(&s_stateMux);

    if (!hasSlot) {
      const uint32_t elapsed = millis() - tStart;
      if (elapsed >= kMaxEraseBudgetMs) break;
      uint32_t stepWait = waitBudget;
      if (stepWait > (kMaxEraseBudgetMs - elapsed)) {
        stepWait = kMaxEraseBudgetMs - elapsed;
      }
      if (xSemaphoreTake(s_isotpSem, pdMS_TO_TICKS(stepWait)) != pdTRUE) {
        if (waitBudget >= 3000UL || (millis() - tStart) >= 3000UL) {
          recordBusTimeout((bus == 0U) ? 0x01U : 0x02U);
        }
        return false;
      }
      portENTER_CRITICAL(&s_stateMux);
      if (s_isotpRingCount > 0U) {
        hasSlot = true;
        rIdx = s_isotpRingHead;
        rlen = s_isotpRingMeta[rIdx].len;
        s_isotpRingHead = static_cast<uint8_t>((s_isotpRingHead + 1U) % kIsotpHostRingCap);
        s_isotpRingCount--;
      }
      portEXIT_CRITICAL(&s_stateMux);
      if (!hasSlot) {
        // Unblocked by USB/BLE disconnect
        return false;
      }
    }

    const uint8_t* slotData = s_isotpRxBuf + (static_cast<size_t>(rIdx) * kIsotpSlotStride);
    if (rlen >= 3U && slotData[0] == 0x7FU && slotData[1] == txPdu[0]) {
      const uint8_t nrc = slotData[2];
      if (outLastNrc) *outLastNrc = nrc;
      if (nrc == 0x78U && handleNrc78) {
        waitBudget = 5000UL; // P2* = 5,000 ms reset on every 0x78 ResponsePending
        continue;
      }
      errorLogRecordNrc7F(bus, static_cast<uint16_t>(txId & 0x7FFU), txPdu[0], nrc);
    }
    const uint16_t cp = (rlen > rxCap) ? rxCap : rlen;
    if (cp > 0 && rxPdu) memcpy(rxPdu, slotData, cp);
    outRxLen = cp;
    return true;
  }
  return false;
}

bool GunkDongUsbHost::configureKline(uint8_t obdPin, uint32_t baud, bool echoStrip, uint16_t p4Us) {
  activeKlinePin_  = obdPin;
  activeKlineBaud_ = baud ? baud : 10400UL;
  GunkKlineCfgReq req = {};
  req.obd_pin    = obdPin;
  req.echo_strip = echoStrip ? 1U : 0U;
  req.p4_us      = p4Us;
  req.baud       = activeKlineBaud_;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_KLINE_CFG, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 400);
}

bool GunkDongUsbHost::initKlineSession(uint8_t obdPin, GunkKlineInitMode mode, uint8_t targetAddr,
                                       const uint8_t* startReq, uint8_t startReqLen, GunkKlineInitRsp& outRsp) {
  pulseTrafficFlash((obdPin == 8U) ? GD_ACT_K2 : GD_ACT_K1);
  memset(&outRsp, 0, sizeof(outRsp));
  GunkKlineInitReq req = {};
  req.obd_pin       = obdPin;
  req.init_mode     = static_cast<uint8_t>(mode);
  req.target_addr   = targetAddr;
  req.start_req_len = (startReqLen > 16U) ? 16U : startReqLen;
  req.baud          = activeKlineBaud_;
  if (startReq && req.start_req_len > 0) {
    memcpy(req.start_req, startReq, req.start_req_len);
  }
  noteBusActivity((obdPin == 8U) ? GD_ACT_K2 : GD_ACT_K1, 1500U);
  uint16_t got = 0;
  const bool ok = sendCmdWaitRsp(GD_CMD_KLINE_INIT, &req, sizeof(req), GD_RSP_KLINE_INIT, &outRsp, sizeof(outRsp), got, 3500) &&
                  (got >= 5U) && (outRsp.status == GD_STATUS_OK);
  if (!ok) {
    recordBusTimeout((obdPin == 8U) ? 0x08U : 0x04U);
  }
  return ok;
}

bool GunkDongUsbHost::sendKlineData(uint8_t obdPin, const uint8_t* data, uint16_t len, uint16_t rxWindowMs) {
  if (!data || len == 0 || len > 260U) return false;
  pulseTrafficFlash((obdPin == 8U) ? GD_ACT_K2 : GD_ACT_K1);
  noteBusActivity((obdPin == 8U) ? GD_ACT_K2 : GD_ACT_K1, static_cast<uint32_t>(rxWindowMs) + 700U);
  uint8_t buf[sizeof(GunkKlineDataHdr) + 260U] = {};
  GunkKlineDataHdr kh = {};
  kh.obd_pin    = obdPin;
  kh.flags      = (rxWindowMs > 0U) ? 0x01U : 0x00U;
  kh.timeout_ms = rxWindowMs;
  kh.data_len   = len;
  memcpy(buf, &kh, sizeof(kh));
  memcpy(buf + sizeof(kh), data, len);

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_KLINE_TX, buf, static_cast<uint16_t>(sizeof(kh) + len),
                        GD_RSP_STATUS, &sr, sizeof(sr), got, rxWindowMs + 400UL);
}

void GunkDongUsbHost::clear380FaultWatch() {
  portENTER_CRITICAL(&s_stateMux);
  s_live.bulbFaultMask380 = 0;
  if (s_live.seen0x380) {
    memcpy(s_baseline380, s_live.last0x380, 8);
    s_hasBase380 = true;
  } else {
    s_hasBase380 = false;
  }
  portEXIT_CRITICAL(&s_stateMux);
}

uint32_t GunkDongUsbHost::read380FaultWatch(uint8_t outBytes[8]) const {
  uint32_t m = 0;
  portENTER_CRITICAL(&s_stateMux);
  m = s_live.bulbFaultMask380;
  if (outBytes) memcpy(outBytes, s_live.last0x380, 8);
  portEXIT_CRITICAL(&s_stateMux);
  return m;
}

size_t GunkDongUsbHost::copySnifferLines(GunkSnifferLine* out, size_t maxLines, uint8_t busFilter) const {
  if (!out || maxLines == 0 || !s_snifferRing) return 0;
  size_t copied = 0;
  portENTER_CRITICAL(&s_stateMux);
  const size_t n = s_snifferCount;
  for (size_t i = 0; i < n && copied < maxLines; ++i) {
    const size_t idx = (s_snifferWrite + kSnifferCap - 1U - i) % kSnifferCap;
    if (busFilter == 0xFFU || s_snifferRing[idx].bus == busFilter) {
      out[copied++] = s_snifferRing[idx];
    }
  }
  portEXIT_CRITICAL(&s_stateMux);
  return copied;
}

void GunkDongUsbHost::clearSniffer() {
  portENTER_CRITICAL(&s_stateMux);
  s_snifferWrite = 0;
  s_snifferCount = 0;
  portEXIT_CRITICAL(&s_stateMux);
}

bool GunkDongUsbHost::toggleSdLogging(char* statusOut, size_t statusCap) {
  if (sdLogActive_) {
    sdLogActive_ = false;
    if (s_sdLogFile) {
      s_sdLogFile.flush();
      s_sdLogFile.close();
    }
    if (statusOut && statusCap) snprintf(statusOut, statusCap, "SAVED %s", sdLogPath_);
    return true;
  }

  if (!boardHalEnsureSd()) {
    if (statusOut && statusCap) snprintf(statusOut, statusCap, "MICROSD NOT MOUNTED");
    return false;
  }
  fs::FS& sd = boardHalSdFs();
  if (!sd.exists("/CAN_LOGS")) sd.mkdir("/CAN_LOGS");
  snprintf(sdLogPath_, sizeof(sdLogPath_), "/CAN_LOGS/BUS_%lu.csv",
           static_cast<unsigned long>((millis() / 100UL) % 999999UL));
  s_sdLogFile = sd.open(sdLogPath_, FILE_WRITE);
  if (!s_sdLogFile) {
    if (statusOut && statusCap) snprintf(statusOut, statusCap, "OPEN %s FAILED", sdLogPath_);
    return false;
  }
  s_sdLogFile.println("timestamp_ms,bus,id_hex,dlc,data_hex");
  sdLogActive_ = true;
  if (statusOut && statusCap) snprintf(statusOut, statusCap, "LOGGING -> %s", sdLogPath_);
  return true;
}


static volatile uint32_t s_rxFlashOnUntilMs[5] = {0, 0, 0, 0, 0};

void GunkDongUsbHost::pulseRxTrafficFlash(uint8_t actMask) {
  // Hold for 320 ms (> 250 ms 4 Hz GD_EVT_PIK_HEARTBEAT interval) so active car buses show steady Emerald
  const uint32_t until = millis() + 320UL;
  const uint32_t nz    = (until != 0U) ? until : 1U;
  for (uint8_t bit = 0U; bit < 5U; ++bit) {
    if ((actMask & (1U << bit)) != 0U) {
      s_rxFlashOnUntilMs[bit] = nz;
    }
  }
}

uint8_t GunkDongUsbHost::getRxTrafficFlashMask(uint32_t nowMs) const {
  uint8_t mask = 0U;
  for (uint8_t bit = 0U; bit < 5U; ++bit) {
    const uint32_t u = s_rxFlashOnUntilMs[bit];
    if (u != 0U && static_cast<int32_t>(nowMs - u) < 0) {
      mask |= static_cast<uint8_t>(1U << bit);
    }
  }
  return mask;
}

bool GunkDongUsbHost::canConfigure(SaabDiag::BusType bus, uint32_t baudRate) {
  const bool wantRaw = !isBleLinkActive() || liveDiagRawMode_;
  if (bus == SaabDiag::BusType::PBUS_500K) {
    (void)configureHwIsotp(0U, 0U, 0U, false, true, 0x00U, false, 2000U);
    return configureCanBus(0, baudRate ? baudRate : 500000UL, true, false, wantRaw);
  }
  if (bus == SaabDiag::BusType::IBUS_33K3) {
    const uint8_t swMode = (baudRate >= 80000UL) ? 1U : 3U;
    (void)configureHwIsotp(1U, 0U, 0U, false, true, 0x00U, false, 2000U);
    (void)setSwcanMode(swMode, false, 0, 0, 0);
    return configureCanBus(1, baudRate ? baudRate : 33333UL, true, false, wantRaw);
  }
  return false;
}

int GunkDongUsbHost::canIsotpTransceiveHw(SaabDiag::BusType bus, uint16_t reqId, uint16_t respId,
                                          const uint8_t* txBuf, size_t txLen,
                                          uint8_t* outRxBuf, size_t maxRx, size_t& outRxLen,
                                          uint32_t timeoutMs) {
  outRxLen = 0U;
  // Over BLE, always offload GMLAN ISO-TP ($1A / $27 / $3B / $10 / $23 / $3D / $3E) to C6 hardware ISO-TP
  // so Service Wizards & diagnostics run with stream_raw = 0 and zero BLE flood!
  if (!isBleLinkActive()) {
    return -1;
  }
  if (!txBuf || txLen == 0U || txLen > GD_ISOTP_MAX_LEN || !outRxBuf || maxRx == 0U) {
    return 0;
  }
  const uint8_t gdBus = (bus == SaabDiag::BusType::PBUS_500K) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
  uint16_t gotLen = 0U;
  uint8_t  lastNrc = 0U;
  const bool ok = transceiveHwIsotp(gdBus, reqId, respId, txBuf, static_cast<uint16_t>(txLen),
                                    outRxBuf, static_cast<uint16_t>((maxRx > 0xFFFFU) ? 0xFFFFU : maxRx),
                                    gotLen, timeoutMs, /*handleNrc78=*/true, &lastNrc);
  if (!ok || gotLen == 0U) {
    return 0;
  }
  outRxLen = gotLen;
  return 1;
}

bool GunkDongUsbHost::canSendFrame(SaabDiag::BusType bus, uint16_t canId, const uint8_t data[8], uint8_t dlc) {
  const uint8_t b = (bus == SaabDiag::BusType::PBUS_500K) ? 0U : 1U;
  return sendRawCan(b, canId, data, dlc, false);
}

bool GunkDongUsbHost::canReceiveFrame(SaabDiag::BusType bus, uint16_t& outCanId,
                                      uint8_t outData[8], uint8_t& outDlc, uint32_t timeoutMs) {
  const uint8_t b = (bus == SaabDiag::BusType::PBUS_500K) ? 0U : 1U;
  if (!s_canRxQ[b]) return false;
  GunkRawCanFrame f = {};
  const TickType_t waitTicks = (timeoutMs == 0) ? 0 : pdMS_TO_TICKS(timeoutMs);
  if (xQueueReceive(s_canRxQ[b], &f, waitTicks) != pdTRUE) {
    return false;
  }
  outCanId = static_cast<uint16_t>(f.can_id & 0x7FFU);
  outDlc   = (f.dlc > 8U) ? 8U : f.dlc;
  memcpy(outData, f.data, 8);
  return true;
}

bool GunkDongUsbHost::canSendSwcanWakeup(SaabDiag::BusType bus, uint16_t wakeupId) {
  if (bus != SaabDiag::BusType::IBUS_33K3) return false;
  if (!setSwcanMode(3, true, 5, 150, wakeupId ? wakeupId : 0x100U)) {
    return false;
  }
  const uint8_t func3E[8] = { 0xFE, 0x01, 0x3E, 0, 0, 0, 0, 0 };
  (void)sendRawCan(1, 0x101U, func3E, 8, false);
  return true;
}

bool GunkDongUsbHost::klineSelectPin(uint8_t obdPin) {
  activeKlinePin_ = (obdPin == 8U) ? 8U : 7U;
  return true;
}

void GunkDongUsbHost::klineSetTxPinLevel(bool highLevel) {
  if (!highLevel) {
    GunkKlineInitRsp rsp = {};
    (void)initKlineSession(activeKlinePin_, GD_KLINE_INIT_KWP_FAST, 0x33, nullptr, 0, rsp);
  }
}

bool GunkDongUsbHost::klineBeginUart(uint32_t baudRate) {
  return configureKline(activeKlinePin_, baudRate ? baudRate : 10400UL, true, 5000);
}

void GunkDongUsbHost::klineFlushRx() {
  portENTER_CRITICAL(&s_stateMux);
  s_klineHead = 0;
  s_klineTail = 0;
  portEXIT_CRITICAL(&s_stateMux);
}

bool GunkDongUsbHost::klineWriteBytes(const uint8_t* buf, size_t len) {
  return sendKlineData(activeKlinePin_, buf, static_cast<uint16_t>(len), 300);
}

bool GunkDongUsbHost::klineFiveBaudInitHw(uint8_t obdPin, uint8_t targetAddr, uint32_t baudRate,
                                          uint8_t& outKw1, uint8_t& outKw2) {
  outKw1 = 0U;
  outKw2 = 0U;
  if (!configureKline(obdPin, baudRate ? baudRate : 10400UL, true, 5000U)) {
    return false;
  }
  klineFlushRx();
  GunkKlineInitRsp rsp = {};
  if (!initKlineSession(obdPin, GD_KLINE_INIT_ISO9141_5BAUD, targetAddr, nullptr, 0U, rsp)) {
    return false;
  }
  outKw1 = rsp.kw1;
  outKw2 = rsp.kw2;
  return true;
}

int GunkDongUsbHost::klineReadByte(uint32_t timeoutMs) {
  const uint32_t t0 = millis();
  do {
    int val = -1;
    portENTER_CRITICAL(&s_stateMux);
    if (s_klineTail != s_klineHead) {
      val = s_klineRing[s_klineTail];
      s_klineTail = (s_klineTail + 1U) % kKlineRxCap;
    }
    portEXIT_CRITICAL(&s_stateMux);
    if (val >= 0) return val;
    if (timeoutMs == 0) break;
    vTaskDelay(pdMS_TO_TICKS(2));
  } while ((millis() - t0) < timeoutMs);
  return -1;
}