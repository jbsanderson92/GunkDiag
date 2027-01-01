/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#ifndef S3_MASTER_DISPLAY_HW_H
#define S3_MASTER_DISPLAY_HW_H

#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <stdint.h>

#include "board_hal.h"
#include "user_config.h"
#include "shared_state.h"

class BoardHalLgfxTouch : public lgfx::ITouch {
public:
    bool init(void) override { return true; }
    void wakeup(void) override {}
    void sleep(void) override {}
    uint_fast8_t getTouchRaw(lgfx::touch_point_t* tp, uint_fast8_t count) override;
};

class BoardHalLgfxPanel : public lgfx::Panel_Device {
public:
    BoardHalLgfxPanel();

    void initBus(void) override {}
    void releaseBus(void) override {}
    bool init(bool use_reset) override;

    void beginTransaction(void) override {}
    void endTransaction(void) override {}

    lgfx::color_depth_t setColorDepth(lgfx::color_depth_t depth) override;
    void setInvert(bool invert) override { _invert = invert; }
    void setRotation(uint_fast8_t r) override;
    void setSleep(bool flg) override;
    void setPowerSave(bool flg) override { (void)flg; }
    void setBrightness(uint8_t brightness) override;

    void writeCommand(uint32_t cmd, uint_fast8_t length) override;
    void writeData(uint32_t data, uint_fast8_t length) override { (void)data; (void)length; }

    void initDMA(void) override {}
    void waitDMA(void) override {}
    bool dmaBusy(void) override { return false; }
    void waitDisplay(void) override {}
    bool displayBusy(void) override { return false; }
    void display(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h) override;

    bool isReadable(void) const override { return _fb != nullptr; }
    bool isBusShared(void) const override { return false; }

    void setWindow(uint_fast16_t xs, uint_fast16_t ys, uint_fast16_t xe, uint_fast16_t ye) override;
    void drawPixelPreclipped(uint_fast16_t x, uint_fast16_t y, uint32_t rawcolor) override;
    void writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, uint32_t rawcolor) override;
    void writeBlock(uint32_t rawcolor, uint32_t len) override;
    void writeImage(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, lgfx::pixelcopy_t* param, bool use_dma) override;
    void writeImageARGB(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, lgfx::pixelcopy_t* param) override;
    void writePixels(lgfx::pixelcopy_t* param, uint32_t len, bool use_dma) override;

    uint32_t readCommand(uint_fast16_t, uint_fast8_t, uint_fast8_t) override { return 0; }
    uint32_t readData(uint_fast8_t, uint_fast8_t) override { return 0; }
    void readRect(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, void* dst, lgfx::pixelcopy_t* param) override;
    void copyRect(uint_fast16_t dst_x, uint_fast16_t dst_y, uint_fast16_t w, uint_fast16_t h, uint_fast16_t src_x, uint_fast16_t src_y) override;

    uint_fast8_t getTouchRaw(lgfx::touch_point_t* tp, uint_fast8_t count) override;

private:
    lgfx::swap565_t* _fb   = nullptr; // 480x320 PSRAM shadow buffer for zero-halo VLWfont alpha readback
    uint16_t         _xpos = 0;
    uint16_t         _ypos = 0;
};

class IcmLgfx : public lgfx::LGFX_Device {
    BoardHalLgfxPanel _panel;
    BoardHalLgfxTouch _touch;

public:
    IcmLgfx();
};

struct StripRegion {
    int16_t y = 0;
    int16_t h = 0;
};

struct FrameRenderTimings {
    uint32_t drawUs     = 0;
    uint32_t dmaWaitUs  = 0;
    uint32_t mutexUs    = 0;
    uint8_t  stripsSent = 0;
};

using StripDrawCallback = void (*)(LGFX_Sprite& sp, int16_t stripY, int16_t stripH, void* ctx);

enum IcmTransitionStyle : uint8_t {
    ICM_TRANS_OFF         = 0,
    ICM_TRANS_CRT_BLINK   = 1,
    ICM_TRANS_H_IRIS      = 2,
    ICM_TRANS_SCANLINE    = 3,
    ICM_TRANS_SMOOTH_FADE = 4,
    ICM_TRANS_COUNT       = 5
};

const char* icmTransitionName(uint8_t style);
uint16_t    icmTransitionLaunchMs(uint8_t style);
uint8_t     icmLoadTransitionStyleNvs();
void        icmSaveTransitionStyleNvs(uint8_t style);
uint32_t    icmLoadTransitionAccentNvs();
void        icmSaveTransitionAccentNvs(uint32_t accentRgb);

uint8_t icmGammaRampUp(uint8_t target, float progress);
uint8_t icmGammaRampDown(uint8_t start, float progress);

class DisplayHw {
public:
    static constexpr int16_t kMaxStripRows      = ICM_DMA_STRIP_ROWS;
    static constexpr uint8_t kMaxViewportStrips = 16U;
    static constexpr int16_t kTopSidDockH       = 0;
    static constexpr int16_t kTopSubHeaderH     = 28;
    static constexpr int16_t kClampedNavBtnW    =
        (BOTTOM_NAV_BTN_W < 56) ? 56 : ((BOTTOM_NAV_BTN_W > 140) ? 140 : BOTTOM_NAV_BTN_W);
    static constexpr int16_t kClampedNavBtnH    =
        (BOTTOM_NAV_BTN_H < 48) ? 48 : ((BOTTOM_NAV_BTN_H > 96) ? 96 : BOTTOM_NAV_BTN_H);
    static constexpr int16_t kBottomNavDockH    = kClampedNavBtnH + 4; // Signature 52 px bottom < / status capsule / > dock

