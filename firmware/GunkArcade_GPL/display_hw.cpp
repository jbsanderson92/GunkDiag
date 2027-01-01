/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#include "display_hw.h"
#include "touch_nav.h"
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <math.h>
#include <string.h>

DisplayHw g_displayHw;

namespace {
constexpr int16_t kDmaBounceRows = 16;
static_assert(kDmaBounceRows > 0 && kDmaBounceRows <= DisplayHw::kMaxStripRows,
              "kDmaBounceRows must fit within DisplayHw::kMaxStripRows");
} // namespace

// =============================================================================
// Dual-Board LovyanGFX Panel & Multi-Touch Adapter -> board_hal.h
// =============================================================================
uint_fast8_t BoardHalLgfxTouch::getTouchRaw(lgfx::touch_point_t* tp, uint_fast8_t count) {
    if (!tp || count == 0U) return 0U;
    const uint8_t lim = (count > 5U) ? 5U : static_cast<uint8_t>(count);
    int16_t xs[5]{};
    int16_t ys[5]{};
    const uint8_t n = boardHalReadTouchPoints(xs, ys, lim);
    for (uint8_t i = 0U; i < n; ++i) {
        tp[i].x    = xs[i];
        tp[i].y    = ys[i];
        tp[i].size = 1U;
        tp[i].id   = boardHalLastTouchId(i);
    }
    return n;
}

BoardHalLgfxPanel::BoardHalLgfxPanel() {
    _cfg.memory_width  = ICM_LCD_WIDTH;
    _cfg.memory_height = ICM_LCD_HEIGHT;
    _cfg.panel_width   = ICM_LCD_WIDTH;
    _cfg.panel_height  = ICM_LCD_HEIGHT;
    _cfg.offset_x      = 0;
    _cfg.offset_y      = 0;
    _cfg.readable      = true;
    _cfg.bus_shared    = false;
    _width             = ICM_LCD_WIDTH;
    _height            = ICM_LCD_HEIGHT;
    _xs                = 0;
    _ys                = 0;
    _xe                = ICM_LCD_WIDTH - 1;
    _ye                = ICM_LCD_HEIGHT - 1;
    _write_depth       = lgfx::color_depth_t::rgb565_2Byte;
    _read_depth        = lgfx::color_depth_t::rgb565_2Byte;
}

