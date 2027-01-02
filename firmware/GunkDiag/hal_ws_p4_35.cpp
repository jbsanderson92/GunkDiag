/*
 * GunkDiag(TM) - Minimal Register/Pin HAL for Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "board_hal.h"
#include <atomic>
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_log.h>
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32P4)

#include <Preferences.h>
#include "gunkdong_ble_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "esp_memory_utils.h"
#include "esp_system.h"
#if defined(CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE) || defined(CONFIG_ESP_HOSTED_ENABLED)
#include "esp32-hal-hosted.h"
#endif
#include <string.h>

namespace {

constexpr uint8_t kAxp2101Addr      = 0x34;
constexpr uint8_t kTca9554Addr      = 0x20;
constexpr uint8_t kFt6336Addr       = 0x38;
constexpr uint8_t kGt911AddrPrimary = 0x5D;
constexpr uint8_t kGt911AddrBackup  = 0x14;
constexpr int     kI2cTimeoutMs     = 60;
constexpr int     kTouchI2cTimeoutMs = 12; // Strictly <= 15 ms touch I2C timeout

// Sitronix ST7796S MADCTL values paired with Waveshare's official 0xB6 = {0x80, 0x22, 0x3B} (SS=1, GS=0):
//   - 0xA8 (MY | MV | BGR): swap_xy(true) + MY=1, MX=0 -> Un-mirrored 480x320 landscape, USB-C ports on LEFT
//   - 0x68 (MX | MV | BGR): swap_xy(true) + MY=0, MX=1 -> Un-mirrored 480x320 landscape, USB-C ports on RIGHT (180-deg flip)
constexpr uint8_t kSt7796MadctlUsbLeft  = 0xA8U;
constexpr uint8_t kSt7796MadctlUsbRight = 0x68U;

enum class P4TouchKind : uint8_t {
  NONE = 0,
  FT6336,
  GT911
};

i2c_master_bus_handle_t s_i2cBus    = nullptr;
i2c_master_dev_handle_t s_axpDev    = nullptr;
i2c_master_dev_handle_t s_tcaDev    = nullptr;
i2c_master_dev_handle_t s_touchDev  = nullptr;
spi_device_handle_t     s_lcdSpi    = nullptr;

P4TouchKind s_touchKind    = P4TouchKind::NONE;
uint8_t     s_touchAddr    = 0;
bool        s_pmicOk       = false;
bool        s_tcaOk        = false;
uint8_t     s_tcaOutShadow = 0xFF;
bool        s_blAttached   = false;
uint8_t     s_bl255        = 0;
bool        s_sdMounted    = false;
bool        s_flip180      = false;
uint16_t*   s_dmaChunk     = nullptr;
constexpr size_t kDmaChunkPixels = 480U * 20U; // 19,200 B internal DMA bounce

constexpr size_t  kSdDmaBounceBytes = 4096U;
uint8_t*          s_sdDmaBuf        = nullptr; // 64-byte-aligned 4 KB internal DMA bounce buffer
SemaphoreHandle_t s_sdDmaMtx        = nullptr;
bool              s_shutdownHooked  = false;

void gdHalShutdownHandler() {
  boardHalAllowSdUnmountForReboot();
  boardHalUnmountSd();
}

void ensureSdDmaBounceAllocated() {
  if (!s_sdDmaMtx) {
    s_sdDmaMtx = xSemaphoreCreateMutex();
  }
  if (!s_sdDmaBuf) {
    s_sdDmaBuf = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(64U, kSdDmaBounceBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  }
}

// Deterministic I2C0 9-clock bus recovery + STOP condition after soft/USB/JTAG resets
void recoverI2c0BusBeforeMasterInit() {
  const gpio_num_t sda = static_cast<gpio_num_t>(ws_p4_35::kPinI2cSda);
  const gpio_num_t scl = static_cast<gpio_num_t>(ws_p4_35::kPinI2cScl);

  gpio_reset_pin(sda);
  gpio_reset_pin(scl);
  gpio_set_pull_mode(sda, GPIO_PULLUP_ONLY);
  gpio_set_pull_mode(scl, GPIO_PULLUP_ONLY);
  gpio_set_level(sda, 1);
  gpio_set_level(scl, 1);
  gpio_set_direction(sda, GPIO_MODE_INPUT_OUTPUT_OD);
  gpio_set_direction(scl, GPIO_MODE_INPUT_OUTPUT_OD);
  delayMicroseconds(10);

  for (uint8_t i = 0; i < 12U; ++i) {
    if (gpio_get_level(sda) != 0) break;
    gpio_set_level(scl, 0);
    delayMicroseconds(6);
    gpio_set_level(scl, 1);
    delayMicroseconds(6);
  }
  // Generate explicit I2C STOP condition (SDA LOW -> SCL HIGH -> SDA HIGH)
  gpio_set_level(scl, 0);
  delayMicroseconds(5);
  gpio_set_level(sda, 0);
  delayMicroseconds(5);
  gpio_set_level(scl, 1);
  delayMicroseconds(6);
  gpio_set_level(sda, 1);
  delayMicroseconds(10);

  gpio_reset_pin(sda);
  gpio_reset_pin(scl);
}

// Deterministic MicroSD power-gate + LDO_VO4 reset & discharge before SD_MMC.begin on warm/post-flash resets
void resetSdLdoAndGateBeforeMount() {
  pinMode(ws_p4_35::kPinSdPwrGate, OUTPUT);
  digitalWrite(ws_p4_35::kPinSdPwrGate, HIGH); // Turn OFF active-LOW Q1 AO3401 MicroSD VDD gate

  const int sdPins[6] = {
    ws_p4_35::kPinSdClk, ws_p4_35::kPinSdCmd,
    ws_p4_35::kPinSdD0,  ws_p4_35::kPinSdD1,
    ws_p4_35::kPinSdD2,  ws_p4_35::kPinSdD3
  };
  for (int p : sdPins) {
    pinMode(p, OUTPUT);
    digitalWrite(p, LOW);
  }

  esp_ldo_channel_handle_t ldoHdl = nullptr;
  esp_ldo_channel_config_t ldoCfg = {};
  ldoCfg.chan_id    = ws_p4_35::kSdLdoChannel;
  ldoCfg.voltage_mv = 3300;
  if (esp_ldo_acquire_channel(&ldoCfg, &ldoHdl) == ESP_OK && ldoHdl != nullptr) {
    (void)esp_ldo_release_channel(ldoHdl);
  }

  delay(45);
  for (int p : sdPins) {
    pinMode(p, INPUT_PULLUP);
  }
}

SemaphoreHandle_t s_i2cMutex = nullptr;
portMUX_TYPE      s_i2cInitMux = portMUX_INITIALIZER_UNLOCKED;

struct ExtI2cDevSlot {
  uint8_t                 addr = 0;
  i2c_master_dev_handle_t dev  = nullptr;
};
ExtI2cDevSlot s_extI2cDevs[4] = {};

SemaphoreHandle_t i2cEnsureMutex() {
  if (s_i2cMutex != nullptr) return s_i2cMutex;
  SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
  taskENTER_CRITICAL(&s_i2cInitMux);
  if (s_i2cMutex == nullptr) {
    s_i2cMutex = created;
    created = nullptr;
  }
  taskEXIT_CRITICAL(&s_i2cInitMux);
  if (created != nullptr) {
    vSemaphoreDelete(created);
  }
  return s_i2cMutex;
}

struct I2cLockGuard {
  SemaphoreHandle_t mtx = nullptr;
  bool              ok  = false;
  explicit I2cLockGuard(TickType_t waitTicks = pdMS_TO_TICKS(120)) {
    mtx = i2cEnsureMutex();
    if (mtx != nullptr) {
      ok = (xSemaphoreTakeRecursive(mtx, waitTicks) == pdTRUE);
    }
  }
  ~I2cLockGuard() {
    if (ok && mtx != nullptr) {
      xSemaphoreGiveRecursive(mtx);
    }
  }
};

bool i2cEnsureBusLocked() {
  if (s_i2cBus != nullptr) return true;
  // Create shared I2C0 master bus (SDA=GPIO7, SCL=GPIO8) directly first — NEVER call
  // i2c_master_get_bus_handle() before i2c_new_master_bus(), which logs
  // "E (9) i2c.master: this port has not been initialized" on cold boot!
  i2c_master_bus_config_t cfg = {};
  cfg.i2c_port          = I2C_NUM_0;
  cfg.sda_io_num        = static_cast<gpio_num_t>(ws_p4_35::kPinI2cSda);
  cfg.scl_io_num        = static_cast<gpio_num_t>(ws_p4_35::kPinI2cScl);
  cfg.clk_source        = I2C_CLK_SRC_DEFAULT;
  cfg.glitch_ignore_cnt = 7;
  cfg.flags.enable_internal_pullup = true;
  const esp_err_t err = i2c_new_master_bus(&cfg, &s_i2cBus);
  if (err == ESP_OK && s_i2cBus != nullptr) {
    return true;
  }
  if (err == ESP_ERR_INVALID_STATE &&
      i2c_master_get_bus_handle(I2C_NUM_0, &s_i2cBus) == ESP_OK &&
      s_i2cBus != nullptr) {
    return true;
  }
  s_i2cBus = nullptr;
  return false;
}

bool i2cEnsureBus() {
  I2cLockGuard lock;
  if (!lock.ok) return false;
  return i2cEnsureBusLocked();
}

bool i2cAddDevLocked(uint8_t addr, i2c_master_dev_handle_t& outHdl) {
  if (!i2cEnsureBusLocked()) return false;
  if (i2c_master_probe(s_i2cBus, addr, kI2cTimeoutMs) != ESP_OK) {
    return false;
  }
  i2c_device_config_t dcfg = {};
  dcfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dcfg.device_address  = addr;
  dcfg.scl_speed_hz    = 400000;
  return (i2c_master_bus_add_device(s_i2cBus, &dcfg, &outHdl) == ESP_OK);
}

bool i2cAddDev(uint8_t addr, i2c_master_dev_handle_t& outHdl) {
  I2cLockGuard lock;
  if (!lock.ok) return false;
  return i2cAddDevLocked(addr, outHdl);
}

bool i2cGetOrAddExtDevLocked(uint8_t addr, i2c_master_dev_handle_t& outHdl) {
  if (addr == kAxp2101Addr && s_axpDev != nullptr)   { outHdl = s_axpDev;   return true; }
  if (addr == kTca9554Addr && s_tcaDev != nullptr)   { outHdl = s_tcaDev;   return true; }
  if (addr == s_touchAddr  && s_touchDev != nullptr) { outHdl = s_touchDev; return true; }
  for (auto& slot : s_extI2cDevs) {
    if (slot.dev != nullptr && slot.addr == addr) {
      outHdl = slot.dev;
      return true;
    }
  }
  i2c_master_dev_handle_t hdl = nullptr;
  if (!i2cAddDevLocked(addr, hdl) || hdl == nullptr) {
    return false;
  }
  for (auto& slot : s_extI2cDevs) {
    if (slot.dev == nullptr) {
      slot.addr = addr;
      slot.dev  = hdl;
      break;
    }
  }
  outHdl = hdl;
  return true;
}

bool i2cWriteReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
  if (!dev) return false;
  I2cLockGuard lock;
  if (!lock.ok) return false;
  const uint8_t buf[2] = { reg, val };
  return (i2c_master_transmit(dev, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK);
}

bool i2cReadReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* dst, size_t len) {
  if (!dev || !dst || len == 0U) return false;
  I2cLockGuard lock;
  if (!lock.ok) return false;
  return (i2c_master_transmit_receive(dev, &reg, 1, dst, len, kI2cTimeoutMs) == ESP_OK);
}

bool i2cWriteReg16(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t val) {
  if (!dev) return false;
  I2cLockGuard lock;
  if (!lock.ok) return false;
  const uint8_t buf[3] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF), val };
  return (i2c_master_transmit(dev, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK);
}

bool i2cReadReg16(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t* dst, size_t len) {
  if (!dev || !dst || len == 0U) return false;
  I2cLockGuard lock;
  if (!lock.ok) return false;
  const uint8_t addr[2] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF) };
  return (i2c_master_transmit_receive(dev, addr, sizeof(addr), dst, len, kI2cTimeoutMs) == ESP_OK);
}

static std::atomic<uint8_t>  s_touchI2cFailStreak{0U};
static std::atomic<uint32_t> s_touchI2cErrors{0U};
static std::atomic<uint32_t> s_touchI2cRecoveries{0U};
static std::atomic<bool>     s_touchI2cOk{true};

void noteTouchI2cResultLocked(bool ok) {
  if (ok) {
    s_touchI2cFailStreak.store(0U, std::memory_order_relaxed);
    s_touchI2cOk.store(true, std::memory_order_relaxed);
    return;
  }
  s_touchI2cErrors.fetch_add(1U, std::memory_order_relaxed);
  const uint8_t streak = static_cast<uint8_t>(s_touchI2cFailStreak.fetch_add(1U, std::memory_order_relaxed) + 1U);
  if (streak >= 3U) {
    // 3-strike automatic I2C0 bus recovery (<= 15 ms bounded: 12 ms xfer + reset + <= 2 ms probe)
    s_touchI2cFailStreak.store(0U, std::memory_order_relaxed);
    if (s_i2cBus != nullptr) {
      if (i2c_master_bus_reset(s_i2cBus) == ESP_OK) {
        s_touchI2cRecoveries.fetch_add(1U, std::memory_order_relaxed);
        const bool probeOk = (s_touchAddr != 0U) &&
                             (i2c_master_probe(s_i2cBus, s_touchAddr, 2) == ESP_OK);
        s_touchI2cOk.store(probeOk, std::memory_order_relaxed);
        return;
      }
    }
    s_touchI2cOk.store(false, std::memory_order_relaxed);
  }
}

bool touchI2cReadReg8Bounded(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* dst, size_t len) {
  if (!dev || !dst || len == 0U) return false;
  I2cLockGuard lock(pdMS_TO_TICKS(10));
  if (!lock.ok) return false; // Contended by PMIC/IO -> skip frame without penalizing touch health
  const bool ok = (i2c_master_transmit_receive(dev, &reg, 1, dst, len, kTouchI2cTimeoutMs) == ESP_OK);
  noteTouchI2cResultLocked(ok);
  return ok;
}

bool touchI2cReadReg16Bounded(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t* dst, size_t len) {
  if (!dev || !dst || len == 0U) return false;
  I2cLockGuard lock(pdMS_TO_TICKS(10));
  if (!lock.ok) return false;
  const uint8_t addr[2] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF) };
  const bool ok = (i2c_master_transmit_receive(dev, addr, sizeof(addr), dst, len, kTouchI2cTimeoutMs) == ESP_OK);
  noteTouchI2cResultLocked(ok);
  return ok;
}

bool touchI2cWriteReg16Bounded(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t val) {
  if (!dev) return false;
  I2cLockGuard lock(pdMS_TO_TICKS(10));
  if (!lock.ok) return false;
  const uint8_t buf[3] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF), val };
  const bool ok = (i2c_master_transmit(dev, buf, sizeof(buf), kTouchI2cTimeoutMs) == ESP_OK);
  noteTouchI2cResultLocked(ok);
  return ok;
}

// -----------------------------------------------------------------------------
// AXP2101 Batteryless 5V USB Initialization + OTG 5V VBUS Rail Enable
// -----------------------------------------------------------------------------

// [GUNK_AXP2101_BAT_TELEMETRY_V3] Atomic lock-free battery telemetry for top-right UI pill
static std::atomic<uint32_t> s_gdAxpBatPacked{0U};

static inline uint32_t gdPackAxp2101BatteryState(uint8_t st0, uint8_t st1, uint8_t vbH, uint8_t vbL, uint8_t socReg) {
    const bool batBit = (st0 & 0x08U) != 0U;
    const uint16_t vbatMv = static_cast<uint16_t>(((static_cast<uint16_t>(vbH & 0x3FU) << 8U) | vbL));
    const bool present = batBit && (vbatMv >= 2500U) && (vbatMv <= 4450U);
    if (!present) return 0U;
    const uint8_t chgPhase = static_cast<uint8_t>(st1 & 0x07U);
    const bool charging = (chgPhase >= 1U && chgPhase <= 3U) || ((st1 & 0x60U) == 0x20U);
    const uint16_t effMv = (charging && vbatMv > 90U) ? static_cast<uint16_t>(vbatMv - 90U) : vbatMv;
    uint8_t pct = 0U;
    if (effMv >= 4120U)      pct = 100U;
    else if (effMv >= 3980U) pct = static_cast<uint8_t>(75U + ((effMv - 3980U) * 25UL) / 140UL);
    else if (effMv >= 3810U) pct = static_cast<uint8_t>(50U + ((effMv - 3810U) * 25UL) / 170UL);
    else if (effMv >= 3650U) pct = static_cast<uint8_t>(25U + ((effMv - 3650U) * 25UL) / 160UL);
    else if (effMv >= 3300U) pct = static_cast<uint8_t>(((effMv - 3300U) * 25UL) / 350UL);
    else                     pct = 1U;
    if (socReg <= 100U) {
        const int diff = static_cast<int>(socReg) - static_cast<int>(pct);
        if (diff >= -25 && diff <= 25) pct = socReg;
    }
    const uint32_t bars = (pct >= 75U) ? 4UL : (pct >= 50U) ? 3UL : (pct >= 22U) ? 2UL : 1UL;
    return 0x01UL | (charging ? 0x02UL : 0UL) | (bars << 2U) |
           (static_cast<uint32_t>(pct) << 8U) | (static_cast<uint32_t>(vbatMv) << 16U);
}

extern "C" uint32_t gdHalGetPackedBatteryStatus() {
    return s_gdAxpBatPacked.load(std::memory_order_relaxed);
}

static std::atomic<uint32_t> s_axpPollCount{0U};
static std::atomic<uint32_t> s_axpI2cErrCount{0U};

extern "C" void gdHalStorePackedBatteryStatus(uint32_t packed) {
    s_gdAxpBatPacked.store(packed, std::memory_order_relaxed);
}

bool axpUpdateBits(uint8_t reg, uint8_t clrMask, uint8_t setMask) {
  if (!s_axpDev) return false;
  uint8_t cur = 0U;
  if (!i2cReadReg8(s_axpDev, reg, &cur, 1U)) {
    return i2cWriteReg8(s_axpDev, reg, setMask);
  }
  const uint8_t nxt = static_cast<uint8_t>((cur & static_cast<uint8_t>(~clrMask)) | setMask);
  return (nxt == cur) ? true : i2cWriteReg8(s_axpDev, reg, nxt);
}

extern "C" bool gdHalPollBatteryStatusIfDue(uint32_t nowMs) {
    static uint32_t s_lastPollMs  = 0U;
    static uint8_t  s_lastPresent = 0xFFU;
    if (nowMs < 2500UL || static_cast<uint32_t>(nowMs - s_lastPollMs) < 2500UL) return true;
    s_lastPollMs = nowMs;

    // Non-contending I2C0 lock so touch polling on Task_InputTouch never jitters!
    I2cLockGuard lock(pdMS_TO_TICKS(15));
    if (!lock.ok) return true;
    if (s_axpDev == nullptr && !i2cAddDevLocked(kAxp2101Addr, s_axpDev)) {
        return true;
    }

    uint8_t st0 = 0U, st1 = 0U, vbH = 0U, vbL = 0U, soc = 0xFFU;
    if (i2cReadReg8(s_axpDev, 0x00U, &st0, 1U) &&
        i2cReadReg8(s_axpDev, 0x01U, &st1, 1U) &&
        i2cReadReg8(s_axpDev, 0x34U, &vbH, 1U) &&
        i2cReadReg8(s_axpDev, 0x35U, &vbL, 1U)) {
        s_axpPollCount.fetch_add(1U, std::memory_order_relaxed);
        (void)i2cReadReg8(s_axpDev, 0xA4U, &soc, 1U);
        const uint32_t pk = gdPackAxp2101BatteryState(st0, st1, vbH, vbL, soc);
        gdHalStorePackedBatteryStatus(pk);
        const uint8_t pres = ((pk & 0x01UL) != 0UL) ? 1U : 0U;
        if (pres != s_lastPresent) {
            s_lastPresent = pres;
            // Enable flat-100mA cell charger ONLY while a valid 2.50..4.45V LiPo cell is detected
            (void)axpUpdateBits(0x18U, 0x02U, pres ? 0x02U : 0x00U);
            (void)axpUpdateBits(0x69U, 0x37U, pres ? 0x01U : 0x00U);
        }
    } else {
        s_axpI2cErrCount.fetch_add(1U, std::memory_order_relaxed);
    }
    return true;
}

extern "C" bool gdHalReadAxp2101ProfileDiag(uint8_t* outChipId,
                                            uint8_t* outReg50,
                                            uint8_t* outReg62,
                                            uint8_t* outReg64,
                                            uint32_t* outPollCount,
                                            uint32_t* outI2cErrCount) {
    if (outPollCount)   *outPollCount   = s_axpPollCount.load(std::memory_order_relaxed);
    if (outI2cErrCount) *outI2cErrCount = s_axpI2cErrCount.load(std::memory_order_relaxed);
    I2cLockGuard lock(pdMS_TO_TICKS(25));
    if (!lock.ok) return false;
    if (s_axpDev == nullptr && !i2cAddDevLocked(kAxp2101Addr, s_axpDev)) return false;
    uint8_t cid = 0U, r50 = 0U, r62 = 0U, r64 = 0U;
    const bool ok = i2cReadReg8(s_axpDev, 0x03U, &cid, 1U) &&
                    i2cReadReg8(s_axpDev, 0x50U, &r50, 1U) &&
                    i2cReadReg8(s_axpDev, 0x62U, &r62, 1U) &&
                    i2cReadReg8(s_axpDev, 0x64U, &r64, 1U);
    if (!ok) {
        s_axpI2cErrCount.fetch_add(1U, std::memory_order_relaxed);
        return false;
    }
    if (outChipId) *outChipId = cid;
    if (outReg50)  *outReg50  = r50;
    if (outReg62)  *outReg62  = r62;
    if (outReg64)  *outReg64  = r64;
    return true;
}

bool initAxp2101BatterylessUsb() {
  if (!i2cAddDev(kAxp2101Addr, s_axpDev)) {
    return false;
  }
  uint8_t chipId = 0;
  uint8_t st0    = 0;
  (void)i2cReadReg8(s_axpDev, 0x03, &chipId, 1);
  (void)i2cReadReg8(s_axpDev, 0x00, &st0, 1);

  // 1. Prevent battery-missing or PWROK fault halts when running purely from 5V USB-C
  (void)i2cWriteReg8(s_axpDev, 0x10, 0x30); // PMU common cfg: disable PWROK auto-shutdown fault
  (void)i2cWriteReg8(s_axpDev, 0x22, 0x02); // Disable battery-fault power-off triggers
  (void)i2cWriteReg8(s_axpDev, 0x50, 0x14); // Disable TS NTC pin (0x50) for 2-pin MX1.25 header

  // 2. Plug-and-play USB OTG + LiPo hybrid input path: VINDPM = 4.36V, VBUS = 1500mA, VSYS = 3.00V floor
  (void)axpUpdateBits(0x15U, 0x0FU, 0x06U);  // VINDPM = 4.36 V
  (void)axpUpdateBits(0x16U, 0x07U, 0x04U);  // VBUS input current limit = 1500 mA
  (void)axpUpdateBits(0x24U, 0x07U, 0x04U);  // VSYS minimum / cutoff floor = 3.00 V

  // 3. Immediately enable 3.30V system & LCD/touch/SD rails (DCDC1 + ALDO1..4 + BLDO1..2 + DLDO1)
  (void)i2cWriteReg8(s_axpDev, 0x82, 0x12); // DCDC1 = 3.30V
  uint8_t dcEn = 0x01;
  if (i2cReadReg8(s_axpDev, 0x80, &dcEn, 1)) {
    dcEn |= 0x01U;
  }
  (void)i2cWriteReg8(s_axpDev, 0x80, dcEn);

  for (uint8_t reg = 0x92; reg <= 0x99; ++reg) {
    if (reg == 0x98) continue; // CPUSLDO skipped
    (void)i2cWriteReg8(s_axpDev, reg, 0x1C);
  }
  uint8_t ldoEn0 = 0xBF;
  if (i2cReadReg8(s_axpDev, 0x90, &ldoEn0, 1)) {
    ldoEn0 |= 0xBFU;
  }
  (void)i2cWriteReg8(s_axpDev, 0x90, ldoEn0);

  // 4. Enable OTG 5V VBUS output / GPIO1 high-drive gate when powered from UART-C
  (void)i2cWriteReg8(s_axpDev, 0x19, 0x06);
  (void)i2cWriteReg8(s_axpDev, 0x27, 0x06);

  for (uint8_t r = 0x48; r <= 0x4A; ++r) {
    (void)i2cWriteReg8(s_axpDev, r, 0xFF);
  }

  // 5. Plug-and-Play Flat-100mA AXP2101 LiPo Profile (Zero NVS Menus, safe for >=250 mAh 2-pin MX1.25 cells):
  //    25 mA pre-charge (0x61), flat 100 mA CC (0x62 = 0x04), 25 mA termination (0x63), 4.20 V CV (0x64)
  (void)axpUpdateBits(0x30U, 0x02U, 0x0DU);  // Enable VBAT / VBUS / VSYS ADCs
  (void)axpUpdateBits(0x68U, 0x01U, 0x01U);  // Enable battery detection
  (void)axpUpdateBits(0x61U, 0x0FU, 0x01U);  // Pre-charge = 25 mA
  (void)axpUpdateBits(0x62U, 0x1FU, 0x04U);  // Constant-current fast charge = flat 100 mA (4 * 25 mA)
  (void)axpUpdateBits(0x63U, 0x1FU, 0x11U);  // Termination = 25 mA + termination enabled
  (void)axpUpdateBits(0x64U, 0x07U, 0x03U);  // CV target = 4.20 V
  (void)axpUpdateBits(0x18U, 0x08U, 0x08U);  // Enable fuel gauge

  uint8_t st1 = 0U, vbH = 0U, vbL = 0U, soc = 0xFFU;
  (void)i2cReadReg8(s_axpDev, 0x00U, &st0, 1U);
  (void)i2cReadReg8(s_axpDev, 0x01U, &st1, 1U);
  (void)i2cReadReg8(s_axpDev, 0x34U, &vbH, 1U);
  (void)i2cReadReg8(s_axpDev, 0x35U, &vbL, 1U);
  (void)i2cReadReg8(s_axpDev, 0xA4U, &soc, 1U);
  const uint32_t pk = gdPackAxp2101BatteryState(st0, st1, vbH, vbL, soc);
  gdHalStorePackedBatteryStatus(pk);
  const bool cellAttached = ((pk & 0x01UL) != 0UL);
  (void)axpUpdateBits(0x18U, 0x02U, cellAttached ? 0x02U : 0x00U);
  (void)axpUpdateBits(0x69U, 0x37U, cellAttached ? 0x01U : 0x00U);
  return true;
}

// -----------------------------------------------------------------------------
// TCA9554 IO Expander (0x20) — 3x retry for post-esptool / USB / JTAG recovery
// -----------------------------------------------------------------------------
void initTca9554IfPresent() {
  s_tcaOk = false;
  for (uint8_t attempt = 0U; attempt < 3U; ++attempt) {
    if (s_tcaDev != nullptr || i2cAddDev(kTca9554Addr, s_tcaDev)) {
      s_tcaOk        = true;
      s_tcaOutShadow = 0xFFU;
      if (i2cWriteReg8(s_tcaDev, 0x02, 0x00) &&
          i2cWriteReg8(s_tcaDev, 0x01, s_tcaOutShadow) &&
          i2cWriteReg8(s_tcaDev, 0x03, 0x00)) {
        return;
      }
      s_tcaOk = false;
    }
    if (attempt < 2U) delay(15);
  }
}

void tcaPulseLcdReset() {
  if (!s_tcaOk || !s_tcaDev) return;
  (void)i2cWriteReg8(s_tcaDev, 0x01, static_cast<uint8_t>(s_tcaOutShadow & ~0x02U));
  delay(20);
  (void)i2cWriteReg8(s_tcaDev, 0x01, s_tcaOutShadow);
}

// -----------------------------------------------------------------------------
// ST7796 80 MHz SPI2 DMA Driver (Un-Mirrored 480x320 Landscape)
// -----------------------------------------------------------------------------
IRAM_ATTR void lcdSpiPreCb(spi_transaction_t* t) {
  const int dcLevel = (t->user != nullptr) ? 1 : 0;
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinLcdDc), dcLevel);
}

void lcdCmd(uint8_t cmd) {
  if (!s_lcdSpi) return;
  spi_transaction_t t = {};
  t.length    = 8;
  t.flags     = SPI_TRANS_USE_TXDATA;
  t.tx_data[0]= cmd;
  t.user      = nullptr; // DC = 0
  spi_device_polling_transmit(s_lcdSpi, &t);
}

void lcdData(const uint8_t* data, size_t len) {
  if (!s_lcdSpi || !data || len == 0) return;
  spi_transaction_t t = {};
  t.length = len * 8U;
  t.user   = reinterpret_cast<void*>(1); // DC = 1
  if (len <= 4U) {
    t.flags = SPI_TRANS_USE_TXDATA;
    memcpy(t.tx_data, data, len);
  } else if (s_dmaChunk && len <= (kDmaChunkPixels * sizeof(uint16_t))) {
    memcpy(s_dmaChunk, data, len);
    t.tx_buffer = s_dmaChunk;
  } else {
    t.tx_buffer = data;
  }
  spi_device_polling_transmit(s_lcdSpi, &t);
}

void lcdCmdData8(uint8_t cmd, uint8_t val) {
  lcdCmd(cmd);
  lcdData(&val, 1);
}

void applySt7796Madctl() {
  if (!s_lcdSpi) return;
  const uint8_t madctl = s_flip180 ? kSt7796MadctlUsbRight : kSt7796MadctlUsbLeft;
  spi_device_acquire_bus(s_lcdSpi, portMAX_DELAY);
  lcdCmdData8(0x36, madctl);
  spi_device_release_bus(s_lcdSpi);
}

bool initSt7796Spi80Mhz() {
  pinMode(ws_p4_35::kPinLcdDc, OUTPUT);
  digitalWrite(ws_p4_35::kPinLcdDc, HIGH);

  pinMode(ws_p4_35::kPinLcdRst, OUTPUT);
  digitalWrite(ws_p4_35::kPinLcdRst, HIGH);
  delay(20);
  digitalWrite(ws_p4_35::kPinLcdRst, LOW);
  tcaPulseLcdReset();
  delay(120);
  digitalWrite(ws_p4_35::kPinLcdRst, HIGH);
  delay(120);

  spi_bus_config_t buscfg = {};
  buscfg.mosi_io_num     = ws_p4_35::kPinLcdMosi;
  buscfg.miso_io_num     = -1;
  buscfg.sclk_io_num     = ws_p4_35::kPinLcdSclk;
  buscfg.quadwp_io_num   = -1;
  buscfg.quadhd_io_num   = -1;
  buscfg.max_transfer_sz = static_cast<int>(kDmaChunkPixels * sizeof(uint16_t) + 64U);

  if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
    return false;
  }

  spi_device_interface_config_t devcfg = {};
  devcfg.clock_speed_hz = static_cast<int>(ws_p4_35::kLcdSpiHz);
  devcfg.mode           = 3; // Waveshare Arduino_ST7796 uses SPI_MODE3
  devcfg.spics_io_num   = ws_p4_35::kPinLcdCs;
  devcfg.queue_size     = 4;
  devcfg.flags          = SPI_DEVICE_NO_DUMMY;
  devcfg.pre_cb         = lcdSpiPreCb;

  if (spi_bus_add_device(SPI2_HOST, &devcfg, &s_lcdSpi) != ESP_OK) {
    s_lcdSpi = nullptr;
    return false;
  }

  if (!s_dmaChunk) {
    s_dmaChunk = static_cast<uint16_t*>(
        heap_caps_malloc(kDmaChunkPixels * sizeof(uint16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
  }

  // Exact Waveshare ST7796 IPS register sequence (matching ws_p4_35_ref Arduino_ST7796.h & lv_st7796.c):
  //   0xB6 = {0x80, 0x22, 0x3B} (SS=1, GS=0)
  // Paired with un-mirrored landscape MADCTL (kSt7796MadctlUsbLeft/Right):
  //   0xA8 (MY | MV | BGR) -> left-side USB-C ports upright
  //   0x68 (MX | MV | BGR) -> right-side USB-C ports (180-deg landscape flip)
  lcdCmdData8(0x3A, 0x55); // RGB565 16-bit
  lcdCmdData8(0xF0, 0xC3);
  lcdCmdData8(0xF0, 0x96);
  lcdCmdData8(0xB4, 0x01);
  {
    const uint8_t b6[3] = { 0x80, 0x22, 0x3B };
    lcdCmd(0xB6); lcdData(b6, sizeof(b6));
  }
  {
    const uint8_t e8[8] = { 0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33 };
    lcdCmd(0xE8); lcdData(e8, sizeof(e8));
  }
  lcdCmdData8(0xC1, 0x06);
  lcdCmdData8(0xC2, 0xA7);
  lcdCmdData8(0xC5, 0x18);
  {
    const uint8_t e0[14] = {
      0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B
    };
    lcdCmd(0xE0); lcdData(e0, sizeof(e0));
  }
  {
    const uint8_t e1[14] = {
      0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B
    };
    lcdCmd(0xE1); lcdData(e1, sizeof(e1));
  }
  lcdCmdData8(0xF0, 0x3C);
  lcdCmdData8(0xF0, 0x69);

  const uint8_t madctl = s_flip180 ? kSt7796MadctlUsbRight : kSt7796MadctlUsbLeft;
  lcdCmdData8(0x36, madctl);
  lcdCmd(0x21); // INVON (IPS panel)
  lcdCmd(0x11); // SLPOUT
  delay(120);
  lcdCmd(0x38); // Idle mode off
  lcdCmd(0x29); // DISPON
  delay(50);

  return (s_dmaChunk != nullptr);
}

// -----------------------------------------------------------------------------
// FT6336 (0x38) / GT911 (0x5D / 0x14) Capacitive Multi-Touch Init & Read
// -----------------------------------------------------------------------------
bool probeTouchAddresses() {
  if (i2cAddDev(kFt6336Addr, s_touchDev)) {
    s_touchKind = P4TouchKind::FT6336;
    s_touchAddr = kFt6336Addr;
    return true;
  }
  if (i2cAddDev(kGt911AddrPrimary, s_touchDev)) {
    s_touchKind = P4TouchKind::GT911;
    s_touchAddr = kGt911AddrPrimary;
    return true;
  }
  if (i2cAddDev(kGt911AddrBackup, s_touchDev)) {
    s_touchKind = P4TouchKind::GT911;
    s_touchAddr = kGt911AddrBackup;
    return true;
  }
  return false;
}

bool initP4Touch(bool forceHwReset) {
  pinMode(ws_p4_35::kPinTouchInt, INPUT_PULLUP);
  if (forceHwReset) {
    pinMode(ws_p4_35::kPinTouchRst, OUTPUT);
    digitalWrite(ws_p4_35::kPinTouchRst, LOW);
    delay(15);
    digitalWrite(ws_p4_35::kPinTouchRst, HIGH);
    delay(80);
  }
  if (probeTouchAddresses()) {
    return true;
  }
  if (!forceHwReset) {
    pinMode(ws_p4_35::kPinTouchRst, OUTPUT);
    digitalWrite(ws_p4_35::kPinTouchRst, LOW);
    delay(15);
    digitalWrite(ws_p4_35::kPinTouchRst, HIGH);
    delay(80);
    if (probeTouchAddresses()) {
      return true;
    }
  }
  s_touchKind = P4TouchKind::NONE;
  return false;
}

inline void mapPortraitTouchToLandscape(uint16_t rawX, uint16_t rawY, int16_t& outX, int16_t& outY) {
  // Portrait FT6336/GT911 coordinates (matching ws_p4_35_ref 03_Drawing_board.ino):
  //   rawX in 0..319 (portrait left -> right)
  //   rawY in 0..479 (portrait top  -> bottom / USB-C end)
  // Paired with 0xB6 = {0x80, 0x22, 0x3B} (SS=1, GS=0):
  //   - MADCTL = 0xA8 (USB-C left):  lx = 479 - rawY, ly = rawX
  //   - MADCTL = 0x68 (USB-C right): lx = rawY,       ly = 319 - rawX
  int32_t lx = s_flip180 ? static_cast<int32_t>(rawY) : (479 - static_cast<int32_t>(rawY));
  int32_t ly = s_flip180 ? (319 - static_cast<int32_t>(rawX)) : static_cast<int32_t>(rawX);
  if (lx < 0) lx = 0; else if (lx >= GD_LCD_W) lx = GD_LCD_W - 1;
  if (ly < 0) ly = 0; else if (ly >= GD_LCD_H) ly = GD_LCD_H - 1;
  outX = static_cast<int16_t>(lx);
  outY = static_cast<int16_t>(ly);
}

} // namespace

bool boardHalInit() {
  static bool s_halInited = false;
  static bool s_halLcdOk  = false;
  if (s_halInited) return s_halLcdOk;
  s_halInited = true;

  const esp_reset_reason_t rstReason = esp_reset_reason();
  const bool isColdPowerOn = (rstReason == ESP_RST_POWERON);

  // Pre-allocate reusable 64-byte-aligned 4 KB internal DMA bounce buffer early in boot
  // while internal DMA heap is completely unfragmented (prevents sdmmc_cmd 0x101 errors).
  ensureSdDmaBounceAllocated();
  if (!s_shutdownHooked) {
    if (esp_register_shutdown_handler(&gdHalShutdownHandler) == ESP_OK) {
      s_shutdownHooked = true;
    }
  }

  // 1. VERY FIRST HARDWARE STEP: Hold onboard SDIO C6 in reset (GPIO54 LOW), mute PA (GPIO53 LOW),
  //    keep LCD backlight dark at 0, and create the shared I2C0 master bus (SDA=GPIO7, SCL=GPIO8) ONCE
  //    before any driver touches I2C0!
  gpio_hold_dis(static_cast<gpio_num_t>(ws_p4_35::kPinLcdBl));

  gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset));
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);

  gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl));
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 0);

  boardHalSetBacklight255(0);

  if (isColdPowerOn) {
    // Give batteryless 5V VBUS & AXP2101 internal I2C state machine 20 ms settle on cold plug-in
    delay(20);
  }
  // Always run deterministic 9-clock I2C0 recovery + STOP before creating I2C0 master bus so
  // ESP_RST_USB / ESP_RST_JTAG / ESP_RST_SW / esptool RTS-reset never leaves an I2C slave mid-byte.
  recoverI2c0BusBeforeMasterInit();
  if (!isColdPowerOn) {
    resetSdLdoAndGateBeforeMount();
  }
  (void)i2cEnsureMutex();
  (void)i2cEnsureBus();

  // 2. Configure AXP2101 batteryless 5V USB + 3.3V LCD/touch/audio/SD rails + OTG VBUS,
  //    with 3x retry + rail stabilization before LCD/Touch hardware resets!
  s_pmicOk = false;
  for (uint8_t attempt = 0U; attempt < 3U && !s_pmicOk; ++attempt) {
    if (attempt > 0U) {
      if (s_i2cBus != nullptr) {
        (void)i2c_master_bus_reset(s_i2cBus);
      }
      delay(25);
    }
    s_pmicOk = initAxp2101BatterylessUsb();
  }
  if (isColdPowerOn) {
    delay(35);
  } else {
    delay(20);
  }
  initTca9554IfPresent();

  // Load persisted 180-deg landscape flip preference if set
  {
    Preferences p;
    if (p.begin("gd_hal", true)) {
      s_flip180 = p.getBool("flip180", false);
      p.end();
    }
  }

  // 3. Initialize ST7796 80 MHz SPI2 DMA in un-mirrored 480x320 landscape (includes clean LCD RST pulse)
  const bool lcdOk = initSt7796Spi80Mhz();
  boardHalFillRect565(0, 0, GD_LCD_W, GD_LCD_H, 0x0000U);

  // 4. Initialize FT6336 (or GT911) touch (deterministic hardware reset on warm/USB/JTAG reset)
  (void)initP4Touch(!isColdPowerOn);

  // 5. Mount 4-bit SDIO 3.0 MicroSD once at boot if inserted
  (void)boardHalReprobeSdNow();

  s_halLcdOk = lcdOk;
  return lcdOk;
}

SET_LOOP_TASK_STACK_SIZE(12288);

static bool boardHalEnsureSdRawHw();

namespace {
SemaphoreHandle_t s_gdSdProbeMtx          = nullptr;
volatile uint32_t s_gdLastSdFailMs        = 0U;
volatile bool     s_gdFirstProbeLogged    = false;
volatile bool     s_gdInitialProbeKnown   = false;
volatile bool     s_gdUnmountForRebootOk  = false;
static constexpr uint32_t kGdSdRetryIntervalMs = 10000UL; // 10 s empty-slot backoff

// Repairs arduino-esp32 3.3.12 SD_MMC.cpp bug where `host.flags = SDMMC_HOST_FLAG_4BIT` strips
// SDMMC_HOST_FLAG_DEINIT_ARG, causing unmount to call `deinit_p` via 0-arg `deinit()` union.
struct GdSdmmcCardFix : public fs::SDMMCFS {
  static void ensureSlotSafeDeinitFlag(fs::SDMMCFS& inst) {
    sdmmc_card_t* fs::SDMMCFS::* pm = &GdSdmmcCardFix::_card;
    sdmmc_card_t* c = inst.*pm;
    if (c != nullptr) {
      c->host.flags |= SDMMC_HOST_FLAG_DEINIT_ARG;
    }
  }
};

bool isP4HostedSdioActive() {
  if (gunkdongBleClientWasStartedThisBoot()) return true;
#if defined(CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE) || defined(CONFIG_ESP_HOSTED_ENABLED)
  if (hostedIsInitialized()) return true;
#endif
  sdmmc_host_state_t hst{};
  if (sdmmc_host_get_state(&hst) == ESP_OK && hst.host_initialized && hst.num_of_init_slots > 0) {
    return !s_sdMounted || (hst.num_of_init_slots > 1);
  }
  return false;
}

// Non-destructive Slot 0 card check when esp_hosted owns SDMMC Slot 1:
// Uses sdmmc_host_init_slot(0) + sdmmc_host_deinit_slot(0) ONLY so an empty MicroSD slot (0x107)
// NEVER calls SD_MMC.begin()'s broken cleanup or sdmmc_host_deinit()!
bool probeSlot0CardNonDestructive() {
  pinMode(ws_p4_35::kPinSdPwrGate, OUTPUT);
  digitalWrite(ws_p4_35::kPinSdPwrGate, LOW);
  delay(25);

  esp_ldo_channel_handle_t ldoHdl = nullptr;
  esp_ldo_channel_config_t ldoCfg = {};
  ldoCfg.chan_id    = ws_p4_35::kSdLdoChannel;
  ldoCfg.voltage_mv = 3300;
  (void)esp_ldo_acquire_channel(&ldoCfg, &ldoHdl);

  sdmmc_host_state_t hst{};
  const bool hadHost = (sdmmc_host_get_state(&hst) == ESP_OK && hst.host_initialized);
  if (!hadHost) {
    if (sdmmc_host_init() != ESP_OK) {
      if (ldoHdl) (void)esp_ldo_release_channel(ldoHdl);
      return false;
    }
  }

  sdmmc_slot_config_t slot0 = {};
  slot0.clk   = GPIO_NUM_0;
  slot0.cmd   = GPIO_NUM_0;
  slot0.d0    = GPIO_NUM_0;
  slot0.d1    = GPIO_NUM_0;
  slot0.d2    = GPIO_NUM_0;
  slot0.d3    = GPIO_NUM_0;
  slot0.d4    = GPIO_NUM_0;
  slot0.d5    = GPIO_NUM_0;
  slot0.d6    = GPIO_NUM_0;
  slot0.d7    = GPIO_NUM_0;
  slot0.cd    = SDMMC_SLOT_NO_CD;
  slot0.wp    = SDMMC_SLOT_NO_WP;
  slot0.width = 4;
  slot0.flags = 0;

  esp_log_level_set("sdmmc_common", ESP_LOG_NONE);
  esp_log_level_set("sdmmc_req", ESP_LOG_NONE);
  esp_log_level_set("sdmmc_cmd", ESP_LOG_NONE);

  bool cardPresent = false;
  if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_0, &slot0) == ESP_OK) {
    sdmmc_host_t host0       = SDMMC_HOST_DEFAULT();
    host0.slot               = SDMMC_HOST_SLOT_0;
    host0.flags              = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DEINIT_ARG;
    host0.max_freq_khz       = SDMMC_FREQ_DEFAULT;
    host0.command_timeout_ms = 80;

    sdmmc_card_t* tmpCard = static_cast<sdmmc_card_t*>(
        heap_caps_calloc(1, sizeof(sdmmc_card_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (tmpCard != nullptr) {
      cardPresent = (sdmmc_card_init(&host0, tmpCard) == ESP_OK);
      heap_caps_free(tmpCard);
    }
    // Decrements Slot 0 refcount ONLY; leaves SDMMC host & esp_hosted Slot 1 completely alive!
    (void)sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
  } else if (!hadHost) {
    (void)sdmmc_host_deinit();
  }

  if (ldoHdl != nullptr) {
    (void)esp_ldo_release_channel(ldoHdl);
  }
  return cardPresent;
}

bool gdRunSdHardwareProbeLocked(bool explicitManualRetry) {
  if (boardHalSdMounted()) return true;
  const uint32_t now = millis();
  const bool hostedActive = isP4HostedSdioActive();

  // After initial boot probe, block all automatic background/UI empty-slot probes when hosted is active,
  // and enforce a 10 s backoff otherwise unless the user explicitly tapped "Mount / Retry MicroSD".
  if (s_gdInitialProbeKnown && !explicitManualRetry) {
    if (hostedActive) {
      return false;
    }
    if (s_gdLastSdFailMs != 0U && (uint32_t)(now - s_gdLastSdFailMs) < kGdSdRetryIntervalMs) {
      return false;
    }
  }

  if (s_gdFirstProbeLogged || hostedActive) {
    esp_log_level_set("sdmmc_common", ESP_LOG_NONE);
    esp_log_level_set("vfs_fat_sdmmc", ESP_LOG_NONE);
  }

  // CRITICAL: When esp_hosted / onboard C6 BLE owns SDMMC Slot 1, verify a card responds on Slot 0
  // via slot-safe deinit_slot(0) BEFORE ever calling SD_MMC.begin()!
  if (hostedActive && !probeSlot0CardNonDestructive()) {
    s_gdFirstProbeLogged  = true;
    s_gdInitialProbeKnown = true;
    const uint32_t t      = millis();
    s_gdLastSdFailMs      = (t == 0U) ? 1U : t;
    return false;
  }

  const bool ok         = boardHalEnsureSdRawHw();
  s_gdFirstProbeLogged  = true;
  s_gdInitialProbeKnown = true;
  if (!ok) {
    const uint32_t t = millis();
    s_gdLastSdFailMs = (t == 0U) ? 1U : t;
  } else {
    s_gdLastSdFailMs = 0U;
    esp_log_level_set("sdmmc_common", ESP_LOG_ERROR);
    esp_log_level_set("vfs_fat_sdmmc", ESP_LOG_ERROR);
  }
  return ok;
}
} // namespace

bool boardHalManualRetrySd() {
  if (boardHalSdMounted()) return true;
  if (!s_gdSdProbeMtx) {
    s_gdSdProbeMtx = xSemaphoreCreateMutex();
  }
  if (s_gdSdProbeMtx && xSemaphoreTake(s_gdSdProbeMtx, pdMS_TO_TICKS(1000)) == pdTRUE) {
    const bool ok = gdRunSdHardwareProbeLocked(true);
    xSemaphoreGive(s_gdSdProbeMtx);
    return ok;
  }
  return boardHalSdMounted();
}

bool boardHalReprobeSdNow() {
  if (boardHalSdMounted()) return true;
  // Once boot mount status is known and esp_hosted BLE is active, automatic internal callers
  // (Security Access, backup_store, etc.) must NEVER trigger empty-slot SD_MMC probing!
  if (s_gdInitialProbeKnown && isP4HostedSdioActive()) {
    return false;
  }
  if (!s_gdSdProbeMtx) {
    s_gdSdProbeMtx = xSemaphoreCreateMutex();
  }
  if (s_gdSdProbeMtx && xSemaphoreTake(s_gdSdProbeMtx, pdMS_TO_TICKS(800)) == pdTRUE) {
    const bool ok = gdRunSdHardwareProbeLocked(!s_gdInitialProbeKnown);
    xSemaphoreGive(s_gdSdProbeMtx);
    return ok;
  }
  return boardHalSdMounted();
}

bool boardHalEnsureSd() {
  if (boardHalSdMounted()) return true;
  // Latch boot mount result: zero background SD_MMC polling once initial boot probe has completed.
  // Explicit user "Mount / Retry MicroSD" actions call boardHalManualRetrySd().
  if (s_gdInitialProbeKnown) {
    return false;
  }
  return boardHalReprobeSdNow();
}

static bool boardHalEnsureSdRawHw() {
  if (s_sdMounted) return true;
  ensureSdDmaBounceAllocated();
  // Enable Q1 AO3401 MicroSD VDD switch (active LOW on GPIO45) + internal LDO_VO4 (ch 4)
  pinMode(ws_p4_35::kPinSdPwrGate, OUTPUT);
  digitalWrite(ws_p4_35::kPinSdPwrGate, LOW);
  delay(30);

  SD_MMC.setPowerChannel(ws_p4_35::kSdLdoChannel);
  if (!SD_MMC.setPins(ws_p4_35::kPinSdClk, ws_p4_35::kPinSdCmd,
                      ws_p4_35::kPinSdD0, ws_p4_35::kPinSdD1,
                      ws_p4_35::kPinSdD2, ws_p4_35::kPinSdD3)) {
    return false;
  }
  if (!SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_HIGHSPEED, 16)) {
    return false;
  }
  GdSdmmcCardFix::ensureSlotSafeDeinitFlag(SD_MMC);
  s_sdMounted = (SD_MMC.cardType() != CARD_NONE);
  return s_sdMounted;
}

void boardHalAllowSdUnmountForReboot() {
  s_gdUnmountForRebootOk = true;
}

void boardHalUnmountSd() {
  if (s_sdMounted) {
    // Protect active esp_hosted SDIO Slot 1 during normal runtime; only unmount when rebooting
    // or when esp_hosted is inactive.
    if (isP4HostedSdioActive() && !s_gdUnmountForRebootOk) {
      return;
    }
    GdSdmmcCardFix::ensureSlotSafeDeinitFlag(SD_MMC);
    SD_MMC.end();
    s_sdMounted = false;
  }
}

size_t boardHalSdReadChunked(fs::File& f, uint8_t* dst, size_t len) {
  if (!f || !dst || len == 0U) return 0U;
  ensureSdDmaBounceAllocated();
  if (esp_ptr_internal(dst) && esp_ptr_dma_capable(dst) && (reinterpret_cast<uintptr_t>(dst) & 63U) == 0U) {
    return f.read(dst, len);
  }
  if (!s_sdDmaBuf || !s_sdDmaMtx || xSemaphoreTake(s_sdDmaMtx, pdMS_TO_TICKS(2000)) != pdTRUE) {
    return f.read(dst, len);
  }
  size_t total = 0U;
  while (total < len) {
    const size_t take = ((len - total) > kSdDmaBounceBytes) ? kSdDmaBounceBytes : (len - total);
    const size_t got  = f.read(s_sdDmaBuf, take);
    if (got > 0U) {
      memcpy(dst + total, s_sdDmaBuf, got);
      total += got;
    }
    if (got < take) break;
  }
  xSemaphoreGive(s_sdDmaMtx);
  return total;
}

size_t boardHalSdWriteChunked(fs::File& f, const uint8_t* src, size_t len) {
  if (!f || !src || len == 0U) return 0U;
  ensureSdDmaBounceAllocated();
  if (esp_ptr_internal(src) && esp_ptr_dma_capable(src) && (reinterpret_cast<uintptr_t>(src) & 63U) == 0U) {
    return f.write(src, len);
  }
  if (!s_sdDmaBuf || !s_sdDmaMtx || xSemaphoreTake(s_sdDmaMtx, pdMS_TO_TICKS(2000)) != pdTRUE) {
    return f.write(src, len);
  }
  size_t total = 0U;
  while (total < len) {
    const size_t take = ((len - total) > kSdDmaBounceBytes) ? kSdDmaBounceBytes : (len - total);
    memcpy(s_sdDmaBuf, src + total, take);
    const size_t put = f.write(s_sdDmaBuf, take);
    total += put;
    if (put < take) break;
  }
  xSemaphoreGive(s_sdDmaMtx);
  return total;
}

bool boardHalSdMounted() {
  return s_sdMounted;
}

fs::FS& boardHalSdFs() {
  return SD_MMC;
}

void boardHalPushRect565(int16_t x, int16_t y, int16_t w, int16_t h, const uint16_t* be565) {
  if (!s_lcdSpi || !s_dmaChunk || !be565 || w <= 0 || h <= 0) return;
  if (x < 0 || y < 0 || (x + w) > GD_LCD_W || (y + h) > GD_LCD_H) return;

  const uint16_t xe = static_cast<uint16_t>(x + w - 1);
  const uint16_t ye = static_cast<uint16_t>(y + h - 1);
  const uint8_t caset[4] = {
    static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(x & 0xFF),
    static_cast<uint8_t>(xe >> 8), static_cast<uint8_t>(xe & 0xFF)
  };
  const uint8_t raset[4] = {
    static_cast<uint8_t>(y >> 8), static_cast<uint8_t>(y & 0xFF),
    static_cast<uint8_t>(ye >> 8), static_cast<uint8_t>(ye & 0xFF)
  };

  spi_device_acquire_bus(s_lcdSpi, portMAX_DELAY);
  lcdCmd(0x2A); lcdData(caset, 4);
  lcdCmd(0x2B); lcdData(raset, 4);
  lcdCmd(0x2C);

  const size_t totalPx = static_cast<size_t>(w) * static_cast<size_t>(h);
  const bool srcIsInternalDma = esp_ptr_dma_capable(be565);
  size_t offset = 0;
  while (offset < totalPx) {
    const size_t chunkPx = ((totalPx - offset) > kDmaChunkPixels) ? kDmaChunkPixels : (totalPx - offset);
    spi_transaction_t t = {};
    t.length = chunkPx * 16U;
    t.user   = reinterpret_cast<void*>(1); // DC = 1
    if (srcIsInternalDma) {
      t.tx_buffer = be565 + offset;
    } else {
      memcpy(s_dmaChunk, be565 + offset, chunkPx * sizeof(uint16_t));
      t.tx_buffer = s_dmaChunk;
    }
    spi_device_polling_transmit(s_lcdSpi, &t);
    offset += chunkPx;
  }
  spi_device_release_bus(s_lcdSpi);
}

void boardHalFillRect565(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t be565Color) {
  if (!s_lcdSpi || !s_dmaChunk || w <= 0 || h <= 0) return;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if ((x + w) > GD_LCD_W) w = GD_LCD_W - x;
  if ((y + h) > GD_LCD_H) h = GD_LCD_H - y;
  if (w <= 0 || h <= 0) return;

  const size_t totalPx = static_cast<size_t>(w) * static_cast<size_t>(h);
  const size_t fillPx  = (totalPx < kDmaChunkPixels) ? totalPx : kDmaChunkPixels;
  for (size_t i = 0; i < fillPx; ++i) {
    s_dmaChunk[i] = be565Color;
  }

  const uint16_t xe = static_cast<uint16_t>(x + w - 1);
  const uint16_t ye = static_cast<uint16_t>(y + h - 1);
  const uint8_t caset[4] = {
    static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(x & 0xFF),
    static_cast<uint8_t>(xe >> 8), static_cast<uint8_t>(xe & 0xFF)
  };
  const uint8_t raset[4] = {
    static_cast<uint8_t>(y >> 8), static_cast<uint8_t>(y & 0xFF),
    static_cast<uint8_t>(ye >> 8), static_cast<uint8_t>(ye & 0xFF)
  };

  spi_device_acquire_bus(s_lcdSpi, portMAX_DELAY);
  lcdCmd(0x2A); lcdData(caset, 4);
  lcdCmd(0x2B); lcdData(raset, 4);
  lcdCmd(0x2C);

  size_t rem = totalPx;
  while (rem > 0) {
    const size_t chunkPx = (rem > fillPx) ? fillPx : rem;
    spi_transaction_t t = {};
    t.length    = chunkPx * 16U;
    t.tx_buffer = s_dmaChunk;
    t.user      = reinterpret_cast<void*>(1);
    spi_device_polling_transmit(s_lcdSpi, &t);
    rem -= chunkPx;
  }
  spi_device_release_bus(s_lcdSpi);
}

void boardHalSetBacklight255(uint8_t level0to255) {
  if (!s_blAttached) {
    s_blAttached = ledcAttach(ws_p4_35::kPinLcdBl, 5000, 10);
  }
  if (s_blAttached) {
    const uint32_t duty = (1023UL * level0to255 + 127UL) / 255UL;
    ledcWrite(ws_p4_35::kPinLcdBl, duty);
  }
  s_bl255 = level0to255;
}

uint8_t boardHalGetBacklight255() {
  return s_bl255;
}

void boardHalSetBacklight(uint8_t pct0to100) {
  if (pct0to100 > 100U) pct0to100 = 100U;
  boardHalSetBacklight255(static_cast<uint8_t>((255UL * pct0to100 + 50UL) / 100UL));
}

uint8_t boardHalGetBacklight() {
  return static_cast<uint8_t>((100UL * s_bl255 + 127UL) / 255UL);
}

void boardHalSetPanelSleep(bool sleep) {
  if (!s_lcdSpi) return;
  spi_device_acquire_bus(s_lcdSpi, portMAX_DELAY);
  if (sleep) {
    lcdCmd(0x28); // DISPOFF
    delay(20);
    lcdCmd(0x10); // SLPIN
  } else {
    lcdCmd(0x11); // SLPOUT
    delay(120);
    lcdCmd(0x29); // DISPON
  }
  spi_device_release_bus(s_lcdSpi);
}

void boardHalSetLandscapeFlip(bool flip180) {
  if (s_flip180 == flip180) return;
  s_flip180 = flip180;
  applySt7796Madctl();
  Preferences p;
  if (p.begin("gd_hal", false)) {
    p.putBool("flip180", s_flip180);
    p.end();
  }
}

bool boardHalGetLandscapeFlip() {
  return s_flip180;
}

static uint8_t s_lastTouchIds[5] = {0U, 1U, 2U, 3U, 4U};

bool boardHalGetTouchI2cDiag(uint32_t* outRecoveries, uint32_t* outErrors) {
  if (outRecoveries) *outRecoveries = s_touchI2cRecoveries.load(std::memory_order_relaxed);
  if (outErrors)     *outErrors     = s_touchI2cErrors.load(std::memory_order_relaxed);
  return (s_touchKind != P4TouchKind::NONE) && (s_touchDev != nullptr) &&
         s_touchI2cOk.load(std::memory_order_relaxed);
}

uint8_t boardHalLastTouchId(uint8_t idx) {
  return (idx < 5U) ? s_lastTouchIds[idx] : idx;
}

uint8_t boardHalReadTouchPoints(int16_t* outX, int16_t* outY, uint8_t maxPts) {
  if (s_touchKind == P4TouchKind::NONE || !s_touchDev || !outX || !outY || maxPts == 0U) return 0U;
  if (maxPts > 5U) maxPts = 5U;

  if (s_touchKind == P4TouchKind::FT6336) {
    uint8_t raw[11] = {};
    if (!touchI2cReadReg8Bounded(s_touchDev, 0x02, raw, 11U)) return 0U;
    const uint8_t reported = raw[0] & 0x0FU;
    if (reported == 0U || reported > 2U) {
      return 0U;
    }
    uint8_t validCnt = 0U;
    for (uint8_t i = 0; i < 2U && validCnt < maxPts; ++i) {
      const uint8_t* p = raw + 1U + i * 6U; // i=0 -> Reg 0x03, i=1 -> Reg 0x09
      const uint8_t evFlag = (p[0] >> 6) & 0x03U;
      if (evFlag != 0x00U && evFlag != 0x02U) continue; // only Put-Down (0) or Contact (2)
      const uint16_t rx = static_cast<uint16_t>(((p[0] & 0x0FU) << 8) | p[1]);
      const uint16_t ry = static_cast<uint16_t>(((p[2] & 0x0FU) << 8) | p[3]);
      if (rx >= 320U || ry >= 480U) continue;
      uint8_t tid = static_cast<uint8_t>((p[2] >> 4) & 0x0FU);
      if (tid >= 5U) tid = i;
      mapPortraitTouchToLandscape(rx, ry, outX[validCnt], outY[validCnt]);
      s_lastTouchIds[validCnt] = tid;
      validCnt++;
    }
    return validCnt;
  } else {
    uint8_t st = 0;
    if (!touchI2cReadReg16Bounded(s_touchDev, 0x814E, &st, 1)) return 0U;
    const uint8_t cnt = st & 0x0FU;
    if ((st & 0x80U) == 0U || cnt == 0U || cnt > 5U) {
      if ((st & 0x80U) != 0U) (void)touchI2cWriteReg16Bounded(s_touchDev, 0x814E, 0);
      return 0U;
    }
    uint8_t pt[5 * 8] = {};
    const bool ok = touchI2cReadReg16Bounded(s_touchDev, 0x814F, pt, cnt * 8U);
    (void)touchI2cWriteReg16Bounded(s_touchDev, 0x814E, 0);
    if (!ok) return 0U;
    const uint8_t lim = (cnt < maxPts) ? cnt : maxPts;
    for (uint8_t i = 0; i < lim; ++i) {
      const uint8_t* p = pt + i * 8U;
      const uint16_t rx = static_cast<uint16_t>(p[1] | (p[2] << 8));
      const uint16_t ry = static_cast<uint16_t>(p[3] | (p[4] << 8));
      mapPortraitTouchToLandscape(rx, ry, outX[i], outY[i]);
      s_lastTouchIds[i] = static_cast<uint8_t>(p[0] & 0x0FU);
    }
    return lim;
  }
}

bool boardHalReadTouch(int16_t& outX, int16_t& outY) {
  return boardHalReadTouchPoints(&outX, &outY, 1U) > 0U;
}

const char* boardHalName() {
  return "WS-ESP32-P4-3.5";
}

const char* boardHalTouchName() {
  switch (s_touchKind) {
    case P4TouchKind::FT6336: return "FT6336 (0x38)";
    case P4TouchKind::GT911:  return "GT911";
    default:                  return "NONE";
  }
}

bool boardHalPmicReady() {
  return s_pmicOk;
}

bool boardHalTouchReady() {
  return s_touchKind != P4TouchKind::NONE;
}

void boardHalLatchBacklightLowForReboot() {
  boardHalSetBacklight255(0);
  pinMode(ws_p4_35::kPinLcdBl, OUTPUT);
  digitalWrite(ws_p4_35::kPinLcdBl, LOW);
  gpio_hold_en(static_cast<gpio_num_t>(ws_p4_35::kPinLcdBl));
}

bool boardHalI2cProbe7(uint8_t addr7) {
  I2cLockGuard lock;
  if (!lock.ok || !i2cEnsureBusLocked()) return false;
  return (i2c_master_probe(s_i2cBus, addr7, kI2cTimeoutMs) == ESP_OK);
}

bool boardHalI2cWriteReg8(uint8_t addr7, uint8_t reg, uint8_t val) {
  I2cLockGuard lock;
  if (!lock.ok) return false;
  i2c_master_dev_handle_t dev = nullptr;
  if (!i2cGetOrAddExtDevLocked(addr7, dev) || dev == nullptr) return false;
  const uint8_t buf[2] = { reg, val };
  return (i2c_master_transmit(dev, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK);
}

bool boardHalI2cReadReg8(uint8_t addr7, uint8_t reg, uint8_t* dst, size_t len) {
  if (!dst || len == 0U) return false;
  I2cLockGuard lock;
  if (!lock.ok) return false;
  i2c_master_dev_handle_t dev = nullptr;
  if (!i2cGetOrAddExtDevLocked(addr7, dev) || dev == nullptr) return false;
  return (i2c_master_transmit_receive(dev, &reg, 1, dst, len, kI2cTimeoutMs) == ESP_OK);
}

#endif // CONFIG_IDF_TARGET_ESP32P4
