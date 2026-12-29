/*
 * GunkDiag(TM) - Thread-Safe 64-Entry On-Device Error & Event Log
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Captures error/warning toasts, 3.0s P | I | K1 | K2 bus timeouts, $7F NRC
 * rejections, unsupported-vehicle blocks, dongle disconnects, and SD/NVS errors.
 */
#pragma once
#ifndef GUNKDIAG_ERROR_LOG_H_
#define GUNKDIAG_ERROR_LOG_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

static constexpr size_t GD_EVENT_LOG_CAPACITY = 64U;

enum GdEventSeverity : uint8_t {
    GD_EVT_INFO  = 0,
    GD_EVT_WARN  = 1,
    GD_EVT_ERROR = 2
};

enum ToastNavTarget : uint8_t {
    TOAST_NAV_DISMISS_ONLY     = 0,
    TOAST_NAV_ERROR_LOG        = 1, // -> SCR_SYS_ERROR_LOG
    TOAST_NAV_DONGLE_SETTINGS  = 2, // -> SCR_SYS_DONGLE_SETTINGS
    TOAST_NAV_SETUP_EMU_ACCESS = 3  // -> SCR_SYS_SETUP_EMU_ACCESS
};

struct GdEventLogEntry {
    uint32_t        timestampMs;
    uint16_t        repeatCount;
    GdEventSeverity severity;
    char            sourceTag[12];
    char            summary[48];
    char            detail[64];
};

void        errorLogInit();
void        errorLogRecord(GdEventSeverity severity,
                           const char* sourceTag,
                           const char* summary,
                           const char* detail = nullptr);

void        errorLogRecordNrc7F(uint8_t bus, uint16_t reqCanId, uint8_t sid, uint8_t nrc);
void        errorLogRecordBusTimeout(uint8_t busBitMask);
const char* errorLogDecodeNrc7F(uint8_t nrc);

size_t      errorLogTotalCount();
size_t      errorLogUnreadAlertCount(); // Unread WARN + ERROR entries
size_t      errorLogActiveAlertCount(); // Total WARN + ERROR entries currently in ring
uint32_t    errorLogRevision();

void        errorLogMarkAllRead();
void        errorLogClear();
void        errorLogClearTransientBusErrors();

// Copies up to maxOut entries in newest-first order (index 0 = most recent event)
size_t      errorLogCopyNewestFirst(GdEventLogEntry* outEntries, size_t maxOut);

// Exports the full ring buffer to /LOGS/gunkdiag_events.txt on MicroSD when mounted
bool        errorLogExportToSd(char* outMsg, size_t outCap);

#endif // GUNKDIAG_ERROR_LOG_H_