bool BoardHalLgfxPanel::init(bool use_reset) {
    (void)use_reset;
    const bool ok = boardHalInit();
    _width        = ICM_LCD_WIDTH;
    _height       = ICM_LCD_HEIGHT;
    _xs           = 0;
    _ys           = 0;
    _xe           = ICM_LCD_WIDTH - 1;
    _ye           = ICM_LCD_HEIGHT - 1;
    _write_depth  = lgfx::color_depth_t::rgb565_2Byte;
    _read_depth   = lgfx::color_depth_t::rgb565_2Byte;
    if (!_fb) {
        _fb = static_cast<lgfx::swap565_t*>(
            heap_caps_calloc(static_cast<size_t>(ICM_LCD_WIDTH) * ICM_LCD_HEIGHT,
                             sizeof(lgfx::swap565_t),
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    return ok;
}

lgfx::color_depth_t BoardHalLgfxPanel::setColorDepth(lgfx::color_depth_t depth) {
    (void)depth;
    _write_depth = lgfx::color_depth_t::rgb565_2Byte;
    _read_depth  = lgfx::color_depth_t::rgb565_2Byte;
    return _write_depth;
}

void BoardHalLgfxPanel::setRotation(uint_fast8_t r) {
    // Hardware landscape orientation (480x320) & optional 180-deg flip are managed natively by boardHal
    _rotation = r & 7U;
    _width    = ICM_LCD_WIDTH;
    _height   = ICM_LCD_HEIGHT;
    _xs       = 0;
    _ys       = 0;
    _xe       = ICM_LCD_WIDTH - 1;
    _ye       = ICM_LCD_HEIGHT - 1;
}

void BoardHalLgfxPanel::setSleep(bool flg) {
    boardHalSetPanelSleep(flg);
}

void BoardHalLgfxPanel::setBrightness(uint8_t brightness) {
    boardHalSetBacklight255(brightness);
}

void BoardHalLgfxPanel::writeCommand(uint32_t cmd, uint_fast8_t length) {
    (void)length;
    const uint8_t c = static_cast<uint8_t>(cmd & 0xFFU);
    if (c == 0x10U) {
        boardHalSetPanelSleep(true);
    } else if (c == 0x11U || c == 0x29U) {
        boardHalSetPanelSleep(false);
    }
}

void BoardHalLgfxPanel::display(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h) {
    (void)x; (void)y; (void)w; (void)h;
}

void BoardHalLgfxPanel::setWindow(uint_fast16_t xs, uint_fast16_t ys, uint_fast16_t xe, uint_fast16_t ye) {
    if (xs >= ICM_LCD_WIDTH)  xs = ICM_LCD_WIDTH - 1;
    if (xe >= ICM_LCD_WIDTH)  xe = ICM_LCD_WIDTH - 1;
    if (ys >= ICM_LCD_HEIGHT) ys = ICM_LCD_HEIGHT - 1;
    if (ye >= ICM_LCD_HEIGHT) ye = ICM_LCD_HEIGHT - 1;
    _xs   = static_cast<uint16_t>(xs);
    _ys   = static_cast<uint16_t>(ys);
    _xe   = static_cast<uint16_t>(xe);
    _ye   = static_cast<uint16_t>(ye);
    _xpos = _xs;
    _ypos = _ys;
}

void BoardHalLgfxPanel::drawPixelPreclipped(uint_fast16_t x, uint_fast16_t y, uint32_t rawcolor) {
    if (x >= ICM_LCD_WIDTH || y >= ICM_LCD_HEIGHT) return;
    const uint16_t c16 = static_cast<uint16_t>(rawcolor);
    if (_fb) {
        *reinterpret_cast<uint16_t*>(&_fb[static_cast<size_t>(y) * ICM_LCD_WIDTH + x]) = c16;
    }
    boardHalFillRect565(static_cast<int16_t>(x), static_cast<int16_t>(y), 1, 1, c16);
}

void BoardHalLgfxPanel::writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y,
                                                uint_fast16_t w, uint_fast16_t h, uint32_t rawcolor) {
    if (w == 0U || h == 0U || x >= ICM_LCD_WIDTH || y >= ICM_LCD_HEIGHT) return;
    if (x + w > ICM_LCD_WIDTH)  w = ICM_LCD_WIDTH - x;
    if (y + h > ICM_LCD_HEIGHT) h = ICM_LCD_HEIGHT - y;
    const uint16_t c16 = static_cast<uint16_t>(rawcolor);
    if (_fb) {
        for (uint_fast16_t r = 0U; r < h; ++r) {
            uint16_t* row = reinterpret_cast<uint16_t*>(&_fb[static_cast<size_t>(y + r) * ICM_LCD_WIDTH + x]);
            for (uint_fast16_t i = 0U; i < w; ++i) {
                row[i] = c16;
            }
        }
    }
    boardHalFillRect565(static_cast<int16_t>(x), static_cast<int16_t>(y),
                        static_cast<int16_t>(w), static_cast<int16_t>(h), c16);
}

void BoardHalLgfxPanel::writeBlock(uint32_t rawcolor, uint32_t length) {
    while (length > 0U) {
        uint32_t h = 1U;
        const uint32_t w = min<uint32_t>(length, static_cast<uint32_t>(_xe + 1U - _xpos));
        if (length >= (w << 1) && _xpos == _xs) {
            h = min<uint32_t>(length / w, static_cast<uint32_t>(_ye + 1U - _ypos));
        }
        writeFillRectPreclipped(_xpos, _ypos, w, h, rawcolor);
        _xpos = static_cast<uint16_t>(_xpos + w);
        if (_xpos <= _xe) return;
        _xpos = _xs;
        _ypos = static_cast<uint16_t>(_ypos + h);
        if (_ypos > _ye) _ypos = _ys;
        length -= w * h;
    }
}

void BoardHalLgfxPanel::writeImage(uint_fast16_t x, uint_fast16_t y,
                                   uint_fast16_t w, uint_fast16_t h,
                                   lgfx::pixelcopy_t* param, bool use_dma) {
    (void)use_dma;
    if (!param || w == 0U || h == 0U || x >= ICM_LCD_WIDTH || y >= ICM_LCD_HEIGHT) return;
    if (x + w > ICM_LCD_WIDTH)  w = ICM_LCD_WIDTH - x;
    if (y + h > ICM_LCD_HEIGHT) h = ICM_LCD_HEIGHT - y;

    // Fast path: non-transparent swap565_t (used by DisplayHw ping-pong DMA strips, Tech 2, WIS, games)
    if (param->transp == lgfx::pixelcopy_t::NON_TRANSP && param->no_convert) {
        const uint32_t sw  = param->src_bitwidth;
        const uint16_t* s0 = static_cast<const uint16_t*>(param->src_data) +
                             static_cast<size_t>(param->src_y) * sw + param->src_x;
        if (_fb) {
            for (uint_fast16_t r = 0U; r < h; ++r) {
                memcpy(&_fb[static_cast<size_t>(y + r) * ICM_LCD_WIDTH + x],
                       s0 + static_cast<size_t>(r) * sw,
                       static_cast<size_t>(w) * sizeof(uint16_t));
            }
        }
        if (sw == w) {
            boardHalPushRect565(static_cast<int16_t>(x), static_cast<int16_t>(y),
                                static_cast<int16_t>(w), static_cast<int16_t>(h), s0);
        } else {
            for (uint_fast16_t r = 0U; r < h; ++r) {
                boardHalPushRect565(static_cast<int16_t>(x), static_cast<int16_t>(y + r),
                                    static_cast<int16_t>(w), 1, s0 + static_cast<size_t>(r) * sw);
            }
        }
        return;
    }

    // Generic path: pixel format conversion / transparency (e.g. VLWfont alpha-blended scanlines)
    lgfx::swap565_t rowBuf[ICM_LCD_WIDTH];
    const uint32_t sx32  = param->src_x32;
    uint32_t       sy32  = param->src_y32;
    const uint32_t nexty = 1U << lgfx::pixelcopy_t::FP_SCALE;

    for (uint_fast16_t r = 0U; r < h; ++r) {
        lgfx::swap565_t* dstLine = _fb ? &_fb[static_cast<size_t>(y + r) * ICM_LCD_WIDTH] : rowBuf;
        const int32_t basePos = _fb ? static_cast<int32_t>(x) : 0;
        const int32_t endPos  = basePos + static_cast<int32_t>(w);
        int32_t pos = basePos;

        while (pos < endPos) {
            const int32_t copiedEnd = static_cast<int32_t>(param->fp_copy(dstLine, pos, endPos, param));
            if (copiedEnd > pos) {
                const int16_t segX = static_cast<int16_t>(x + (pos - basePos));
                const int16_t segW = static_cast<int16_t>(copiedEnd - pos);
                boardHalPushRect565(segX, static_cast<int16_t>(y + r), segW, 1,
                                    reinterpret_cast<const uint16_t*>(&dstLine[pos]));
                pos = copiedEnd;
            }
            if (pos < endPos) {
                if (param->fp_skip) {
                    const int32_t skipped = static_cast<int32_t>(param->fp_skip(pos, endPos, param));
                    pos = (skipped > pos) ? skipped : (pos + 1);
                } else {
                    break;
                }
            }
        }
        param->src_x32 = sx32;
        sy32 += nexty;
        param->src_y32 = sy32;
    }
}

void BoardHalLgfxPanel::writeImageARGB(uint_fast16_t x, uint_fast16_t y,
                                       uint_fast16_t w, uint_fast16_t h,
                                       lgfx::pixelcopy_t* param) {
    writeImage(x, y, w, h, param, false);
}

void BoardHalLgfxPanel::writePixels(lgfx::pixelcopy_t* param, uint32_t length, bool use_dma) {
    (void)use_dma;
    if (!param || length == 0U) return;
    lgfx::swap565_t rowBuf[ICM_LCD_WIDTH];
    uint_fast16_t x = _xpos;
    uint_fast16_t y = _ypos;
    while (length > 0U) {
        const uint_fast16_t lineLen = min<uint_fast16_t>(static_cast<uint_fast16_t>(_xe - x + 1U),
                                                         static_cast<uint_fast16_t>(min<uint32_t>(length, ICM_LCD_WIDTH)));
        lgfx::swap565_t* dst = _fb ? &_fb[static_cast<size_t>(y) * ICM_LCD_WIDTH + x] : rowBuf;
        param->fp_copy(dst, 0, lineLen, param);
        boardHalPushRect565(static_cast<int16_t>(x), static_cast<int16_t>(y),
                            static_cast<int16_t>(lineLen), 1,
                            reinterpret_cast<const uint16_t*>(dst));
        x = static_cast<uint_fast16_t>(x + lineLen);
        if (x > _xe) {
            x = _xs;
            y = (y != _ye) ? static_cast<uint_fast16_t>(y + 1U) : _ys;
        }
        length -= lineLen;
    }
    _xpos = static_cast<uint16_t>(x);
    _ypos = static_cast<uint16_t>(y);
}

void BoardHalLgfxPanel::readRect(uint_fast16_t x, uint_fast16_t y,
                                 uint_fast16_t w, uint_fast16_t h,
                                 void* dst, lgfx::pixelcopy_t* param) {
    if (!dst || !param || w == 0U || h == 0U) return;
    if (!_fb || x >= ICM_LCD_WIDTH || y >= ICM_LCD_HEIGHT) {
        memset(dst, 0, static_cast<size_t>(w) * h * 2U);
        return;
    }
    if (x + w > ICM_LCD_WIDTH)  w = ICM_LCD_WIDTH - x;
    if (y + h > ICM_LCD_HEIGHT) h = ICM_LCD_HEIGHT - y;

    if (param->no_convert) {
        uint8_t* d = static_cast<uint8_t*>(dst);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(lgfx::swap565_t);
        for (uint_fast16_t r = 0U; r < h; ++r) {
            memcpy(d, &_fb[static_cast<size_t>(y + r) * ICM_LCD_WIDTH + x], rowBytes);
            d += rowBytes;
        }
        return;
    }

    uint_fast32_t pos = 0U;
    const uint32_t x32 = static_cast<uint32_t>(x) << lgfx::pixelcopy_t::FP_SCALE;
    for (uint_fast16_t r = 0U; r < h; ++r) {
        param->src_y32  = 0U;
        param->src_x32  = x32;
        param->src_data = &_fb[static_cast<size_t>(y + r) * ICM_LCD_WIDTH];
        param->fp_copy(dst, pos, pos + w, param);
        pos += w;
    }
}

void BoardHalLgfxPanel::copyRect(uint_fast16_t dst_x, uint_fast16_t dst_y,
                                 uint_fast16_t w, uint_fast16_t h,
                                 uint_fast16_t src_x, uint_fast16_t src_y) {
    if (!_fb || w == 0U || h == 0U) return;
    if (src_x + w > ICM_LCD_WIDTH || dst_x + w > ICM_LCD_WIDTH) return;
    if (src_y + h > ICM_LCD_HEIGHT || dst_y + h > ICM_LCD_HEIGHT) return;

    lgfx::swap565_t tmp[ICM_LCD_WIDTH];
    const int32_t add = (src_y < dst_y) ? -1 : 1;
    int32_t pos       = (src_y < dst_y) ? static_cast<int32_t>(h) - 1 : 0;
    for (uint_fast16_t count = 0U; count < h; ++count) {
        const size_t sy = static_cast<size_t>(src_y + pos);
        const size_t dy = static_cast<size_t>(dst_y + pos);
        memcpy(tmp, &_fb[sy * ICM_LCD_WIDTH + src_x], static_cast<size_t>(w) * sizeof(lgfx::swap565_t));
        memcpy(&_fb[dy * ICM_LCD_WIDTH + dst_x], tmp, static_cast<size_t>(w) * sizeof(lgfx::swap565_t));
        boardHalPushRect565(static_cast<int16_t>(dst_x), static_cast<int16_t>(dy),
                            static_cast<int16_t>(w), 1, reinterpret_cast<const uint16_t*>(tmp));
        pos += add;
    }
}

uint_fast8_t BoardHalLgfxPanel::getTouchRaw(lgfx::touch_point_t* tp, uint_fast8_t count) {
    return _touch ? _touch->getTouchRaw(tp, count) : 0U;
}

IcmLgfx::IcmLgfx() {
    _brightness = 0;
    {
        auto tcfg  = _touch.config();
        tcfg.x_min = 0;
        tcfg.x_max = ICM_LCD_WIDTH - 1;
        tcfg.y_min = 0;
        tcfg.y_max = ICM_LCD_HEIGHT - 1;
        _touch.config(tcfg);
        _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
}

// =============================================================================
// Transition metadata + NVS mirror (namespace "icm2_ux", key "trans")
// =============================================================================
const char* icmTransitionName(uint8_t style) {
    switch (style) {
        case ICM_TRANS_CRT_BLINK:   return "CRT Blink";
        case ICM_TRANS_H_IRIS:      return "Horizontal Iris";
        case ICM_TRANS_SCANLINE:    return "Scanline Wipe";
        case ICM_TRANS_SMOOTH_FADE: return "Smooth Fade";
        case ICM_TRANS_OFF:
        default:                    return "OFF";
    }
}

uint16_t icmTransitionLaunchMs(uint8_t style) {
    switch (style) {
        case ICM_TRANS_CRT_BLINK:   return 380U;
        case ICM_TRANS_H_IRIS:      return 320U;
        case ICM_TRANS_SCANLINE:    return 340U;
        case ICM_TRANS_SMOOTH_FADE: return 420U;
        case ICM_TRANS_OFF:
        default:                    return 150U;
    }
}

uint8_t icmLoadTransitionStyleNvs() {
    Preferences p;
    uint8_t v = ICM_TRANS_OFF;
    if (p.begin("icm2_ux", true)) {
        v = p.getUChar("trans", ICM_TRANS_OFF);
        p.end();
    }
    return (v < ICM_TRANS_COUNT) ? v : static_cast<uint8_t>(ICM_TRANS_OFF);
}

void icmSaveTransitionStyleNvs(uint8_t style) {
    if (style >= ICM_TRANS_COUNT) style = ICM_TRANS_OFF;
    if (icmLoadTransitionStyleNvs() == style) return;
    Preferences p;
    if (p.begin("icm2_ux", false)) {
        p.putUChar("trans", style);
        p.end();
    }
}

uint32_t icmLoadTransitionAccentNvs() {
    Preferences p;
    uint32_t rgb = 0x30FF60UL;
    if (p.begin("icm2_ux", true)) {
        rgb = p.getULong("accent", 0x30FF60UL);
        p.end();
    }
    return (rgb != 0U) ? (rgb & 0xFFFFFFUL) : 0x30FF60UL;
}

void icmSaveTransitionAccentNvs(uint32_t accentRgb) {
    accentRgb &= 0xFFFFFFUL;
    if (accentRgb == 0U) accentRgb = 0x30FF60UL;
    if (icmLoadTransitionAccentNvs() == accentRgb) return;
    Preferences p;
    if (p.begin("icm2_ux", false)) {
        p.putULong("accent", accentRgb);
        p.end();
    }
}

uint8_t icmGammaRampUp(uint8_t target, float progress) {
    const float p = (progress <= 0.0f) ? 0.0f : ((progress >= 1.0f) ? 1.0f : progress);
    return static_cast<uint8_t>(lroundf(static_cast<float>(target) * powf(p, 2.2f)));
}

uint8_t icmGammaRampDown(uint8_t start, float progress) {
    const float p = (progress <= 0.0f) ? 0.0f : ((progress >= 1.0f) ? 1.0f : progress);
    return static_cast<uint8_t>(lroundf(static_cast<float>(start) * powf(1.0f - p, 2.2f)));
}

bool DisplayHw::init() {
    {
        Spi2Guard guard(false);
        tft_.setBrightness(0);
        tft_.init();
        tft_.setBrightness(0);
        tft_.setRotation(ICM_LCD_ROTATION);
        tft_.fillScreen(0x000000);
    }

    const int16_t uiTop     = static_cast<int16_t>(constrain(TOP_CROP_PIXELS, 0, ICM_LCD_HEIGHT - 140));
    const int16_t subEnd    = static_cast<int16_t>(uiTop + kTopSubHeaderH);
    const int16_t footStart = static_cast<int16_t>(ICM_LCD_HEIGHT - kBottomNavDockH);

    stripCount_ = 0U;
    auto appendChunks = [&](int16_t yStart, int16_t yEnd) {
        int16_t y = yStart;
        while (y < yEnd && stripCount_ < kMaxViewportStrips) {
            const int16_t h = static_cast<int16_t>(min<int>(kMaxStripRows, yEnd - y));
            strips_[stripCount_].y = y;
            strips_[stripCount_].h = h;
            stripCount_++;
            y = static_cast<int16_t>(y + h);
        }
    };

    if (uiTop > 0) {
        appendChunks(0, uiTop);
    }
    appendChunks(uiTop, subEnd);
    appendChunks(subEnd, footStart);
    appendChunks(footStart, ICM_LCD_HEIGHT);

    constexpr size_t kBufBytes =
        static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(kDmaBounceRows) * sizeof(lgfx::swap565_t);
    for (int i = 0; i < 2; ++i) {
        if (!dmaBuf_[i]) {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
            // On ESP32-P4, BoardHalLgfxPanel copies strip pixels into PSRAM _fb and pushes
            // via hal_ws_p4_35.cpp's dedicated s_dmaChunk, so keeping strip buffers in PSRAM
            // preserves >30 KB of contiguous internal DMA heap for SD_MMC & esp_hosted.
            dmaBuf_[i] = static_cast<lgfx::swap565_t*>(
                heap_caps_malloc(kBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!dmaBuf_[i]) {
                dmaBuf_[i] = static_cast<lgfx::swap565_t*>(
                    heap_caps_malloc(kBufBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
            }
#else
            dmaBuf_[i] = static_cast<lgfx::swap565_t*>(
                heap_caps_malloc(kBufBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
            if (!dmaBuf_[i]) {
                dmaBuf_[i] = static_cast<lgfx::swap565_t*>(
                    heap_caps_malloc(kBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            }
#endif
        }
        if (dmaBuf_[i]) {
            stripSprite_[i].setPsram(false);
            stripSprite_[i].setColorDepth(lgfx::rgb565_2Byte);
            stripSprite_[i].setBuffer(dmaBuf_[i], ICM_LCD_WIDTH, kDmaBounceRows);
            stripSprite_[i].setTextSize(1.0f, 1.0f);
        }
    }
    spriteReady_ = (dmaBuf_[0] != nullptr) && (stripCount_ > 0U);
    touchFound_  = boardHalTouchReady();

    int16_t warmX = 0;
    int16_t warmY = 0;
    (void)boardHalReadTouch(warmX, warmY);

    lastBl_            = 0U;
    curBl_             = 0U;
    targetBl_          = 0U;
    panelSleeping_     = false;
    wakeFramePending_  = false;
    turnOnAfterRender_ = false;
    snapCaptured_      = false;
    pageTransPending_  = false;
    rampActive_        = false;
    revealTarget_      = 200U;
    revealStyle_       = icmLoadTransitionStyleNvs();
    revealAccent_      = icmLoadTransitionAccentNvs();
    revealPending_     = true;
    initialized_       = true;
    setAutoRevealOnFirstFrame(autoReveal_);
    return spriteReady_;
}

uint8_t DisplayHw::getTouchPoints(int16_t& x, int16_t& y) {
    int16_t xs[5]{};
    int16_t ys[5]{};
    const uint8_t pts = boardHalReadTouchPoints(xs, ys, 5U);
    if (pts == 0U) return 0U;
    x = xs[0];
    y = ys[0];
    return pts;
}

bool DisplayHw::getTouch(int16_t& x, int16_t& y) {
    return getTouchPoints(x, y) > 0U;
}

uint32_t DisplayHw::dirtyMaskForYRange(int16_t yTop, int16_t yBot) const {
    if (yTop < 0) yTop = 0;
    if (yBot > ICM_LCD_HEIGHT) yBot = ICM_LCD_HEIGHT;
    if (yBot <= yTop) return 0U;

    uint32_t mask = 0U;
    for (uint8_t i = 0U; i < stripCount_; ++i) {
        const int16_t sy0 = strips_[i].y;
        const int16_t sy1 = static_cast<int16_t>(sy0 + strips_[i].h);
        if (sy1 > yTop && sy0 < yBot) {
            mask |= (1UL << i);
        }
    }
    return mask;
}

void DisplayHw::ensureTopCropBlack(uint32_t* outMutexUs) {
    if (outMutexUs) *outMutexUs = 0U;
}

void DisplayHw::fillBlackScreen(uint32_t* outMutexUs) {
    if (panelSleeping_) {
        if (outMutexUs) *outMutexUs = 0U;
        return;
    }
    Spi2Guard guard(false, outMutexUs);
    tft_.startWrite();
    tft_.fillScreen(0x000000);
    tft_.endWrite();
}

bool DisplayHw::renderDirtyStrips(uint32_t dirtyMask, StripDrawCallback drawCb, void* ctx, FrameRenderTimings& outTimings) {
    outTimings = FrameRenderTimings{};
    if (panelSleeping_) return false;
    dirtyMask &= allStripsMask();
    if (!spriteReady_ || dirtyMask == 0U || !drawCb) return false;

    uint8_t dirtyList[kMaxViewportStrips]{};
    uint8_t nDirty = 0U;
    for (uint8_t i = 0U; i < stripCount_; ++i) {
        if ((dirtyMask & (1UL << i)) != 0U) {
            dirtyList[nDirty++] = i;
        }
    }
    if (nDirty == 0U) return false;

    constexpr uint8_t kMaxSubPerStrip =
        static_cast<uint8_t>((kMaxStripRows + kDmaBounceRows - 1) / kDmaBounceRows);
    constexpr uint8_t kMaxBounceChunks =
        static_cast<uint8_t>(kMaxViewportStrips * kMaxSubPerStrip);
    StripRegion bounceList[kMaxBounceChunks]{};
    uint8_t nBounce = 0U;

    const int16_t kTopBarEnd = static_cast<int16_t>(TOP_CROP_PIXELS + kTopSubHeaderH); // TOP_BAR_H (43 px)
    uint8_t idx = 0U;
    while (idx < nDirty) {
        int16_t yStart = strips_[dirtyList[idx]].y;
        int16_t yEnd   = static_cast<int16_t>(yStart + strips_[dirtyList[idx]].h);
        while ((idx + 1U) < nDirty && strips_[dirtyList[idx + 1U]].y == yEnd) {
            // NEVER merge dirty strips across TOP_BAR_H or pageTransY0_/Y1_ so bounce chunks never straddle the top bar!
            if (yEnd == kTopBarEnd ||
                (pageTransPending_ && (yEnd == pageTransY0_ || yEnd == pageTransY1_))) {
                break;
            }
            idx++;
            yEnd = static_cast<int16_t>(strips_[dirtyList[idx]].y + strips_[dirtyList[idx]].h);
        }
        idx++;

        int16_t y = yStart;
        while (y < yEnd && nBounce < kMaxBounceChunks) {
            int16_t maxH = kDmaBounceRows;
            if (y < kTopBarEnd && (y + maxH) > kTopBarEnd) {
                maxH = static_cast<int16_t>(kTopBarEnd - y);
            }
            if (pageTransPending_) {
                if (y < pageTransY0_ && (y + maxH) > pageTransY0_) maxH = static_cast<int16_t>(pageTransY0_ - y);
                if (y < pageTransY1_ && (y + maxH) > pageTransY1_) maxH = static_cast<int16_t>(pageTransY1_ - y);
            }
            const int16_t h = static_cast<int16_t>(min<int>(maxH, yEnd - y));
            bounceList[nBounce].y = y;
            bounceList[nBounce].h = h;
            nBounce++;
            y = static_cast<int16_t>(y + h);
        }
    }
    if (nBounce == 0U) return false;

    const bool wantWakeSpatial = (wakeFramePending_ && !wakeInstant_);
    if ((revealPending_ || wantWakeSpatial || turnOnAfterRender_) && wantSpatialTurnOn() && ensureTransSnap()) {
        for (uint8_t k = 0U; k < nBounce; ++k) {
            const StripRegion& sk = bounceList[k];
            stripSprite_[0].setClipRect(0, 0, ICM_LCD_WIDTH, sk.h);
            const int64_t td0 = esp_timer_get_time();
            drawCb(stripSprite_[0], sk.y, sk.h, ctx);
            outTimings.drawUs += static_cast<uint32_t>(esp_timer_get_time() - td0);
            if (sk.y >= 0 && (sk.y + sk.h) <= ICM_LCD_HEIGHT) {
                memcpy(&transSnap_[static_cast<size_t>(sk.y) * ICM_LCD_WIDTH],
                       dmaBuf_[0],
                       static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(sk.h) * sizeof(lgfx::swap565_t));
            }
        }
        snapCaptured_         = true;
        outTimings.stripsSent = nDirty;
        if (revealPending_ && autoReveal_) {
            revealAfterFirstFrame(revealTarget_, 220U, true);
        }
        return true;
    }

    if (pageTransPending_ && !revealPending_ && !wakeFramePending_ && ensureTransSnap()) {
        for (uint8_t k = 0U; k < nBounce; ++k) {
            const StripRegion& sk = bounceList[k];
            stripSprite_[0].setClipRect(0, 0, ICM_LCD_WIDTH, sk.h);
            const int64_t td0 = esp_timer_get_time();
            drawCb(stripSprite_[0], sk.y, sk.h, ctx);
            outTimings.drawUs += static_cast<uint32_t>(esp_timer_get_time() - td0);

            const int16_t sy0 = sk.y;
            const int16_t sy1 = static_cast<int16_t>(sk.y + sk.h);
            if (sy0 >= 0 && sy1 <= ICM_LCD_HEIGHT) {
                memcpy(&transSnap_[static_cast<size_t>(sy0) * ICM_LCD_WIDTH],
                       dmaBuf_[0],
                       static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(sk.h) * sizeof(lgfx::swap565_t));
            }
            if (sy1 <= pageTransY0_ || sy0 >= pageTransY1_) {
                uint32_t mw = 0U;
                Spi2Guard guard(false, &mw);
                outTimings.mutexUs += mw;
                tft_.startWrite();
                tft_.pushImageDMA(0, sk.y, ICM_LCD_WIDTH, sk.h, dmaBuf_[0]);
                tft_.waitDMA();
                tft_.endWrite();
            }
        }
        outTimings.stripsSent = nDirty;
        runPageTransitionNow();
        return true;
    }
    pageTransPending_ = false;

    const StripRegion& s0 = bounceList[0];
    stripSprite_[0].setClipRect(0, 0, ICM_LCD_WIDTH, s0.h);
    const int64_t tDraw0 = esp_timer_get_time();
    drawCb(stripSprite_[0], s0.y, s0.h, ctx);
    outTimings.drawUs += static_cast<uint32_t>(esp_timer_get_time() - tDraw0);

    uint32_t mutexWaitUs = 0U;
    {
        Spi2Guard guard(false, &mutexWaitUs);
        outTimings.mutexUs = mutexWaitUs;
        tft_.startWrite();
        tft_.pushImageDMA(0, s0.y, ICM_LCD_WIDTH, s0.h, dmaBuf_[0]);

        const bool dualBuf = (dmaBuf_[1] != nullptr);
        for (uint8_t k = 1U; k < nBounce; ++k) {
            const uint8_t bufIdx = dualBuf ? static_cast<uint8_t>(k & 1U) : 0U;
            const StripRegion& sk = bounceList[k];
            stripSprite_[bufIdx].setClipRect(0, 0, ICM_LCD_WIDTH, sk.h);

            const int64_t td0 = esp_timer_get_time();
            drawCb(stripSprite_[bufIdx], sk.y, sk.h, ctx);
            outTimings.drawUs += static_cast<uint32_t>(esp_timer_get_time() - td0);

            tft_.pushImageDMA(0, sk.y, ICM_LCD_WIDTH, sk.h, dmaBuf_[bufIdx]);
        }
        tft_.waitDMA();
        tft_.endWrite();
    }

    outTimings.stripsSent = nDirty;
    if (revealPending_ && autoReveal_) {
        revealAfterFirstFrame(revealTarget_, 220U, true);
    }
    return true;
}

void DisplayHw::pushSwappedRows(const lgfx::swap565_t* srcBuf, int16_t yStart, int16_t totalRows) {
    if (panelSleeping_ || !spriteReady_ || !srcBuf || totalRows <= 0) return;
    if (yStart < 0) yStart = 0;
    if (yStart >= ICM_LCD_HEIGHT) return;
    if (yStart + totalRows > ICM_LCD_HEIGHT) {
        totalRows = static_cast<int16_t>(ICM_LCD_HEIGHT - yStart);
    }

    const bool wantWakeSpatial = (wakeFramePending_ && !wakeInstant_);
    if ((revealPending_ || wantWakeSpatial || turnOnAfterRender_) && wantSpatialTurnOn() && ensureTransSnap()) {
        memcpy(&transSnap_[static_cast<size_t>(yStart) * ICM_LCD_WIDTH],
               srcBuf,
               static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(totalRows) * sizeof(lgfx::swap565_t));
        snapCaptured_ = true;
        if (revealPending_ && autoReveal_) {
            revealAfterFirstFrame(revealTarget_, 220U, true);
        }
        return;
    }

    {
        Spi2Guard guard(false);
        tft_.startWrite();
        tft_.pushImageDMA(0, yStart, ICM_LCD_WIDTH, totalRows, srcBuf);
        tft_.waitDMA();
        tft_.endWrite();
    }
    if (revealPending_ && autoReveal_) {
        revealAfterFirstFrame(revealTarget_, 220U, true);
    }
}

namespace {
portMUX_TYPE s_revealMux = portMUX_INITIALIZER_UNLOCKED;

uint32_t blendRgb(uint32_t a, uint32_t b, uint8_t t255) {
    const uint32_t ar = (a >> 16) & 0xFFU, ag = (a >> 8) & 0xFFU, ab = a & 0xFFU;
    const uint32_t br = (b >> 16) & 0xFFU, bg = (b >> 8) & 0xFFU, bb = b & 0xFFU;
    const uint32_t r  = (ar * (255U - t255) + br * t255) / 255U;
    const uint32_t g  = (ag * (255U - t255) + bg * t255) / 255U;
    const uint32_t bl = (ab * (255U - t255) + bb * t255) / 255U;
    return (r << 16) | (g << 8) | bl;
}

float easeInQuad(float t)    { return t * t; }
float easeOutQuad(float t)   { return 1.0f - (1.0f - t) * (1.0f - t); }
float easeInOutQuad(float t) { return (t < 0.5f) ? (2.0f * t * t) : (1.0f - powf(-2.0f * t + 2.0f, 2.0f) * 0.5f); }
} // namespace

void DisplayHw::applyLevel(uint8_t level) {
    curBl_  = level;
    lastBl_ = level;
    tft_.setBrightness(level);
}

uint8_t DisplayHw::liveBacklightLevel() const {
    return panelSleeping_ ? 0U : curBl_;
}

void DisplayHw::setBacklight(uint8_t level) {
    if (revealPending_ || wakeFramePending_) {
        if (level != 0U) revealTarget_ = level;
        targetBl_ = level;
        return;
    }
    rampActive_ = false;
    targetBl_   = level;
    curBl_      = level;
    if (level == lastBl_) return;
    lastBl_ = level;
    tft_.setBrightness(level);
}

void DisplayHw::setBacklightTarget(uint8_t level) {
    if (revealPending_) {
        if (level != 0U) revealTarget_ = level;
        return;
    }
    targetBl_ = level;
    if (rampActive_) rampTo_ = level;
}

void DisplayHw::startGammaRamp(uint8_t from, uint8_t to, uint16_t durMs) {
    rampFrom_    = from;
    rampTo_      = to;
    rampDurMs_   = (durMs == 0U) ? 1U : durMs;
    rampStartMs_ = millis();
    targetBl_    = to;
    rampActive_  = true;
    applyLevel(from);
}

void DisplayHw::gammaRampBlocking(uint8_t from, uint8_t to, uint16_t durMs) {
    rampActive_ = false;
    const uint32_t t0  = millis();
    const uint32_t dur = (durMs == 0U) ? 1U : durMs;
    for (;;) {
        const uint32_t el = millis() - t0;
        const float p = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
        uint8_t lvl;
        if (to >= from) lvl = static_cast<uint8_t>(from + icmGammaRampUp(static_cast<uint8_t>(to - from), p));
        else            lvl = static_cast<uint8_t>(to + icmGammaRampDown(static_cast<uint8_t>(from - to), p));
        applyLevel(lvl);
        if (p >= 1.0f) break;
        vTaskDelay(pdMS_TO_TICKS(6));
    }
    applyLevel(to);
    targetBl_ = to;
}

void DisplayHw::tickBacklight() {
    if (revealPending_ || wakeFramePending_) return;
    if (rampActive_) {
        const uint32_t el = millis() - rampStartMs_;
        const float p = (el >= rampDurMs_) ? 1.0f : static_cast<float>(el) / static_cast<float>(rampDurMs_);
        uint8_t lvl;
        if (rampTo_ >= rampFrom_) lvl = static_cast<uint8_t>(rampFrom_ + icmGammaRampUp(static_cast<uint8_t>(rampTo_ - rampFrom_), p));
        else                      lvl = static_cast<uint8_t>(rampTo_ + icmGammaRampDown(static_cast<uint8_t>(rampFrom_ - rampTo_), p));
        if (lvl != lastBl_) applyLevel(lvl);
        curBl_ = lvl;
        if (p >= 1.0f) {
            rampActive_ = false;
            applyLevel(rampTo_);
        }
        return;
    }
    if (curBl_ == targetBl_) return;
    const uint8_t step = (targetBl_ == 0U) ? 32U : static_cast<uint8_t>(ICM_BL_RAMP_STEP);
    if (curBl_ < targetBl_) {
        const uint16_t next = static_cast<uint16_t>(curBl_) + step;
        curBl_ = (next >= targetBl_) ? targetBl_ : static_cast<uint8_t>(next);
    } else {
        curBl_ = (curBl_ > static_cast<uint8_t>(targetBl_ + step))
                     ? static_cast<uint8_t>(curBl_ - step)
                     : targetBl_;
    }
    if (curBl_ != lastBl_) {
        lastBl_ = curBl_;
        tft_.setBrightness(curBl_);
    }
}

bool DisplayHw::claimReveal() {
    bool claimed = false;
    portENTER_CRITICAL(&s_revealMux);
    if (revealPending_) {
        revealPending_ = false;
        claimed        = true;
    }
    portEXIT_CRITICAL(&s_revealMux);
    if (claimed && revealTimer_) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(revealTimer_));
    }
    return claimed;
}

void DisplayHw::setAutoRevealOnFirstFrame(bool enable) {
    autoReveal_ = enable;
    if (revealTimer_) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(revealTimer_));
    }
    if (!revealPending_ || !initialized_) return;
    // Always arm the 1200 ms backlight reveal failsafe (even when autoReveal_ == false and the UI
    // task drives revealAfterFirstFrame()), guaranteeing post-flash / USB / JTAG boots never stay dark.
    if (!revealTimer_) {
        esp_timer_create_args_t args{};
        args.callback = &DisplayHw::revealTimerCb;
        args.arg      = this;
        args.name     = "bl_reveal";
        esp_timer_handle_t h = nullptr;
        if (esp_timer_create(&args, &h) == ESP_OK) revealTimer_ = h;
    }
    if (revealTimer_) {
        esp_timer_start_once(static_cast<esp_timer_handle_t>(revealTimer_), 1200000ULL);
    }
}

void DisplayHw::revealTimerCb(void* arg) {
    DisplayHw* self = static_cast<DisplayHw*>(arg);
    if (self && self->revealPending_) {
        if (xTaskCreate(&DisplayHw::revealTaskFn, "bl_reveal", 4096, self, 3, nullptr) != pdPASS) {
            const uint8_t tgt = (self->revealTarget_ != 0U) ? self->revealTarget_ : 200U;
            self->cancelReveal();
            self->setBacklight(tgt);
        }
    }
}

bool DisplayHw::wantSpatialTurnOn() const {
    return (revealStyle_ == ICM_TRANS_CRT_BLINK) ||
           (revealStyle_ == ICM_TRANS_H_IRIS) ||
           (revealStyle_ == ICM_TRANS_SCANLINE);
}

bool DisplayHw::ensureTransSnap() {
    if (transSnap_) return true;
    constexpr size_t kSnapBytes =
        static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(ICM_LCD_HEIGHT) * sizeof(lgfx::swap565_t);
    transSnap_ = static_cast<lgfx::swap565_t*>(
        heap_caps_calloc(1U, kSnapBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return transSnap_ != nullptr;
}

void DisplayHw::freeTransSnap() {
    snapCaptured_ = false;
    if (transSnap_) {
        heap_caps_free(transSnap_);
        transSnap_ = nullptr;
    }
}

void DisplayHw::configureRevealVisual(uint8_t style, uint8_t targetBl, uint32_t accentRgb) {
    revealStyle_ = (style < ICM_TRANS_COUNT) ? style : static_cast<uint8_t>(ICM_TRANS_OFF);
    if (targetBl != 0U) revealTarget_ = targetBl;
    if (accentRgb != 0U) revealAccent_ = accentRgb & 0xFFFFFFUL;
}

void DisplayHw::armTurnOnAfterRender() {
    rampActive_        = false;
    pageTransPending_  = false;
    snapCaptured_      = false;
    turnOnAfterRender_ = true;
    portENTER_CRITICAL(&s_revealMux);
    revealPending_ = true;
    portEXIT_CRITICAL(&s_revealMux);
    applyLevel(0U);
}

void DisplayHw::armPageTransition(int8_t dir, int16_t yTop, int16_t yBot, uint8_t style, uint32_t accentRgb) {
    if (!initialized_ || panelSleeping_ || revealPending_ || wakeFramePending_) return;
    const int16_t kMinBodyTop = static_cast<int16_t>(TOP_CROP_PIXELS + kTopSubHeaderH); // TOP_BAR_H (43 px)
    if (yTop < kMinBodyTop) yTop = kMinBodyTop; // Strictly clip transitions to y >= TOP_BAR_H (zero top nav ghosting)
    if (yBot > ICM_LCD_HEIGHT) yBot = ICM_LCD_HEIGHT;
    if (yBot <= yTop + 16) return;
    pageTransDir_     = dir;
    pageTransY0_      = yTop;
    pageTransY1_      = yBot;
    pageTransStyle_   = (style < ICM_TRANS_COUNT) ? style : static_cast<uint8_t>(ICM_TRANS_OFF);
    pageTransAccent_  = (accentRgb != 0U) ? (accentRgb & 0xFFFFFFUL) : revealAccent_;
    pageTransPending_ = true;
}

void DisplayHw::revealTaskFn(void* arg) {
    DisplayHw* self = static_cast<DisplayHw*>(arg);
    if (self) self->revealAfterFirstFrame(self->revealTarget_, 220U, true);
    vTaskDelete(nullptr);
}

void DisplayHw::revealAfterFirstFrame(uint8_t target, uint16_t rampMs, bool blocking) {
    if (target != 0U) revealTarget_ = target;
    turnOnAfterRender_ = false;
    if (!claimReveal()) return;
    const uint8_t to = (revealTarget_ != 0U) ? revealTarget_ : 200U;
    if (wantSpatialTurnOn() && snapCaptured_ && transSnap_ != nullptr) {
        playTransitionOn(revealStyle_, icmTransitionLaunchMs(revealStyle_), to, revealAccent_);
        freeTransSnap();
        return;
    }
    freeTransSnap();
    const uint16_t dur = (revealStyle_ == ICM_TRANS_SMOOTH_FADE)
                             ? icmTransitionLaunchMs(ICM_TRANS_SMOOTH_FADE)
                             : ((rampMs < 220U) ? 220U : rampMs);
    if (blocking) gammaRampBlocking(0U, to, dur);
    else          startGammaRamp(0U, to, dur);
}

void DisplayHw::cancelReveal() {
    (void)claimReveal();
    turnOnAfterRender_ = false;
    pageTransPending_  = false;
    freeTransSnap();
    rampActive_ = false;
    applyLevel(0U);
    targetBl_ = 0U;
}

void DisplayHw::enterPanelSleep() {
    (void)claimReveal();
    turnOnAfterRender_ = false;
    pageTransPending_  = false;
    freeTransSnap();
    rampActive_       = false;
    wakeFramePending_ = false;
    wakeInstant_      = false;
    setBacklight(0U);
    if (panelSleeping_) return;
    {
        Spi2Guard guard(false);
        boardHalSetPanelSleep(true);
    }
    panelSleeping_ = true;
}

void DisplayHw::beginPanelWake(bool instant) {
    if (!panelSleeping_) {
        if (instant) {
            wakeInstant_      = true;
            wakeFramePending_ = false;
            freeTransSnap();
        }
        return;
    }
    rampActive_   = false;
    snapCaptured_ = false;
    wakeInstant_  = instant;
    revealStyle_  = icmLoadTransitionStyleNvs();
    revealAccent_ = icmLoadTransitionAccentNvs();
    applyLevel(0U);
    targetBl_ = 0U;
    {
        Spi2Guard guard(false);
        boardHalSetPanelSleep(false);
    }
    panelSleeping_ = false;
    fillBlackRaw();
    wakeFramePending_ = true;
}

void DisplayHw::finishPanelWake(uint8_t target, uint16_t rampMs) {
    if (!wakeFramePending_) {
        if (wakeInstant_) {
            wakeInstant_ = false;
            freeTransSnap();
            setBacklight(target);
        } else {
            setBacklightTarget(target);
        }
        return;
    }
    wakeFramePending_ = false;
    if (wakeInstant_) {
        wakeInstant_ = false;
        freeTransSnap();
        rampActive_ = false;
        applyLevel(target);
        targetBl_ = target;
        return;
    }
    if (wantSpatialTurnOn() && snapCaptured_ && transSnap_ != nullptr) {
        playTransitionOn(revealStyle_, icmTransitionLaunchMs(revealStyle_), target, revealAccent_);
        freeTransSnap();
        return;
    }
    freeTransSnap();
    const uint16_t dur = (revealStyle_ == ICM_TRANS_SMOOTH_FADE)
                             ? icmTransitionLaunchMs(ICM_TRANS_SMOOTH_FADE)
                             : ((rampMs < 250U) ? 250U : rampMs);
    startGammaRamp(0U, target, dur);
}

void DisplayHw::exitPanelSleep(uint8_t restoreBl) {
    if (!panelSleeping_ && !wakeFramePending_) {
        setBacklightTarget(restoreBl);
        return;
    }
    beginPanelWake();
    finishPanelWake(restoreBl, 250U);
}

void DisplayHw::fillBlackRaw() {
    if (!initialized_ || panelSleeping_) return;
    Spi2Guard guard(false);
    tft_.startWrite();
    tft_.fillScreen(0x000000U);
    tft_.endWrite();
}

bool DisplayHw::playTransition(uint8_t style, uint16_t durMs, uint32_t accentRgb, bool allowTouchCancel) {
    if (!initialized_ || panelSleeping_) return true;
    if (style >= ICM_TRANS_COUNT) style = ICM_TRANS_OFF;
    rampActive_ = false;
    const uint8_t start = revealPending_ ? 0U : liveBacklightLevel();
    (void)claimReveal();

    if (allowTouchCancel) {
        clearTouchShutoffCancelRequest();
        setTouchShutoffTransitionActive(true);
    }

    constexpr int16_t W    = ICM_LCD_WIDTH;
    constexpr int16_t H    = ICM_LCD_HEIGHT;
    constexpr int16_t top  = TOP_CROP_PIXELS;
    constexpr int16_t visH = H - top;
    constexpr int16_t cy   = top + visH / 2;
    constexpr int16_t cx   = W / 2;
    const uint32_t phosphor = blendRgb(0xFFFFFFUL, accentRgb, 70U);
    const uint32_t edge     = accentRgb;

    int16_t prevHalfH = visH / 2;
    int16_t prevHalfW = W / 2;
    int16_t prevWipeY = top;
    bool    lineDrawn = false;
    bool    dotDrawn  = false;

    const uint32_t dur = (durMs < 60U) ? 60U : durMs;
    const uint32_t t0  = millis();
    for (;;) {
        if (allowTouchCancel && isTouchShutoffCancelRequested()) {
            setTouchShutoffTransitionActive(false);
            clearTouchShutoffCancelRequest();
            armTouchWakeSwallow();
            rampActive_ = false;
            const uint8_t snapBl = (start != 0U) ? start : ((revealTarget_ != 0U) ? revealTarget_ : 200U);
            applyLevel(snapBl);
            targetBl_ = snapBl;
            return false;
        }

        const uint32_t el = millis() - t0;
        const float p     = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
        uint8_t lvl       = start;
        {
            Spi2Guard guard(false);
            tft_.startWrite();
            switch (style) {
                case ICM_TRANS_CRT_BLINK:
                    if (p < 0.55f) {
                        const float q = easeInQuad(p / 0.55f);
                        int16_t halfH = static_cast<int16_t>(lroundf(static_cast<float>(visH / 2) * (1.0f - q)));
                        if (halfH < 1) halfH = 1;
                        if (halfH < prevHalfH) {
                            tft_.fillRect(0, cy - prevHalfH, W, prevHalfH - halfH, 0x000000U);
                            tft_.fillRect(0, cy + halfH, W, prevHalfH - halfH, 0x000000U);
                            prevHalfH = halfH;
                        }
                    } else if (p < 0.85f) {
                        if (!lineDrawn) {
                            tft_.fillRect(0, cy - prevHalfH, W, prevHalfH * 2 + 1, 0x000000U);
                            tft_.fillRect(0, cy - 1, W, 2, phosphor);
                            lineDrawn = true;
                            prevHalfW = W / 2;
                        }
                        const float q = easeOutQuad((p - 0.55f) / 0.30f);
                        int16_t halfW = static_cast<int16_t>(lroundf(static_cast<float>(W / 2) * (1.0f - q)));
                        if (halfW < 2) halfW = 2;
                        if (halfW < prevHalfW) {
                            tft_.fillRect(cx - prevHalfW, cy - 1, prevHalfW - halfW, 2, 0x000000U);
                            tft_.fillRect(cx + halfW, cy - 1, prevHalfW - halfW, 2, 0x000000U);
                            prevHalfW = halfW;
                        }
                        if (halfW <= 2 && !dotDrawn) {
                            tft_.fillRect(cx - 2, cy - 2, 4, 4, phosphor);
                            dotDrawn = true;
                        }
                    } else {
                        if (!lineDrawn) tft_.fillRect(0, top, W, visH, 0x000000U);
                        if (!dotDrawn) {
                            tft_.fillRect(0, cy - 1, W, 2, 0x000000U);
                            tft_.fillRect(cx - 2, cy - 2, 4, 4, phosphor);
                            lineDrawn = true;
                            dotDrawn  = true;
                        }
                        lvl = icmGammaRampDown(start, (p - 0.85f) / 0.15f);
                    }
                    break;

                case ICM_TRANS_H_IRIS: {
                    const float q = easeInOutQuad(p);
                    int16_t halfW = static_cast<int16_t>(lroundf(static_cast<float>(W / 2) * (1.0f - q)));
                    if (halfW < 0) halfW = 0;
                    if (halfW < prevHalfW) {
                        tft_.fillRect(cx - prevHalfW, top, prevHalfW - halfW, visH, 0x000000U);
                        tft_.fillRect(cx + halfW, top, prevHalfW - halfW, visH, 0x000000U);
                        prevHalfW = halfW;
                    }
                    if (halfW > 3) {
                        tft_.fillRect(cx - halfW, top, 2, visH, edge);
                        tft_.fillRect(cx + halfW - 2, top, 2, visH, edge);
                    }
                    lvl = static_cast<uint8_t>(lroundf(static_cast<float>(start) * powf(1.0f - p * p * p, 2.2f)));
                    break;
                }

                case ICM_TRANS_SCANLINE: {
                    const float q = easeInOutQuad(p);
                    int16_t y = static_cast<int16_t>(top + lroundf(static_cast<float>(visH) * q));
                    if (y > H) y = H;
                    if (y > prevWipeY) {
                        tft_.fillRect(0, prevWipeY, W, y - prevWipeY, 0x000000U);
                        prevWipeY = y;
                    }
                    if (y + 2 <= H) tft_.fillRect(0, y, W, 2, phosphor);
                    lvl = static_cast<uint8_t>(lroundf(static_cast<float>(start) * powf(1.0f - p * p * p, 2.2f)));
                    break;
                }

                case ICM_TRANS_SMOOTH_FADE:
                case ICM_TRANS_OFF:
                default:
                    lvl = icmGammaRampDown(start, p);
                    break;
            }
            tft_.endWrite();
        }
        if (lvl != lastBl_) applyLevel(lvl);
        if (p >= 1.0f) break;
        vTaskDelay(pdMS_TO_TICKS(8));
        if (allowTouchCancel && isTouchShutoffCancelRequested()) {
            setTouchShutoffTransitionActive(false);
            clearTouchShutoffCancelRequest();
            armTouchWakeSwallow();
            rampActive_ = false;
            const uint8_t snapBl = (start != 0U) ? start : ((revealTarget_ != 0U) ? revealTarget_ : 200U);
            applyLevel(snapBl);
            targetBl_ = snapBl;
            return false;
        }
    }

    if (allowTouchCancel) {
        setTouchShutoffTransitionActive(false);
        if (isTouchShutoffCancelRequested()) {
            clearTouchShutoffCancelRequest();
            armTouchWakeSwallow();
            rampActive_ = false;
            const uint8_t snapBl = (start != 0U) ? start : ((revealTarget_ != 0U) ? revealTarget_ : 200U);
            applyLevel(snapBl);
            targetBl_ = snapBl;
            return false;
        }
    }
    fillBlackRaw();
    applyLevel(0U);
    targetBl_ = 0U;
    return true;
}

void DisplayHw::pushSnapRowsLocked(int16_t y0, int16_t h) {
    if (!transSnap_ || !spriteReady_ || !dmaBuf_[0] || h <= 0) return;
    if (y0 < 0) { h = static_cast<int16_t>(h + y0); y0 = 0; }
    if (y0 + h > ICM_LCD_HEIGHT) h = static_cast<int16_t>(ICM_LCD_HEIGHT - y0);
    if (h <= 0) return;
    // Stream via internal-SRAM dmaBuf_[0] in kDmaBounceRows chunks so PSRAM transSnap_ never
    // DMA-ghosts stale cache lines across SPI2 GRAM rows.
    int16_t ry = 0;
    while (ry < h) {
        const int16_t chunkH = static_cast<int16_t>(min<int>(kDmaBounceRows, h - ry));
        memcpy(dmaBuf_[0],
               &transSnap_[static_cast<size_t>(y0 + ry) * ICM_LCD_WIDTH],
               static_cast<size_t>(ICM_LCD_WIDTH) * static_cast<size_t>(chunkH) * sizeof(lgfx::swap565_t));
        tft_.pushImageDMA(0, y0 + ry, ICM_LCD_WIDTH, chunkH, dmaBuf_[0]);
        tft_.waitDMA();
        ry = static_cast<int16_t>(ry + chunkH);
    }
}

void DisplayHw::pushSnapColsLocked(int16_t x0, int16_t w, int16_t y0, int16_t h) {
    if (!transSnap_ || !spriteReady_ || w <= 0 || h <= 0) return;
    if (x0 < 0) { w = static_cast<int16_t>(w + x0); x0 = 0; }
    if (x0 + w > ICM_LCD_WIDTH) w = static_cast<int16_t>(ICM_LCD_WIDTH - x0);
    if (y0 < 0) { h = static_cast<int16_t>(h + y0); y0 = 0; }
    if (y0 + h > ICM_LCD_HEIGHT) h = static_cast<int16_t>(ICM_LCD_HEIGHT - y0);
    if (w <= 0 || h <= 0) return;

    const int maxRows = max<int>(1, (static_cast<int>(ICM_LCD_WIDTH) * static_cast<int>(kDmaBounceRows)) / static_cast<int>(w));
    int16_t ry = 0;
    while (ry < h) {
        const int16_t chunkH = static_cast<int16_t>(min<int>(maxRows, h - ry));
        for (int16_t r = 0; r < chunkH; ++r) {
            memcpy(&dmaBuf_[0][static_cast<size_t>(r) * static_cast<size_t>(w)],
                   &transSnap_[static_cast<size_t>(y0 + ry + r) * ICM_LCD_WIDTH + static_cast<size_t>(x0)],
                   static_cast<size_t>(w) * sizeof(lgfx::swap565_t));
        }
        tft_.pushImageDMA(x0, y0 + ry, w, chunkH, dmaBuf_[0]);
        tft_.waitDMA();
        ry = static_cast<int16_t>(ry + chunkH);
    }
}

void DisplayHw::playTransitionOn(uint8_t style, uint16_t durMs, uint8_t targetBl, uint32_t accentRgb) {
    if (!initialized_ || panelSleeping_ || !transSnap_ || !spriteReady_) return;
    if (style >= ICM_TRANS_COUNT) style = ICM_TRANS_OFF;
    rampActive_ = false;
    const uint8_t to = (targetBl != 0U) ? targetBl : 200U;

    constexpr int16_t W    = ICM_LCD_WIDTH;
    constexpr int16_t H    = ICM_LCD_HEIGHT;
    constexpr int16_t top  = TOP_CROP_PIXELS;
    constexpr int16_t visH = H - top;
    constexpr int16_t cy   = top + visH / 2;
    constexpr int16_t cx   = W / 2;
    const uint32_t phosphor = blendRgb(0xFFFFFFUL, accentRgb, 120U);
    const uint32_t edge     = (accentRgb != 0U) ? accentRgb : 0x30FF60UL;

    if (style == ICM_TRANS_OFF || style == ICM_TRANS_SMOOTH_FADE) {
        {
            Spi2Guard guard(false);
            tft_.startWrite();
            pushSnapRowsLocked(0, H);
            tft_.endWrite();
        }
        gammaRampBlocking(0U, to, (style == ICM_TRANS_SMOOTH_FADE) ? 420U : 220U);
        return;
    }

    fillBlackRaw();
    int16_t prevHalfW = 0;
    int16_t prevHalfH = 0;
    int16_t prevWipeY = top;
    bool    beamReady = false;

    const uint32_t dur = (durMs < 120U) ? 120U : durMs;
    const uint32_t t0  = millis();
    for (;;) {
        const uint32_t el = millis() - t0;
        const float p     = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
        const float blQ   = min<float>(1.0f, p * 1.45f);
        const uint8_t lvl = static_cast<uint8_t>(lroundf(static_cast<float>(to) * powf(blQ, 1.8f)));

        {
            Spi2Guard guard(false);
            tft_.startWrite();
            switch (style) {
                case ICM_TRANS_CRT_BLINK:
                    if (p < 0.24f) {
                        const float q = easeOutQuad(p / 0.24f);
                        int16_t halfW = static_cast<int16_t>(2 + lroundf(static_cast<float>(W / 2 - 2) * q));
                        if (halfW > W / 2) halfW = W / 2;
                        if (halfW > prevHalfW) {
                            tft_.fillRect(cx - halfW, cy - 1, (halfW - prevHalfW), 2, phosphor);
                            tft_.fillRect(cx + prevHalfW, cy - 1, (halfW - prevHalfW), 2, phosphor);
                            prevHalfW = halfW;
                        }
                    } else {
                        if (!beamReady) {
                            beamReady = true;
                            prevHalfH = 0;
                        }
                        const float q = easeOutQuad((p - 0.24f) / 0.76f);
                        int16_t halfH = static_cast<int16_t>(lroundf(static_cast<float>((visH + 1) / 2) * q));
                        if (halfH < 1) halfH = 1;
                        if (halfH > prevHalfH) {
                            const int16_t yTopNew = max<int16_t>(top, static_cast<int16_t>(cy - halfH));
                            const int16_t yTopOld = max<int16_t>(top, static_cast<int16_t>(cy - prevHalfH));
                            if (yTopOld > yTopNew) {
                                pushSnapRowsLocked(yTopNew, static_cast<int16_t>(yTopOld - yTopNew));
                            }
                            const int16_t yBotOld = min<int16_t>(H, static_cast<int16_t>(cy + prevHalfH));
                            const int16_t yBotNew = min<int16_t>(H, static_cast<int16_t>(cy + halfH));
                            if (yBotNew > yBotOld) {
                                pushSnapRowsLocked(yBotOld, static_cast<int16_t>(yBotNew - yBotOld));
                            }
                            if (yTopNew > top + 1) tft_.fillRect(0, yTopNew - 1, W, 1, edge);
                            if (yBotNew < H - 1)   tft_.fillRect(0, yBotNew, W, 1, edge);
                            prevHalfH = halfH;
                        }
                    }
                    break;

                case ICM_TRANS_H_IRIS: {
                    const float q = easeOutQuad(p);
                    int16_t halfW = static_cast<int16_t>(lroundf(static_cast<float>(W / 2) * q));
                    if (halfW > W / 2) halfW = W / 2;
                    if (halfW > prevHalfW) {
                        const int16_t xLeftNew = max<int16_t>(0, static_cast<int16_t>(cx - halfW));
                        const int16_t xLeftOld = max<int16_t>(0, static_cast<int16_t>(cx - prevHalfW));
                        if (xLeftOld > xLeftNew) {
                            pushSnapColsLocked(xLeftNew, static_cast<int16_t>(xLeftOld - xLeftNew), top, visH);
                        }
                        const int16_t xRightOld = min<int16_t>(W, static_cast<int16_t>(cx + prevHalfW));
                        const int16_t xRightNew = min<int16_t>(W, static_cast<int16_t>(cx + halfW));
                        if (xRightNew > xRightOld) {
                            pushSnapColsLocked(xRightOld, static_cast<int16_t>(xRightNew - xRightOld), top, visH);
                        }
                        if (xLeftNew > 2)      tft_.fillRect(xLeftNew - 2, top, 2, visH, edge);
                        if (xRightNew < W - 2) tft_.fillRect(xRightNew, top, 2, visH, edge);
                        prevHalfW = halfW;
                    }
                    break;
                }

                case ICM_TRANS_SCANLINE:
                default: {
                    const float q = easeInOutQuad(p);
                    int16_t y = static_cast<int16_t>(top + lroundf(static_cast<float>(visH) * q));
                    if (y > H) y = H;
                    if (y > prevWipeY) {
                        pushSnapRowsLocked(prevWipeY, static_cast<int16_t>(y - prevWipeY));
                        prevWipeY = y;
                    }
                    if (y + 2 <= H) tft_.fillRect(0, y, W, 2, phosphor);
                    break;
                }
            }
            tft_.endWrite();
        }
        if (lvl != lastBl_) applyLevel(lvl);
        if (p >= 1.0f) break;
        vTaskDelay(pdMS_TO_TICKS(8));
    }

    {
        Spi2Guard guard(false);
        tft_.startWrite();
        pushSnapRowsLocked(0, H);
        tft_.endWrite();
    }
    applyLevel(to);
    targetBl_ = to;
}

void DisplayHw::runPageTransitionNow() {
    pageTransPending_ = false;
    if (!initialized_ || panelSleeping_ || !transSnap_ || !spriteReady_) {
        freeTransSnap();
        return;
    }
    // Strictly push ONLY LCD GRAM rows y = TOP_BAR_H .. SCREEN_H - 1 (height = SCREEN_H - TOP_BAR_H,
    // buffer offset transSnap_ + TOP_BAR_H * SCREEN_W); top bar y = 0 .. TOP_BAR_H - 1 stays stationary!
    const int16_t kMinBodyTop = static_cast<int16_t>(TOP_CROP_PIXELS + kTopSubHeaderH); // TOP_BAR_H (43 px)
    const int16_t y0 = max<int16_t>(pageTransY0_, kMinBodyTop);
    const int16_t y1 = min<int16_t>(pageTransY1_, static_cast<int16_t>(ICM_LCD_HEIGHT));
    const int16_t h  = static_cast<int16_t>(y1 - y0);
    if (h <= 0) {
        freeTransSnap();
        return;
    }

    constexpr int16_t W = ICM_LCD_WIDTH;
    const int16_t cx    = W / 2;
    const int16_t cy    = static_cast<int16_t>((y0 + y1) / 2);
    const uint32_t edge = (pageTransAccent_ != 0U) ? pageTransAccent_ : 0x30FF60UL;
    const uint32_t dur  = 152U;
    const uint32_t t0   = millis();

    clearTouchShutoffCancelRequest();
    setTouchShutoffTransitionActive(true);
    bool cancelledByTouch = false;

    if (pageTransStyle_ == ICM_TRANS_CRT_BLINK) {
        int16_t prevHalfH = 0;
        for (;;) {
            if (isTouchShutoffCancelRequested()) { cancelledByTouch = true; break; }
            const uint32_t el = millis() - t0;
            const float p     = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
            const float q     = easeOutQuad(p);
            int16_t halfH     = static_cast<int16_t>(lroundf(static_cast<float>((h + 1) / 2) * q));
            if (halfH < 1) halfH = 1;
            if (halfH > prevHalfH) {
                const int16_t yTopNew = max<int16_t>(y0, static_cast<int16_t>(cy - halfH));
                const int16_t yTopOld = max<int16_t>(y0, static_cast<int16_t>(cy - prevHalfH));
                const int16_t yBotOld = min<int16_t>(y1, static_cast<int16_t>(cy + prevHalfH));
                const int16_t yBotNew = min<int16_t>(y1, static_cast<int16_t>(cy + halfH));
                Spi2Guard guard(false);
                tft_.startWrite();
                if (yTopOld > yTopNew) pushSnapRowsLocked(yTopNew, static_cast<int16_t>(yTopOld - yTopNew));
                if (yBotNew > yBotOld) pushSnapRowsLocked(yBotOld, static_cast<int16_t>(yBotNew - yBotOld));
                if (yTopNew > y0 + 1)  tft_.fillRect(0, yTopNew - 1, W, 1, edge);
                if (yBotNew < y1 - 1)  tft_.fillRect(0, yBotNew, W, 1, edge);
                tft_.endWrite();
                prevHalfH = halfH;
            }
            if (p >= 1.0f) break;
            vTaskDelay(pdMS_TO_TICKS(7));
        }
    } else if (pageTransStyle_ == ICM_TRANS_H_IRIS) {
        int16_t prevHalfW = 0;
        for (;;) {
            if (isTouchShutoffCancelRequested()) { cancelledByTouch = true; break; }
            const uint32_t el = millis() - t0;
            const float p     = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
            int16_t halfW     = static_cast<int16_t>(lroundf(static_cast<float>(W / 2) * easeOutQuad(p)));
            if (halfW > W / 2) halfW = W / 2;
            if (halfW > prevHalfW) {
                const int16_t xLeftNew  = max<int16_t>(0, static_cast<int16_t>(cx - halfW));
                const int16_t xLeftOld  = max<int16_t>(0, static_cast<int16_t>(cx - prevHalfW));
                const int16_t xRightOld = min<int16_t>(W, static_cast<int16_t>(cx + prevHalfW));
                const int16_t xRightNew = min<int16_t>(W, static_cast<int16_t>(cx + halfW));
                Spi2Guard guard(false);
                tft_.startWrite();
                if (xLeftOld > xLeftNew)   pushSnapColsLocked(xLeftNew, static_cast<int16_t>(xLeftOld - xLeftNew), y0, h);
                if (xRightNew > xRightOld) pushSnapColsLocked(xRightOld, static_cast<int16_t>(xRightNew - xRightOld), y0, h);
                if (xLeftNew > 2)          tft_.fillRect(xLeftNew - 2, y0, 2, h, edge);
                if (xRightNew < W - 2)     tft_.fillRect(xRightNew, y0, 2, h, edge);
                tft_.endWrite();
                prevHalfW = halfW;
            }
            if (p >= 1.0f) break;
            vTaskDelay(pdMS_TO_TICKS(7));
        }
    } else if (pageTransStyle_ == ICM_TRANS_SCANLINE) {
        int16_t prevY = y0;
        for (;;) {
            if (isTouchShutoffCancelRequested()) { cancelledByTouch = true; break; }
            const uint32_t el  = millis() - t0;
            const float p      = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
            const int16_t curY = static_cast<int16_t>(y0 + lroundf(static_cast<float>(h) * easeOutQuad(p)));
            {
                Spi2Guard guard(false);
                tft_.startWrite();
                if (curY > prevY) {
                    pushSnapRowsLocked(prevY, static_cast<int16_t>(curY - prevY));
                    prevY = curY;
                }
                if (curY + 2 <= y1) tft_.fillRect(0, curY, W, 2, edge);
                tft_.endWrite();
            }
            if (p >= 1.0f) break;
            vTaskDelay(pdMS_TO_TICKS(7));
        }
    } else {
        const bool rightToLeft = (pageTransDir_ <= 0);
        int16_t prevSpan = 0;
        for (;;) {
            if (isTouchShutoffCancelRequested()) { cancelledByTouch = true; break; }
            const uint32_t el = millis() - t0;
            const float p     = (el >= dur) ? 1.0f : static_cast<float>(el) / static_cast<float>(dur);
            int16_t span      = static_cast<int16_t>(lroundf(static_cast<float>(W) * easeInOutQuad(p)));
            if (span > W) span = W;
            if (span > prevSpan) {
                const int16_t bw = static_cast<int16_t>(span - prevSpan);
                const int16_t bx = rightToLeft ? static_cast<int16_t>(W - span) : prevSpan;
                Spi2Guard guard(false);
                tft_.startWrite();
                pushSnapColsLocked(bx, bw, y0, h);
                if (rightToLeft && bx >= 2)            tft_.fillRect(bx - 2, y0, 2, h, edge);
                else if (!rightToLeft && (bx + bw + 2) <= W) tft_.fillRect(bx + bw, y0, 2, h, edge);
                tft_.endWrite();
                prevSpan = span;
            }
            if (p >= 1.0f) break;
            vTaskDelay(pdMS_TO_TICKS(7));
        }
    }

    setTouchShutoffTransitionActive(false);
    if (cancelledByTouch) {
        clearTouchShutoffCancelRequest();
        armTouchWakeSwallow();
    }

    {
        Spi2Guard guard(false);
        tft_.startWrite();
        pushSnapRowsLocked(y0, h);
        tft_.endWrite();
    }
    freeTransSnap();
}

bool DisplayHw::comfortShutOff(uint8_t style, uint16_t fadeMs, uint32_t accentRgb, bool deferPanelSleep) {
    if (!initialized_) return true;
    if (panelSleeping_) {
        setBacklight(0U);
        return true;
    }
    if (revealPending_) {
        (void)claimReveal();
        freeTransSnap();
        fillBlackRaw();
        if (!deferPanelSleep) {
            enterPanelSleep();
        } else {
            applyLevel(0U);
            targetBl_ = 0U;
        }
        return true;
    }
    if (!playTransition(style, fadeMs, accentRgb, true)) {
        return false;
    }
    if (!deferPanelSleep) {
        enterPanelSleep();
    }
    return true;
}

void DisplayHw::blackoutForReboot(uint8_t style, uint32_t accentRgb) {
    pageTransPending_ = false;
    freeTransSnap();
    if (initialized_ && !panelSleeping_) {
        playTransition(style, icmTransitionLaunchMs(style), accentRgb);
        fillBlackRaw();
    }
    if (initialized_) applyLevel(0U);
    boardHalLatchBacklightLowForReboot();
}