    static_assert(static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(kMaxStripRows) * 2U <= 32768U,
                  "DMA strip must fit inside a single 32 KB SPI GDMA burst");

    bool init();
    uint8_t getTouchPoints(int16_t& x, int16_t& y);
    bool getTouch(int16_t& x, int16_t& y);

    bool renderDirtyStrips(uint32_t dirtyMask, StripDrawCallback drawCb, void* ctx, FrameRenderTimings& outTimings);
    void pushSwappedRows(const lgfx::swap565_t* srcBuf, int16_t yStart, int16_t totalRows);
    IcmLgfx& rawTft() { return tft_; }
    void ensureTopCropBlack(uint32_t* outMutexUs = nullptr);
    void fillBlackScreen(uint32_t* outMutexUs = nullptr);

    uint8_t stripCount() const { return stripCount_; }
    const StripRegion& stripRegion(uint8_t idx) const { return strips_[idx]; }
    uint32_t allStripsMask() const { return (stripCount_ >= 32U) ? 0xFFFFFFFFUL : ((1UL << stripCount_) - 1UL); }
    uint32_t dirtyMaskForYRange(int16_t yTop, int16_t yBot) const;

    void setBacklight(uint8_t level);
    void setBacklightTarget(uint8_t level);
    void tickBacklight();
    bool isBacklightRamping() const { return (curBl_ != targetBl_) || rampActive_; }
    void enterPanelSleep();
    void exitPanelSleep(uint8_t restoreBl);
    bool isPanelSleeping() const { return panelSleeping_; }

    void beginPanelWake(bool instant = false);
    void finishPanelWake(uint8_t target, uint16_t rampMs = 250U);
    bool isWakeFramePending() const { return wakeFramePending_; }

    void configureRevealVisual(uint8_t style, uint8_t targetBl, uint32_t accentRgb);
    void setAutoRevealOnFirstFrame(bool enable);
    bool isRevealPending() const { return revealPending_; }
    void revealAfterFirstFrame(uint8_t target = 0U, uint16_t rampMs = 220U, bool blocking = true);
    void cancelReveal();
    void armTurnOnAfterRender();

    void armPageTransition(int8_t dir, int16_t yTop, int16_t yBot, uint8_t style, uint32_t accentRgb);
    bool isPageTransitionPending() const { return pageTransPending_; }

    void startGammaRamp(uint8_t from, uint8_t to, uint16_t durMs);
    void gammaRampBlocking(uint8_t from, uint8_t to, uint16_t durMs);
    uint8_t liveBacklightLevel() const;

    bool playTransition(uint8_t style, uint16_t durMs, uint32_t accentRgb, bool allowTouchCancel = false);
    void playTransitionOn(uint8_t style, uint16_t durMs, uint8_t targetBl, uint32_t accentRgb);
    bool comfortShutOff(uint8_t style, uint16_t fadeMs, uint32_t accentRgb, bool deferPanelSleep = false);
    void blackoutForReboot(uint8_t style, uint32_t accentRgb);

    bool touchFound() const { return touchFound_; }
    bool spriteReady() const { return spriteReady_; }
    bool isInitialized() const { return initialized_; }
    uint8_t currentBacklight() const { return curBl_; }

private:
    void applyLevel(uint8_t level);
    void fillBlackRaw();
    bool ensureTransSnap();
    void freeTransSnap();
    void pushSnapRowsLocked(int16_t y0, int16_t h);
    void pushSnapColsLocked(int16_t x0, int16_t w, int16_t y0, int16_t h);
    void runPageTransitionNow();
    bool wantSpatialTurnOn() const;
    static void revealTimerCb(void* arg);
    static void revealTaskFn(void* arg);
    bool claimReveal();

    IcmLgfx          tft_{};
    LGFX_Sprite      stripSprite_[2]{{&tft_}, {&tft_}};
    lgfx::swap565_t* dmaBuf_[2]{nullptr, nullptr};
    lgfx::swap565_t* transSnap_  = nullptr;
    StripRegion      strips_[kMaxViewportStrips]{};
    uint8_t          stripCount_       = 0U;
    bool             touchFound_       = false;
    bool             spriteReady_      = false;
    bool             panelSleeping_    = false;
    uint8_t          lastBl_           = 0xFFU;
    uint8_t          curBl_            = 200U;
    uint8_t          targetBl_         = 200U;
    bool             initialized_      = false;
    volatile bool    revealPending_    = false;
    volatile bool    autoReveal_       = true;
    uint8_t          revealTarget_     = 200U;
    uint8_t          revealStyle_      = ICM_TRANS_OFF;
    uint32_t         revealAccent_     = 0x30FF60UL;
    void*            revealTimer_      = nullptr;
    bool             wakeFramePending_ = false;
    bool             wakeInstant_      = false;
    bool             turnOnAfterRender_= false;
    bool             snapCaptured_     = false;
    bool             pageTransPending_ = false;
    int8_t           pageTransDir_     = -1;
    int16_t          pageTransY0_      = 0;
    int16_t          pageTransY1_      = 0;
    uint8_t          pageTransStyle_   = ICM_TRANS_OFF;
    uint32_t         pageTransAccent_  = 0x30FF60UL;
    volatile bool    rampActive_       = false;
    uint8_t          rampFrom_         = 0U;
    uint8_t          rampTo_           = 0U;
    uint16_t         rampDurMs_        = 0U;
    uint32_t         rampStartMs_      = 0U;
};

extern DisplayHw g_displayHw;

#endif // S3_MASTER_DISPLAY_HW_H
