/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone Display Mutex & Park-Gate Snapshot
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef S3_MASTER_SHARED_STATE_H
#define S3_MASTER_SHARED_STATE_H

#include <Arduino.h>
#include <atomic>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "user_config.h"
#include "shared_protocol.h"

enum SdLoggingMode : uint8_t {
    LOG_OFF  = 0,
    LOG_IBUS = 1,
    LOG_PBUS = 2,
    LOG_BOTH = 3
};

struct UiOutboundCmd {
    uint8_t type;
    uint8_t u8Val;
};

struct VehicleStateSnapshot {
    bool     c2LinkOk        = false;
    bool     c1LinkOk        = false;
    bool     pbusOk          = false;
    bool     ibusOk          = false;
    uint32_t c2LastRxMs      = 0;
    uint32_t c1LastRxMs      = 0;

    uint8_t  powerMode       = ICM_PWR_SLEEP_OFF;
    uint16_t rpm             = 0;
    uint16_t speedKph10      = 0;
    uint8_t  gearPrndm       = 0;
    uint8_t  instBrt         = 255;
    uint16_t batteryMv       = 0;
    uint16_t ign060Word      = 0;

    uint16_t rtcYear         = 2026;
    uint8_t  rtcMonth        = 12;
    uint8_t  rtcDay          = 7;
    int8_t   rtcHour         = -1;
    int8_t   rtcMin          = -1;
    int8_t   rtcSec          = -1;
    uint8_t  rtcStat         = 0;

    float    speedMph        = 0.0f;
    bool     sdReady         = false;
    SdLoggingMode loggingMode = LOG_OFF;
    bool     nightPanel      = false;
    bool     tempUnitF       = true;
};

struct UiPerfStats {
    uint16_t measuredFpsX10     = 0;
    uint8_t  targetFps          = 60;
    bool     backpressurePaused = false;
    uint32_t frameTimeUs        = 0;
    uint32_t dmaFlushUs         = 0;
    uint32_t spiWaitUs          = 0;
};

extern SemaphoreHandle_t g_spi2Mutex;
extern QueueHandle_t     g_uiCmdQueue;
extern TaskHandle_t      g_taskHandleUart;
extern TaskHandle_t      g_taskHandleUsb;
extern TaskHandle_t      g_taskHandleSd;
extern TaskHandle_t      g_taskHandleTouch;
extern TaskHandle_t      g_taskHandleUi;

class Spi2Guard {
public:
    explicit Spi2Guard(bool forSd, uint32_t* outWaitUs = nullptr);
    ~Spi2Guard();
    Spi2Guard(const Spi2Guard&) = delete;
    Spi2Guard& operator=(const Spi2Guard&) = delete;
};

void initSharedState();
void writeSnapshot(const VehicleStateSnapshot& src);
void readSnapshot(VehicleStateSnapshot& dst);
bool pushUiCommand(const UiOutboundCmd& cmd);

void setUiPerfStats(const UiPerfStats& src);
void getUiPerfStats(UiPerfStats& dst);
void setUiFpsStats(uint16_t measuredFpsX10, uint8_t targetFps, bool backpressurePaused);
void getUiFpsStats(uint16_t& measuredFpsX10, uint8_t& targetFps, bool& backpressurePaused);

void     injectSimCrcError(uint32_t count = 1U);
uint32_t getSimCrcErrors();
void     setGaugeTestMode(bool enabled);
bool     toggleGaugeTestMode();
bool     isGaugeTestMode();

#endif // S3_MASTER_SHARED_STATE_H
