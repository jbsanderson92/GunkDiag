/*
 * GunkDiag(TM) - Built-in ESP-IDF USB OTG Host -> GunkDong(TM) COBS_NATIVE Driver
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "gunkdong_usb_host.h"
#include "board_hal.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "usb/usb_host.h"
#include <stdio.h>
#include <string.h>

GunkDongUsbHost g_dongle;

namespace {

constexpr size_t kMaxCobsRawLen   = sizeof(GunkCobsHdr) + sizeof(GunkIsotpPduHdr) + GD_ISOTP_MAX_LEN + 16U;
constexpr size_t kMaxCobsWireLen  = kMaxCobsRawLen + (kMaxCobsRawLen / 254U) + 16U;
constexpr size_t kUsbInBufSize    = 512U; // Exact multiple of both 64 (FS) and 512 (HS) MPS
constexpr size_t kUsbOutBufSize   = 1024U;
constexpr size_t kSnifferCap      = 96U;
constexpr size_t kCanRxQueueDepth = 96U;
constexpr size_t kKlineRxCap      = 512U;

usb_host_client_handle_t s_clientHdl    = nullptr;
usb_device_handle_t      s_devHdl       = nullptr;
usb_transfer_t*          s_ctrlXfer     = nullptr;
usb_transfer_t*          s_inXfer       = nullptr;
usb_transfer_t*          s_outXfer      = nullptr;

volatile uint8_t         s_pendingAddr  = 0;
volatile bool            s_devGoneFlag  = false;
volatile bool            s_ctrlDone     = false;
volatile bool            s_outBusy      = false;
SemaphoreHandle_t        s_txMutex      = nullptr;
SemaphoreHandle_t        s_cmdMutex     = nullptr;
SemaphoreHandle_t        s_rspSem       = nullptr;
SemaphoreHandle_t        s_isotpSem     = nullptr;
SemaphoreHandle_t        s_outDoneSem   = nullptr;
portMUX_TYPE             s_stateMux     = portMUX_INITIALIZER_UNLOCKED;

uint8_t                  s_ctrlIntfNum  = 0;
uint8_t                  s_dataIntfNum  = 0;
bool                     s_claimedCtrl  = false;
bool                     s_claimedData  = false;
uint8_t                  s_epInAddr     = 0;
uint8_t                  s_epOutAddr    = 0;
uint16_t                 s_epInMps      = 64;
uint16_t                 s_epOutMps     = 64;

uint8_t                  s_seqCounter   = 1;

// Synchronous response waiter slot
volatile uint8_t         s_waitSeq      = 0;
volatile uint8_t         s_waitCmd      = 0;
uint8_t                  s_waitBuf[128] = {};
volatile uint16_t        s_waitLen      = 0;
volatile bool            s_waitMatched  = false;

// Asynchronous ISO-TP RX PDU collector (supports full 4,095 B blocks)
uint8_t*                 s_isotpRxBuf   = nullptr;
volatile uint16_t        s_isotpRxLen   = 0;
volatile uint32_t        s_isotpRxId    = 0;
volatile uint8_t         s_isotpRxBus   = 0;
volatile bool            s_isotpRxReady = false;

// Raw CAN queues for SaabDiagVM::canReceiveFrame
QueueHandle_t            s_canRxQ[2]    = { nullptr, nullptr };
GunkDongUsbHost::RawCanRxHook s_rawRxHook = nullptr;

// K-Line byte ring
uint8_t                  s_klineRing[kKlineRxCap]{};
volatile size_t          s_klineHead    = 0;
volatile size_t          s_klineTail    = 0;

// Sniffer ring & live state
GunkSnifferLine*         s_snifferRing  = nullptr;
size_t                   s_snifferWrite = 0;
size_t                   s_snifferCount = 0;

GunkDongLiveState        s_live         = {};
uint32_t                 s_lastPbusMs   = 0;
uint32_t                 s_lastIbusMs   = 0;
uint32_t                 s_lastKlineMs  = 0;
uint32_t                 s_lastEcmMs    = 0;
uint32_t                 s_fpsAccum     = 0;
uint32_t                 s_fpsWindowMs  = 0;
uint8_t                  s_baseline380[8]{};
bool                     s_hasBase380   = false;

// COBS streaming RX buffers (PSRAM-backed)
uint8_t*                 s_cobsEncRx    = nullptr;
size_t                   s_cobsEncLen   = 0;
uint8_t*                 s_cobsDecRx    = nullptr;
uint8_t*                 s_cobsTxRaw    = nullptr;
uint8_t*                 s_cobsTxWire   = nullptr;

// MicroSD CAN Log File
File                     s_sdLogFile;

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
  if (s_devHdl != nullptr && !s_devGoneFlag &&
      xfer->status != USB_TRANSFER_STATUS_NO_DEVICE &&
      xfer->status != USB_TRANSFER_STATUS_CANCELED) {
    xfer->device_handle    = s_devHdl;
    xfer->bEndpointAddress = s_epInAddr;
    xfer->num_bytes        = usb_round_up_to_mps(static_cast<int>(kUsbInBufSize), static_cast<int>(s_epInMps));
    (void)usb_host_transfer_submit(xfer);
  }
}

void clientEventCb(const usb_host_client_event_msg_t* eventMsg, void* arg) {
  (void)arg;
  if (!eventMsg) return;
  if (eventMsg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    if (s_devHdl == nullptr) {
      s_pendingAddr = eventMsg->new_dev.address;
    }
  } else if (eventMsg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
    if (eventMsg->dev_gone.dev_hdl == s_devHdl) {
      s_devGoneFlag = true;
    }
  }
}

void closeActiveUsbDevice() {
  if (!s_devHdl) return;
  if (s_epInAddr) {
    (void)usb_host_endpoint_halt(s_devHdl, s_epInAddr);
    (void)usb_host_endpoint_flush(s_devHdl, s_epInAddr);
  }
  if (s_epOutAddr) {
    (void)usb_host_endpoint_halt(s_devHdl, s_epOutAddr);
    (void)usb_host_endpoint_flush(s_devHdl, s_epOutAddr);
  }
  if (s_claimedData) {
    (void)usb_host_interface_release(s_clientHdl, s_devHdl, s_dataIntfNum);
    s_claimedData = false;
  }
  if (s_claimedCtrl && s_ctrlIntfNum != s_dataIntfNum) {
    (void)usb_host_interface_release(s_clientHdl, s_devHdl, s_ctrlIntfNum);
  }
  s_claimedCtrl = false;
  (void)usb_host_device_close(s_clientHdl, s_devHdl);
  s_devHdl      = nullptr;
  s_epInAddr    = 0;
  s_epOutAddr   = 0;
  s_devGoneFlag = false;
  g_dongle.onUsbDisconnect();
}

bool tryOpenGunkDongAtAddr(uint8_t addr) {
  usb_device_handle_t dev = nullptr;
  if (usb_host_device_open(s_clientHdl, addr, &dev) != ESP_OK || !dev) {
    return false;
  }

  const usb_device_desc_t* devDesc = nullptr;
  if (usb_host_get_device_descriptor(dev, &devDesc) != ESP_OK || !devDesc ||
      devDesc->idVendor != GUNKDONG_USB_VID || devDesc->idProduct != GUNKDONG_USB_PID) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  const usb_config_desc_t* cfgDesc = nullptr;
  if (usb_host_get_active_config_descriptor(dev, &cfgDesc) != ESP_OK || !cfgDesc) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  // Walk descriptors to locate CDC Comm interface (0x02) + Bulk IN / Bulk OUT data endpoints
  int offset = 0;
  const usb_standard_desc_t* cur = reinterpret_cast<const usb_standard_desc_t*>(cfgDesc);
  uint8_t foundCtrlIntf = 0;
  bool    haveCtrlIntf  = false;
  uint8_t curIntfNum    = 0;
  uint8_t curAlt        = 0;
  uint8_t foundDataIntf = 0;
  uint8_t foundDataAlt  = 0;
  uint8_t epIn          = 0;
  uint8_t epOut         = 0;
  uint16_t mpsIn        = 64;
  uint16_t mpsOut       = 64;

  while ((cur = usb_parse_next_descriptor(cur, cfgDesc->wTotalLength, &offset)) != nullptr) {
    if (cur->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
      const usb_intf_desc_t* intf = reinterpret_cast<const usb_intf_desc_t*>(cur);
      curIntfNum = intf->bInterfaceNumber;
      curAlt     = intf->bAlternateSetting;
      if (intf->bInterfaceClass == USB_CLASS_COMM && !haveCtrlIntf) {
        foundCtrlIntf = intf->bInterfaceNumber;
        haveCtrlIntf  = true;
      }
    } else if (cur->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
      const usb_ep_desc_t* ep = reinterpret_cast<const usb_ep_desc_t*>(cur);
      if (USB_EP_DESC_GET_XFERTYPE(ep) == USB_TRANSFER_TYPE_BULK) {
        if (USB_EP_DESC_GET_EP_DIR(ep)) {
          if (epIn == 0) {
            epIn          = ep->bEndpointAddress;
            mpsIn         = USB_EP_DESC_GET_MPS(ep);
            foundDataIntf = curIntfNum;
            foundDataAlt  = curAlt;
          }
        } else {
          if (epOut == 0) {
            epOut         = ep->bEndpointAddress;
            mpsOut        = USB_EP_DESC_GET_MPS(ep);
            foundDataIntf = curIntfNum;
            foundDataAlt  = curAlt;
          }
        }
      }
    }
  }

  if (epIn == 0 || epOut == 0) {
    (void)usb_host_device_close(s_clientHdl, dev);
    return false;
  }

  s_ctrlIntfNum = haveCtrlIntf ? foundCtrlIntf : foundDataIntf;
  s_dataIntfNum = foundDataIntf;
  s_claimedCtrl = false;
  s_claimedData = false;

  if (usb_host_interface_claim(s_clientHdl, dev, s_dataIntfNum, foundDataAlt) != ESP_OK) {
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

  s_devHdl      = dev;
  s_epInAddr    = epIn;
  s_epOutAddr   = epOut;
  s_epInMps     = (mpsIn  > 0 && mpsIn  <= 512) ? mpsIn  : 64;
  s_epOutMps    = (mpsOut > 0 && mpsOut <= 512) ? mpsOut : 64;
  s_devGoneFlag = false;
  s_cobsEncLen  = 0;

  // Assert CDC-ACM SET_CONTROL_LINE_STATE (0x22): wValue = 0x0001 (DTR=1, RTS=0)
  if (s_ctrlXfer) {
    usb_setup_packet_t* setup = reinterpret_cast<usb_setup_packet_t*>(s_ctrlXfer->data_buffer);
    setup->bmRequestType = USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    setup->bRequest      = 0x22; // CDC SET_CONTROL_LINE_STATE
    setup->wValue        = 0x0001; // DTR = 1, RTS = 0
    setup->wIndex        = s_ctrlIntfNum;
    setup->wLength       = 0;

    s_ctrlXfer->device_handle    = s_devHdl;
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
    s_inXfer->device_handle    = s_devHdl;
    s_inXfer->bEndpointAddress = s_epInAddr;
    s_inXfer->callback         = bulkInTransferCb;
    s_inXfer->num_bytes        = usb_round_up_to_mps(static_cast<int>(kUsbInBufSize), static_cast<int>(s_epInMps));
    (void)usb_host_transfer_submit(s_inXfer);
  }

  portENTER_CRITICAL(&s_stateMux);
  s_live.usbAttached = true;
  portEXIT_CRITICAL(&s_stateMux);
  return true;
}

void usbLibTaskEntry(void* arg) {
  static_cast<GunkDongUsbHost*>(arg)->usbLibTaskLoop();
}

void usbClientTaskEntry(void* arg) {
  static_cast<GunkDongUsbHost*>(arg)->usbClientTaskLoop();
}

} // namespace

bool GunkDongUsbHost::begin() {
  if (!s_txMutex)    s_txMutex    = xSemaphoreCreateMutex();
  if (!s_cmdMutex)   s_cmdMutex   = xSemaphoreCreateMutex();
  if (!s_rspSem)     s_rspSem     = xSemaphoreCreateBinary();
  if (!s_isotpSem)   s_isotpSem   = xSemaphoreCreateBinary();
  if (!s_outDoneSem) s_outDoneSem = xSemaphoreCreateBinary();
  if (!s_canRxQ[0])  s_canRxQ[0]  = xQueueCreate(kCanRxQueueDepth, sizeof(GunkRawCanFrame));
  if (!s_canRxQ[1])  s_canRxQ[1]  = xQueueCreate(kCanRxQueueDepth, sizeof(GunkRawCanFrame));

  auto allocPsram = [](size_t sz) -> uint8_t* {
    uint8_t* p = static_cast<uint8_t*>(heap_caps_calloc(1, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!p) p = static_cast<uint8_t*>(heap_caps_calloc(1, sz, MALLOC_CAP_8BIT));
    return p;
  };
  if (!s_cobsEncRx)   s_cobsEncRx   = allocPsram(kMaxCobsWireLen);
  if (!s_cobsDecRx)   s_cobsDecRx   = allocPsram(kMaxCobsRawLen);
  if (!s_cobsTxRaw)   s_cobsTxRaw   = allocPsram(kMaxCobsRawLen);
  if (!s_cobsTxWire)  s_cobsTxWire  = allocPsram(kMaxCobsWireLen);
  if (!s_isotpRxBuf)  s_isotpRxBuf  = allocPsram(GD_ISOTP_MAX_LEN + 16U);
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
  if (usb_host_install(&hostCfg) != ESP_OK) {
    return false;
  }

  (void)usb_host_transfer_alloc(64, 0, &s_ctrlXfer);
  (void)usb_host_transfer_alloc(kUsbInBufSize, 0, &s_inXfer);
  (void)usb_host_transfer_alloc(kUsbOutBufSize, 0, &s_outXfer);

  xTaskCreatePinnedToCore(usbLibTaskEntry,    "gd_usb_lib", 4096, this, 18, nullptr, 0);
  xTaskCreatePinnedToCore(usbClientTaskEntry, "gd_usb_cli", 6144, this, 17, nullptr, 0);
  return true;
}

void GunkDongUsbHost::usbLibTaskLoop() {
  while (true) {
    uint32_t eventFlags = 0;
    (void)usb_host_lib_handle_events(pdMS_TO_TICKS(50), &eventFlags);
  }
}

void GunkDongUsbHost::usbClientTaskLoop() {
  usb_host_client_config_t cliCfg = {};
  cliCfg.is_synchronous    = false;
  cliCfg.max_num_event_msg = 6;
  cliCfg.async.client_event_callback = clientEventCb;
  cliCfg.async.callback_arg          = this;

  if (usb_host_client_register(&cliCfg, &s_clientHdl) != ESP_OK) {
    vTaskDelete(nullptr);
    return;
  }

  // Probe any already-enumerated USB device at boot
  uint8_t addrList[4] = {};
  int numDevs = 0;
  if (usb_host_device_addr_list_fill(4, addrList, &numDevs) == ESP_OK && numDevs > 0) {
    s_pendingAddr = addrList[0];
  }

  uint32_t lastHelloPollMs = 0;
  bool     busesInitializedOnConnect = false;

  while (true) {
    (void)usb_host_client_handle_events(s_clientHdl, pdMS_TO_TICKS(10));

    if (s_devGoneFlag) {
      closeActiveUsbDevice();
      busesInitializedOnConnect = false;
    }

    if (s_devHdl == nullptr && s_pendingAddr != 0) {
      const uint8_t addr = s_pendingAddr;
      s_pendingAddr = 0;
      if (tryOpenGunkDongAtAddr(addr)) {
        lastHelloPollMs = 0;
        busesInitializedOnConnect = false;
      }
    }

    // Periodic scan in case hot-reconnect enumerated while busy
    const uint32_t now = millis();
    if (s_devHdl == nullptr && (now - lastHelloPollMs) >= 600UL) {
      lastHelloPollMs = now;
      int n = 0;
      if (usb_host_device_addr_list_fill(4, addrList, &n) == ESP_OK && n > 0) {
        for (int i = 0; i < n; ++i) {
          if (tryOpenGunkDongAtAddr(addrList[i])) {
            busesInitializedOnConnect = false;
            lastHelloPollMs = 0;
            break;
          }
        }
      }
    }

    // Poll HELLO/INFO every 900 ms when attached & auto-enable passive P-Bus + I-Bus telemetry
    if (s_devHdl != nullptr && (lastHelloPollMs == 0 || (now - lastHelloPollMs) >= 900UL)) {
      lastHelloPollMs = now;
      if (pollHelloInfo() && !busesInitializedOnConnect) {
        busesInitializedOnConnect = true;
        // Enable simultaneous TWAI0 (500k P-Bus) + TWAI1 (33.333k SW-CAN I-Bus) passive raw streaming
        (void)configureCanBus(0, 500000UL, true, false, true);
        (void)setSwcanMode(3, false, 0, 0, 0);
        (void)configureCanBus(1, 33333UL, true, false, true);
      }
    }
  }
}

void GunkDongUsbHost::onUsbDisconnect() {
  portENTER_CRITICAL(&s_stateMux);
  const bool keepOverride = benchOverride_;
  memset(&s_live, 0, sizeof(s_live));
  benchOverride_ = keepOverride;
  portEXIT_CRITICAL(&s_stateMux);
}

void GunkDongUsbHost::onBulkInBytes(const uint8_t* data, size_t len) {
  if (!s_cobsEncRx || !s_cobsDecRx || !data) return;
  for (size_t i = 0; i < len; ++i) {
    const uint8_t b = data[i];
    if (b == 0x00U) {
      if (s_cobsEncLen > 0U) {
        const size_t decLen = cobsDecode(s_cobsEncRx, s_cobsEncLen, s_cobsDecRx, kMaxCobsRawLen);
        if (decLen >= (sizeof(GunkCobsHdr) + sizeof(uint16_t))) {
          handleDecodedFrame(s_cobsDecRx, decLen);
        }
        s_cobsEncLen = 0U;
      }
    } else {
      if (s_cobsEncLen < kMaxCobsWireLen) {
        s_cobsEncRx[s_cobsEncLen++] = b;
      } else {
        s_cobsEncLen = 0U; // Overflow recovery on next 0x00 delimiter
      }
    }
  }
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

  // 1. Asynchronous Bus Events
  if (hdr.cmd == GD_EVT_RAW_CAN_RX && payLen >= sizeof(GunkRawCanFrame)) {
    GunkRawCanFrame f = {};
    memcpy(&f, pay, sizeof(f));
    recordSnifferAndSnoop(f);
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
    return;
  }

  if (hdr.cmd == GD_EVT_ISOTP_RX && payLen >= sizeof(GunkIsotpPduHdr)) {
    GunkIsotpPduHdr ph = {};
    memcpy(&ph, pay, sizeof(ph));
    const uint16_t pduBytes = ph.pdu_len;
    if (pduBytes <= GD_ISOTP_MAX_LEN && (sizeof(ph) + pduBytes) <= payLen && s_isotpRxBuf) {
      memcpy(s_isotpRxBuf, pay + sizeof(ph), pduBytes);
      s_isotpRxLen   = pduBytes;
      s_isotpRxId    = ph.can_id;
      s_isotpRxBus   = ph.bus;
      s_isotpRxReady = true;
      if (s_isotpSem) xSemaphoreGive(s_isotpSem);
    }
    return;
  }

  if (hdr.cmd == GD_EVT_KLINE_RX && payLen >= sizeof(GunkKlineDataHdr)) {
    GunkKlineDataHdr kh = {};
    memcpy(&kh, pay, sizeof(kh));
    const uint16_t dlen = kh.data_len;
    if ((sizeof(kh) + dlen) <= payLen) {
      const uint8_t* kb = pay + sizeof(kh);
      const uint32_t now = millis();
      portENTER_CRITICAL(&s_stateMux);
      s_lastKlineMs = now;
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
    }
    return;
  }

  // 2. Synchronous Command Responses (HELLO_INFO also updates live cache immediately)
  if (hdr.cmd == GD_RSP_HELLO_INFO && payLen >= sizeof(GunkHelloInfoRsp)) {
    GunkHelloInfoRsp info = {};
    memcpy(&info, pay, sizeof(info));
    portENTER_CRITICAL(&s_stateMux);
    s_live.usbAttached    = true;
    s_live.protoReady     = true;
    s_live.fwMajor        = info.fw_major;
    s_live.fwMinor        = info.fw_minor;
    s_live.fwPatch        = info.fw_patch;
    s_live.hwRev          = info.hw_rev;
    s_live.capFlags       = info.cap_flags;
    s_live.vbatMv         = info.vbat_mv;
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

  if (hdr.seq == s_waitSeq && (hdr.cmd == s_waitCmd || hdr.cmd == GD_RSP_STATUS || hdr.cmd == GD_EVT_ISOTP_DONE)) {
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
    // Snoop Saab P-Bus 0x110 / 0x1A0 Engine RPM & Speed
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

  // Snoop 0x380 Exterior Bulb Status / Fault broadcast (UEC/REC lamp outage watch)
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

  // If SD CSV logging is enabled, append frame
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
  if (!s_devHdl || s_devGoneFlag || !s_outXfer || !s_cobsTxRaw || !s_cobsTxWire || !s_txMutex) {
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

  size_t wireLen = cobsEncode(s_cobsTxRaw, crcSpan + sizeof(crc), s_cobsTxWire);
  s_cobsTxWire[wireLen++] = 0x00U; // COBS frame delimiter

  // Stream out in kUsbOutBufSize USB Bulk OUT chunks
  bool ok = true;
  size_t sent = 0;
  while (sent < wireLen) {
    if (!s_devHdl || s_devGoneFlag) { ok = false; break; }
    const size_t chunk = ((wireLen - sent) > kUsbOutBufSize) ? kUsbOutBufSize : (wireLen - sent);
    memcpy(s_outXfer->data_buffer, s_cobsTxWire + sent, chunk);
    s_outXfer->device_handle    = s_devHdl;
    s_outXfer->bEndpointAddress = s_epOutAddr;
    s_outXfer->callback         = bulkOutTransferCb;
    s_outXfer->num_bytes        = static_cast<int>(chunk);
    s_outXfer->flags            = ((sent + chunk) >= wireLen) ? USB_TRANSFER_FLAG_ZERO_PACK : 0;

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

bool GunkDongUsbHost::sendCmdWaitRsp(uint8_t cmd, const void* reqPayload, uint16_t reqLen,
                                     uint8_t expectedRspCmd, void* rspBuf, uint16_t rspCap,
                                     uint16_t& outRspLen, uint32_t timeoutMs) {
  outRspLen = 0;
  if (!s_devHdl || s_devGoneFlag || !s_cmdMutex) return false;
  if (xSemaphoreTake(s_cmdMutex, pdMS_TO_TICKS(1000)) != pdTRUE) return false;

  const uint8_t seq = ++s_seqCounter;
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

void GunkDongUsbHost::getLiveState(GunkDongLiveState& out) const {
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_stateMux);
  out = s_live;
  out.pbusActive     = (s_lastPbusMs  != 0U) && ((now - s_lastPbusMs)  < 1200UL);
  out.ibusActive     = (s_lastIbusMs  != 0U) && ((now - s_lastIbusMs)  < 1500UL);
  out.klineActive    = (s_lastKlineMs != 0U) && ((now - s_lastKlineMs) < 1500UL);
  out.ecmTrafficSeen = (s_lastEcmMs   != 0U) && ((now - s_lastEcmMs)   < 2500UL);
  if (!out.pbusActive && !out.ibusActive) {
    out.framesPerSec = 0;
  }
  if (!out.ecmTrafficSeen && (now - s_lastEcmMs) >= 2500UL) {
    out.liveRpm = 0;
  }
  portEXIT_CRITICAL(&s_stateMux);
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
  benchOverride_ = enable;
  if (errOut && errCap) {
    snprintf(errOut, errCap, enable ? "BENCH OVERRIDE ARMED (DESK ONLY)" : "BENCH OVERRIDE OFF");
  }
  return true;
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
  if (st.vbatMv >= 11800U) {
    return true;
  }
  if (benchOverride_ && !st.ecmTrafficSeen) {
    return true;
  }
  if (errOut && errCap) {
    snprintf(errOut, errCap, "VBAT %.2fV < 11.80V GUARD (CHARGE OR BENCH OVR)", st.vbatMv / 1000.0f);
  }
  return false;
}

bool GunkDongUsbHost::pollHelloInfo() {
  GunkHelloInfoRsp rsp = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_HELLO_INFO, nullptr, 0, GD_RSP_HELLO_INFO, &rsp, sizeof(rsp), got, 300) &&
         (got >= sizeof(GunkHelloInfoRsp));
}

bool GunkDongUsbHost::configureCanBus(uint8_t bus, uint32_t bitrate, bool enable,
                                      bool listenOnly, bool streamRaw) {
  GunkBusCfgReq req = {};
  req.bus         = bus;
  req.enable      = enable ? 1U : 0U;
  req.listen_only = listenOnly ? 1U : 0U;
  req.stream_raw  = streamRaw ? 1U : 0U;
  req.bitrate     = bitrate;
  req.filter_id   = 0;
  req.filter_mask = 0;
  req.filter_ext  = 0;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_BUS_CFG, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 400);
}

bool GunkDongUsbHost::setSwcanMode(uint8_t mode, bool runHvwuPulse,
                                   uint16_t pulseMs, uint16_t settleMs, uint32_t wakeCanId) {
  GunkSwcanModeReq req = {};
  req.mode           = mode;
  req.run_hvwu_pulse = runHvwuPulse ? 1U : 0U;
  req.pulse_ms       = pulseMs;
  req.settle_ms      = settleMs;
  req.wake_can_id    = wakeCanId;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_SWCAN_MODE, &req, sizeof(req), GD_RSP_STATUS, &sr, sizeof(sr), got, 650);
}

bool GunkDongUsbHost::sendRawCan(uint8_t bus, uint32_t canId, const uint8_t* data, uint8_t dlc, bool ext29) {
  GunkRawCanFrame f = {};
  f.bus    = bus;
  f.flags  = ext29 ? 0x01U : 0x00U;
  f.dlc    = (dlc > 8U) ? 8U : dlc;
  f.can_id = canId;
  if (data && f.dlc > 0) memcpy(f.data, data, f.dlc);

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_RAW_CAN_TX, &f, sizeof(f), GD_RSP_STATUS, &sr, sizeof(sr), got, 250);
}

bool GunkDongUsbHost::configureHwIsotp(uint8_t bus, uint32_t txId, uint32_t rxId,
                                       bool enable, bool padEnable, uint8_t padByte,
                                       bool tpEnable, uint16_t tpIntervalMs) {
  GunkIsotpCfgReq req = {};
  req.bus            = bus;
  req.enable         = enable ? 1U : 0U;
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

  (void)xSemaphoreTake(s_isotpSem, 0);
  s_isotpRxReady = false;

  GunkStatusRsp sr = {};
  uint16_t got = 0;
  const uint32_t txWait = (txLen > 256U) ? 4500UL : 1000UL;
  const bool txOk = sendCmdWaitRsp(GD_CMD_ISOTP_TX, pkt, static_cast<uint16_t>(sizeof(ph) + txLen),
                                   GD_EVT_ISOTP_DONE, &sr, sizeof(sr), got, txWait);
  heap_caps_free(pkt);
  if (!txOk) return false;

  uint32_t waitBudget = timeoutMs;
  const uint32_t tStart = millis();
  while ((millis() - tStart) < 45000UL) {
    if (xSemaphoreTake(s_isotpSem, pdMS_TO_TICKS(waitBudget)) != pdTRUE || !s_isotpRxReady) {
      return false;
    }
    s_isotpRxReady = false;
    const uint16_t rlen = s_isotpRxLen;
    if (rlen >= 3U && s_isotpRxBuf[0] == 0x7FU && s_isotpRxBuf[1] == txPdu[0]) {
      const uint8_t nrc = s_isotpRxBuf[2];
      if (outLastNrc) *outLastNrc = nrc;
      if (nrc == 0x78U && handleNrc78) {
        waitBudget = 15000UL; // GMW3110 responsePending P2* renewal
        continue;
      }
    }
    const uint16_t cp = (rlen > rxCap) ? rxCap : rlen;
    if (cp > 0 && rxPdu) memcpy(rxPdu, s_isotpRxBuf, cp);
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
  uint16_t got = 0;
  return sendCmdWaitRsp(GD_CMD_KLINE_INIT, &req, sizeof(req), GD_RSP_KLINE_INIT, &outRsp, sizeof(outRsp), got, 3500) &&
         (got >= 5U) && (outRsp.status == GD_STATUS_OK);
}

bool GunkDongUsbHost::sendKlineData(uint8_t obdPin, const uint8_t* data, uint16_t len, uint16_t rxWindowMs) {
  if (!data || len == 0 || len > 260U) return false;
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

// -----------------------------------------------------------------------------
// SaabDiag::ISaabHal implementation
// -----------------------------------------------------------------------------
bool GunkDongUsbHost::canConfigure(SaabDiag::BusType bus, uint32_t baudRate) {
  if (bus == SaabDiag::BusType::PBUS_500K) {
    return configureCanBus(0, baudRate ? baudRate : 500000UL, true, false, true);
  }
  if (bus == SaabDiag::BusType::IBUS_33K3) {
    const uint8_t swMode = (baudRate >= 80000UL) ? 1U : 3U;
    (void)setSwcanMode(swMode, false, 0, 0, 0);
    return configureCanBus(1, baudRate ? baudRate : 33333UL, true, false, true);
  }
  return false;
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
  // Offload timed 12V HVWU wake pulse + settle directly to GunkDong TH8056/NCV7356 hardware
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
  // Fast-Init & 5-Baud Init pulse timing is hardware-offloaded to GunkDong via GD_CMD_KLINE_INIT;
  // when SaabDiagVM performs Fast-Init low pulse followed by klineBeginUart(10400), we trigger
  // GD_KLINE_INIT_KWP_FAST on GunkDong cleanly.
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
