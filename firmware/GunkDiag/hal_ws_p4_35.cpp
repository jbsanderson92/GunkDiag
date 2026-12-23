/*
 * GunkDiag(TM) - Minimal Register/Pin HAL for Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "board_hal.h"

#if defined(CONFIG_IDF_TARGET_ESP32P4)

#include <Preferences.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include <string.h>

namespace {

constexpr uint8_t kAxp2101Addr      = 0x34;
constexpr uint8_t kTca9554Addr      = 0x20;
constexpr uint8_t kFt6336Addr       = 0x38;
constexpr uint8_t kGt911AddrPrimary = 0x5D;
constexpr uint8_t kGt911AddrBackup  = 0x14;
constexpr int     kI2cTimeoutMs     = 60;

// Sitronix ST7796S MADCTL values paired with Waveshare's official 0xB6 = {0x80, 0x22, 0x3B} (SS=1):
//   - 0xE8 (MY | MX | MV | BGR): swap_xy(true) + mirror(true, true)  -> Un-mirrored 480x320, USB-C ports on LEFT
//   - 0x28 (MV | BGR):           swap_xy(true) + mirror(false, false)-> Un-mirrored 480x320, USB-C ports on RIGHT
// (0x68 / 0xA8 single-axis mirror values flip parity against SS=1 and mirror the ST7796 panel.)
constexpr uint8_t kSt7796MadctlUsbLeft  = 0xE8U;
constexpr uint8_t kSt7796MadctlUsbRight = 0x28U;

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

bool i2cEnsureBus() {
  if (s_i2cBus != nullptr) return true;
  if (i2c_master_get_bus_handle(I2C_NUM_0, &s_i2cBus) == ESP_OK && s_i2cBus != nullptr) {
    return true;
  }
  i2c_master_bus_config_t cfg = {};
  cfg.i2c_port          = I2C_NUM_0;
  cfg.sda_io_num        = static_cast<gpio_num_t>(ws_p4_35::kPinI2cSda);
  cfg.scl_io_num        = static_cast<gpio_num_t>(ws_p4_35::kPinI2cScl);
  cfg.clk_source        = I2C_CLK_SRC_DEFAULT;
  cfg.glitch_ignore_cnt = 7;
  cfg.flags.enable_internal_pullup = true;
  if (i2c_new_master_bus(&cfg, &s_i2cBus) != ESP_OK) {
    s_i2cBus = nullptr;
    return false;
  }
  return true;
}

bool i2cAddDev(uint8_t addr, i2c_master_dev_handle_t& outHdl) {
  if (!i2cEnsureBus()) return false;
  if (i2c_master_probe(s_i2cBus, addr, kI2cTimeoutMs) != ESP_OK) {
    return false;
  }
  i2c_device_config_t dcfg = {};
  dcfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dcfg.device_address  = addr;
  dcfg.scl_speed_hz    = 400000;
  return (i2c_master_bus_add_device(s_i2cBus, &dcfg, &outHdl) == ESP_OK);
}

bool i2cWriteReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
  if (!dev) return false;
  const uint8_t buf[2] = { reg, val };
  return (i2c_master_transmit(dev, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK);
}

bool i2cReadReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* dst, size_t len) {
  if (!dev) return false;
  return (i2c_master_transmit_receive(dev, &reg, 1, dst, len, kI2cTimeoutMs) == ESP_OK);
}

bool i2cWriteReg16(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t val) {
  if (!dev) return false;
  const uint8_t buf[3] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF), val };
  return (i2c_master_transmit(dev, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK);
}

bool i2cReadReg16(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t* dst, size_t len) {
  if (!dev) return false;
  const uint8_t addr[2] = { static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF) };
  return (i2c_master_transmit_receive(dev, addr, sizeof(addr), dst, len, kI2cTimeoutMs) == ESP_OK);
}

// -----------------------------------------------------------------------------
// AXP2101 Batteryless 5V USB Initialization + OTG 5V VBUS Rail Enable
// -----------------------------------------------------------------------------
bool initAxp2101BatterylessUsb() {
  if (!i2cAddDev(kAxp2101Addr, s_axpDev)) {
    return false;
  }
  uint8_t chipId = 0;
  uint8_t st1    = 0;
  (void)i2cReadReg8(s_axpDev, 0x03, &chipId, 1);
  (void)i2cReadReg8(s_axpDev, 0x00, &st1, 1);

  // 1. Prevent battery-missing or PWROK fault halts when running purely from 5V USB-C
  (void)i2cWriteReg8(s_axpDev, 0x10, 0x30); // PMU common cfg: disable PWROK auto-shutdown fault
  (void)i2cWriteReg8(s_axpDev, 0x22, 0x02); // Disable battery-fault power-off triggers
  (void)i2cWriteReg8(s_axpDev, 0x50, 0x14); // Disable TS NTC thermistor pin to charger (no floating NTC fault)

  // 2. Raise USB VBUS input current limit to 2000 mA / unlimited & VINDPM 4.36V for LCD + GunkDong OTG load
  (void)i2cWriteReg8(s_axpDev, 0x14, 0x06); // VINDPM = 4.36V
  (void)i2cWriteReg8(s_axpDev, 0x15, 0x06); // Input current limit = 2000 mA / unlimited
  (void)i2cWriteReg8(s_axpDev, 0x16, 0x05); // VSYS min = 4.1V

  // 3. Batteryless safety: if no Li-Ion cell is attached, disable cell charger
  const bool batPresent = ((st1 & 0x08U) != 0U);
  uint8_t chgCtrl = 0;
  if (i2cReadReg8(s_axpDev, 0x18, &chgCtrl, 1)) {
    if (!batPresent) {
      chgCtrl &= static_cast<uint8_t>(~0x02U);
    }
    (void)i2cWriteReg8(s_axpDev, 0x18, chgCtrl);
  }

  // 4. Immediately enable 3.30V system & LCD/touch/SD rails (DCDC1 + ALDO1..4 + BLDO1..2 + DLDO1)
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

  // 5. Enable OTG 5V VBUS output / GPIO1 high-drive gate when powered from UART-C
  (void)i2cWriteReg8(s_axpDev, 0x19, 0x06);
  (void)i2cWriteReg8(s_axpDev, 0x27, 0x06);

  for (uint8_t r = 0x48; r <= 0x4A; ++r) {
    (void)i2cWriteReg8(s_axpDev, r, 0xFF);
  }
  return true;
}

// -----------------------------------------------------------------------------
// TCA9554 IO Expander (0x20)
// -----------------------------------------------------------------------------
void initTca9554IfPresent() {
  if (!i2cAddDev(kTca9554Addr, s_tcaDev)) {
    s_tcaOk = false;
    return;
  }
  s_tcaOk = true;
  (void)i2cWriteReg8(s_tcaDev, 0x02, 0x00);
  s_tcaOutShadow = 0xFFU;
  (void)i2cWriteReg8(s_tcaDev, 0x01, s_tcaOutShadow);
  (void)i2cWriteReg8(s_tcaDev, 0x03, 0x00);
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
  // Paired with un-mirrored landscape MADCTL:
  //   0xE8 (MY | MX | MV | BGR = swap_xy + mirror(true, true))  -> left-side USB-C ports upright
  //   0x28 (MV | BGR           = swap_xy + mirror(false, false))-> 180-deg landscape flip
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

bool initP4Touch() {
  if (probeTouchAddresses()) {
    return true;
  }
  pinMode(ws_p4_35::kPinTouchInt, INPUT_PULLUP);
  pinMode(ws_p4_35::kPinTouchRst, OUTPUT);
  digitalWrite(ws_p4_35::kPinTouchRst, LOW);
  delay(15);
  digitalWrite(ws_p4_35::kPinTouchRst, HIGH);
  delay(80);
  if (probeTouchAddresses()) {
    return true;
  }
  s_touchKind = P4TouchKind::NONE;
  return false;
}

inline void mapPortraitTouchToLandscape(uint16_t rawX, uint16_t rawY, int16_t& outX, int16_t& outY) {
  // Portrait FT6336/GT911 coordinates (matching ws_p4_35_ref 03_Drawing_board.ino):
  //   rawX in 0..319 (portrait left -> right)
  //   rawY in 0..479 (portrait top  -> bottom / USB-C end)
  // Paired with 0xB6 = {0x80, 0x22, 0x3B}:
  //   - MADCTL = 0xE8 (USB-C left):  lx = 479 - rawY, ly = rawX
  //   - MADCTL = 0x28 (USB-C right): lx = rawY,       ly = 319 - rawX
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

  gpio_hold_dis(static_cast<gpio_num_t>(ws_p4_35::kPinLcdBl));

  // Load persisted 180-deg landscape flip preference if set
  {
    Preferences p;
    if (p.begin("gd_hal", true)) {
      s_flip180 = p.getBool("flip180", false);
      p.end();
    }
  }

  // 1. Hold onboard SDIO ESP32-C6 wireless chip in reset (GPIO54 LOW) & mute PA (GPIO53 LOW)
  gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset));
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);

  gpio_reset_pin(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl));
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinPaCtrl), 0);

  // 2. Keep backlight dark until first frame is pushed
  boardHalSetBacklight255(0);

  // 3. Bring up I2C0 (SDA=GPIO7, SCL=GPIO8) -> AXP2101 batteryless 5V USB + TCA9554
  i2cEnsureBus();
  s_pmicOk = initAxp2101BatterylessUsb();
  initTca9554IfPresent();

  // 4. Initialize ST7796 80 MHz SPI2 DMA in un-mirrored 480x320 landscape
  const bool lcdOk = initSt7796Spi80Mhz();
  boardHalFillRect565(0, 0, GD_LCD_W, GD_LCD_H, 0x0000U);

  // 5. Initialize FT6336 (or GT911) touch
  (void)initP4Touch();

  // 6. Mount 4-bit SDIO 3.0 MicroSD if inserted
  (void)boardHalEnsureSd();

  s_halLcdOk = lcdOk;
  return lcdOk;
}

bool boardHalEnsureSd() {
  if (s_sdMounted) return true;
  // Enable Q1 AO3401 MicroSD VDD switch (active LOW on GPIO45) + internal LDO_VO4 (ch 4)
  pinMode(ws_p4_35::kPinSdPwrGate, OUTPUT);
  digitalWrite(ws_p4_35::kPinSdPwrGate, LOW);
  delay(25);

  SD_MMC.setPowerChannel(ws_p4_35::kSdLdoChannel);
  if (!SD_MMC.setPins(ws_p4_35::kPinSdClk, ws_p4_35::kPinSdCmd,
                      ws_p4_35::kPinSdD0, ws_p4_35::kPinSdD1,
                      ws_p4_35::kPinSdD2, ws_p4_35::kPinSdD3)) {
    return false;
  }
  if (!SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_HIGHSPEED, 12)) {
    return false;
  }
  s_sdMounted = (SD_MMC.cardType() != CARD_NONE);
  return s_sdMounted;
}

void boardHalUnmountSd() {
  if (s_sdMounted) {
    SD_MMC.end();
    s_sdMounted = false;
  }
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

uint8_t boardHalReadTouchPoints(int16_t* outX, int16_t* outY, uint8_t maxPts) {
  if (s_touchKind == P4TouchKind::NONE || !s_touchDev || !outX || !outY || maxPts == 0U) return 0U;
  if (maxPts > 5U) maxPts = 5U;

  if (s_touchKind == P4TouchKind::FT6336) {
    uint8_t raw[1 + 5 * 6] = {};
    if (!i2cReadReg8(s_touchDev, 0x02, raw, 1U + maxPts * 6U)) return 0U;
    const uint8_t reported = raw[0] & 0x0FU;
    if (reported == 0U || reported > 5U) return 0U;
    const uint8_t lim = (reported < maxPts) ? reported : maxPts;
    uint8_t validCnt = 0U;
    for (uint8_t i = 0; i < lim; ++i) {
      const uint8_t* p = raw + 1U + i * 6U;
      const uint8_t evFlag = (p[0] >> 6) & 0x03U;
      if (evFlag == 0x01U) continue; // lift-up event
      const uint16_t rx = static_cast<uint16_t>(((p[0] & 0x0FU) << 8) | p[1]);
      const uint16_t ry = static_cast<uint16_t>(((p[2] & 0x0FU) << 8) | p[3]);
      mapPortraitTouchToLandscape(rx, ry, outX[validCnt], outY[validCnt]);
      validCnt++;
    }
    return validCnt;
  } else {
    uint8_t st = 0;
    if (!i2cReadReg16(s_touchDev, 0x814E, &st, 1)) return 0U;
    const uint8_t cnt = st & 0x0FU;
    if ((st & 0x80U) == 0U || cnt == 0U || cnt > 5U) {
      if ((st & 0x80U) != 0U) (void)i2cWriteReg16(s_touchDev, 0x814E, 0);
      return 0U;
    }
    uint8_t pt[5 * 8] = {};
    const bool ok = i2cReadReg16(s_touchDev, 0x814F, pt, cnt * 8U);
    (void)i2cWriteReg16(s_touchDev, 0x814E, 0);
    if (!ok) return 0U;
    const uint8_t lim = (cnt < maxPts) ? cnt : maxPts;
    for (uint8_t i = 0; i < lim; ++i) {
      const uint8_t* p = pt + i * 8U;
      const uint16_t rx = static_cast<uint16_t>(p[1] | (p[2] << 8));
      const uint16_t ry = static_cast<uint16_t>(p[3] | (p[4] << 8));
      mapPortraitTouchToLandscape(rx, ry, outX[i], outY[i]);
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

#endif // CONFIG_IDF_TARGET_ESP32P4
