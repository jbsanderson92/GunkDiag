/*
 * GunkDiag(TM) - Thread-Safe 64-Entry On-Device Error & Event Log
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "error_log.h"
#include "board_hal.h"

#include <FS.h>
#include <SD_MMC.h>
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <string.h>

namespace {

portMUX_TYPE    s_evtMux      = portMUX_INITIALIZER_UNLOCKED;
EXT_RAM_BSS_ATTR GdEventLogEntry s_ring[GD_EVENT_LOG_CAPACITY];
size_t          s_head        = 0U;
size_t          s_count       = 0U;
size_t          s_unreadAlerts= 0U;
uint32_t        s_revision    = 1U;
bool            s_inited      = false;

void copyBounded(char* dst, size_t cap, const char* src, const char* fallback = "") {
    if (!dst || cap == 0U) return;
    const char* s = (src && src[0] != '\0') ? src : (fallback ? fallback : "");
    strncpy(dst, s, cap - 1U);
    dst[cap - 1U] = '\0';
}

bool containsAsciiSubIgnoreCase(const char* hay, const char* needle) {
    if (!hay || !needle || needle[0] == '\0') return false;
    const size_t nlen = strlen(needle);
    for (const char* p = hay; *p != '\0'; ++p) {
        size_t i = 0U;
        while (i < nlen && p[i] != '\0') {
            char a = p[i];
            char b = needle[i];
            if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 32);
            if (b >= 'a' && b <= 'z') b = static_cast<char>(b - 32);
            if (a != b) break;
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool isTransientBusOrLinkEntry(const GdEventLogEntry& e) {
    if (strcmp(e.sourceTag, "BUS TMO") == 0) return true;
    if (strcmp(e.sourceTag, "DONGLE") == 0 && containsAsciiSubIgnoreCase(e.summary, "Disconnected")) {
        return true;
    }
    if (containsAsciiSubIgnoreCase(e.summary, "Timeout") ||
        containsAsciiSubIgnoreCase(e.summary, "OFFLINE") ||
        containsAsciiSubIgnoreCase(e.summary, "NO ECU RESPONSE") ||
        containsAsciiSubIgnoreCase(e.summary, "NO VEHICLE") ||
        containsAsciiSubIgnoreCase(e.summary, "CONNECT GUNKDONG") ||
        containsAsciiSubIgnoreCase(e.summary, "CONNECT DONGLE") ||
        containsAsciiSubIgnoreCase(e.summary, "GunkDong Disconnected")) {
        return true;
    }
    if (containsAsciiSubIgnoreCase(e.detail, "USB-C OTG / BLE link dropped") ||
        containsAsciiSubIgnoreCase(e.detail, "No ECU reply within 3.0s")) {
        return true;
    }
    return false;
}

} // namespace

const char* errorLogDecodeNrc7F(uint8_t nrc) {
    switch (nrc) {
        case 0x10U: return "General Reject";
        case 0x11U: return "Service Not Supported";
        case 0x12U: return "Sub-Function Not Supported";
        case 0x13U: return "Invalid Message Length / Format";
        case 0x21U: return "Busy - Repeat Request";
        case 0x22U: return "Conditions Not Correct (Ign/RPM)";
        case 0x23U: return "Routine Not Complete";
        case 0x31U: return "Request Out Of Range";
        case 0x33U: return "Security Access Denied ($27)";
        case 0x35U: return "Invalid Security Key ($27)";
        case 0x36U: return "Exceeded Security Attempts (Time Delay)";
        case 0x37U: return "Required Time Delay Not Expired";
        case 0x70U: return "Upload / Download Not Accepted";
        case 0x71U: return "Transfer Data Suspended";
        case 0x72U: return "General Programming Failure";
        case 0x73U: return "Wrong Block Sequence Counter";
        case 0x78U: return "Response Pending";
        case 0x7EU: return "Sub-Function Not Supported In Session";
        case 0x7FU: return "Service Not Supported In Active Session";
        case 0x81U: return "RPM Too High";
        case 0x83U: return "Engine Is Running";
        case 0x92U: return "Voltage Too High";
        case 0x93U: return "Voltage Too Low (<11.8V)";
        default:    return "ECU Negative Response";
    }
}

void errorLogInit() {
    portENTER_CRITICAL(&s_evtMux);
    memset(s_ring, 0, sizeof(s_ring));
    s_head         = 0U;
    s_count        = 0U;
    s_unreadAlerts = 0U;
    s_revision++;
    s_inited       = true;
    portEXIT_CRITICAL(&s_evtMux);
}

void errorLogRecord(GdEventSeverity severity,
                    const char* sourceTag,
                    const char* summary,
                    const char* detail) {
    const uint32_t nowMs = millis();
    char tagBuf[12];
    char sumBuf[48];
    char detBuf[64];
    copyBounded(tagBuf, sizeof(tagBuf), sourceTag, "SYSTEM");
    copyBounded(sumBuf, sizeof(sumBuf), summary, "Diagnostic Event");
    copyBounded(detBuf, sizeof(detBuf), detail, "");

    portENTER_CRITICAL(&s_evtMux);
    if (!s_inited) {
        memset(s_ring, 0, sizeof(s_ring));
        s_head = 0U;
        s_count = 0U;
        s_unreadAlerts = 0U;
        s_inited = true;
    }

    // Coalesce identical consecutive bursts within 2.5 seconds
    bool coalesced = false;
    if (s_count > 0U) {
        const size_t newestIdx = (s_head + GD_EVENT_LOG_CAPACITY - 1U) % GD_EVENT_LOG_CAPACITY;
        GdEventLogEntry& newest = s_ring[newestIdx];
        if ((nowMs - newest.timestampMs) <= 2500UL &&
            strcmp(newest.sourceTag, tagBuf) == 0 &&
            strcmp(newest.summary, sumBuf) == 0) {
            newest.timestampMs = nowMs;
            if (newest.repeatCount < 0xFFFFU) newest.repeatCount++;
            if (static_cast<uint8_t>(severity) > static_cast<uint8_t>(newest.severity)) {
                newest.severity = severity;
            }
            if (detBuf[0] != '\0') {
                memcpy(newest.detail, detBuf, sizeof(newest.detail));
            }
            coalesced = true;
        }
    }

    if (!coalesced) {
        GdEventLogEntry& slot = s_ring[s_head];
        slot.timestampMs = nowMs;
        slot.repeatCount = 1U;
        slot.severity    = severity;
        memcpy(slot.sourceTag, tagBuf, sizeof(slot.sourceTag));
        memcpy(slot.summary,   sumBuf, sizeof(slot.summary));
        memcpy(slot.detail,    detBuf, sizeof(slot.detail));

        s_head = (s_head + 1U) % GD_EVENT_LOG_CAPACITY;
        if (s_count < GD_EVENT_LOG_CAPACITY) {
            s_count++;
        }
        if (severity >= GD_EVT_WARN && s_unreadAlerts < GD_EVENT_LOG_CAPACITY) {
            s_unreadAlerts++;
        }
    }
    s_revision++;
    portEXIT_CRITICAL(&s_evtMux);
}

void errorLogRecordNrc7F(uint8_t bus, uint16_t reqCanId, uint8_t sid, uint8_t nrc) {
    if (nrc == 0x78U) return; // 0x78 ResponsePending is normal handshaking
    char sum[48];
    char det[64];
    snprintf(sum, sizeof(sum), "$7F Reject: SID $%02X -> NRC $%02X",
             static_cast<unsigned>(sid), static_cast<unsigned>(nrc));
    snprintf(det, sizeof(det), "%s 0x%03X: %s",
             (bus == 0U) ? "P-BUS" : "I-BUS",
             static_cast<unsigned>(reqCanId),
             errorLogDecodeNrc7F(nrc));
    errorLogRecord((nrc == 0x33U || nrc == 0x35U || nrc == 0x36U || nrc == 0x72U || nrc == 0x93U)
                       ? GD_EVT_ERROR : GD_EVT_WARN,
                   "ECU $7F", sum, det);
}

void errorLogRecordBusTimeout(uint8_t busBitMask) {
    char buses[36] = "";
    if (busBitMask & 0x01U) strncat(buses, "P-BUS ", sizeof(buses) - strlen(buses) - 1U);
    if (busBitMask & 0x02U) strncat(buses, "I-BUS ", sizeof(buses) - strlen(buses) - 1U);
    if (busBitMask & 0x04U) strncat(buses, "K1(Pin7) ", sizeof(buses) - strlen(buses) - 1U);
    if (busBitMask & 0x08U) strncat(buses, "K2(Pin8)", sizeof(buses) - strlen(buses) - 1U);
    if (buses[0] == '\0') strncpy(buses, "CAN/K-LINE", sizeof(buses) - 1U);

    char sum[48];
    snprintf(sum, sizeof(sum), "3.0s Timeout on %s", buses);
    errorLogRecord(GD_EVT_ERROR, "BUS TMO", sum, "No ECU reply within 3.0s window (check ign/fuse/bus)");
}

size_t errorLogTotalCount() {
    portENTER_CRITICAL(&s_evtMux);
    const size_t n = s_count;
    portEXIT_CRITICAL(&s_evtMux);
    return n;
}

size_t errorLogUnreadAlertCount() {
    portENTER_CRITICAL(&s_evtMux);
    const size_t n = s_unreadAlerts;
    portEXIT_CRITICAL(&s_evtMux);
    return n;
}

size_t errorLogActiveAlertCount() {
    portENTER_CRITICAL(&s_evtMux);
    size_t alerts = 0U;
    for (size_t i = 0U; i < s_count; ++i) {
        const size_t idx = (s_head + GD_EVENT_LOG_CAPACITY - 1U - i) % GD_EVENT_LOG_CAPACITY;
        if (s_ring[idx].severity >= GD_EVT_WARN) alerts++;
    }
    portEXIT_CRITICAL(&s_evtMux);
    return alerts;
}

uint32_t errorLogRevision() {
    portENTER_CRITICAL(&s_evtMux);
    const uint32_t r = s_revision;
    portEXIT_CRITICAL(&s_evtMux);
    return r;
}

void errorLogMarkAllRead() {
    portENTER_CRITICAL(&s_evtMux);
    if (s_unreadAlerts != 0U) {
        s_unreadAlerts = 0U;
        s_revision++;
    }
    portEXIT_CRITICAL(&s_evtMux);
}

void errorLogClear() {
    portENTER_CRITICAL(&s_evtMux);
    memset(s_ring, 0, sizeof(s_ring));
    s_head         = 0U;
    s_count        = 0U;
    s_unreadAlerts = 0U;
    s_revision++;
    portEXIT_CRITICAL(&s_evtMux);
}

void errorLogClearTransientBusErrors() {
    portENTER_CRITICAL(&s_evtMux);
    if (!s_inited || s_count == 0U) {
        portEXIT_CRITICAL(&s_evtMux);
        return;
    }
    GdEventLogEntry kept[GD_EVENT_LOG_CAPACITY]{};
    size_t keptCount   = 0U;
    size_t keptAlerts  = 0U;
    size_t removedCnt  = 0U;
    size_t removedAlrt = 0U;
    const size_t oldestIdx = (s_head + GD_EVENT_LOG_CAPACITY - s_count) % GD_EVENT_LOG_CAPACITY;
    for (size_t i = 0U; i < s_count; ++i) {
        const GdEventLogEntry& e = s_ring[(oldestIdx + i) % GD_EVENT_LOG_CAPACITY];
        if (isTransientBusOrLinkEntry(e)) {
            removedCnt++;
            if (e.severity >= GD_EVT_WARN) removedAlrt++;
        } else {
            kept[keptCount++] = e;
            if (e.severity >= GD_EVT_WARN) keptAlerts++;
        }
    }
    if (removedCnt > 0U) {
        memset(s_ring, 0, sizeof(s_ring));
        for (size_t i = 0U; i < keptCount; ++i) {
            s_ring[i] = kept[i];
        }
        s_head  = keptCount % GD_EVENT_LOG_CAPACITY;
        s_count = keptCount;
        if (s_unreadAlerts > removedAlrt) {
            s_unreadAlerts -= removedAlrt;
        } else {
            s_unreadAlerts = 0U;
        }
        if (s_unreadAlerts > keptAlerts) {
            s_unreadAlerts = keptAlerts;
        }
        s_revision++;
    }
    portEXIT_CRITICAL(&s_evtMux);
}

size_t errorLogCopyNewestFirst(GdEventLogEntry* outEntries, size_t maxOut) {
    if (!outEntries || maxOut == 0U) return 0U;
    portENTER_CRITICAL(&s_evtMux);
    const size_t n = (s_count < maxOut) ? s_count : maxOut;
    for (size_t i = 0U; i < n; ++i) {
        const size_t idx = (s_head + GD_EVENT_LOG_CAPACITY - 1U - i) % GD_EVENT_LOG_CAPACITY;
        outEntries[i] = s_ring[idx];
    }
    portEXIT_CRITICAL(&s_evtMux);
    return n;
}

bool errorLogExportToSd(char* outMsg, size_t outCap) {
    if (outMsg && outCap > 0U) outMsg[0] = '\0';
    if (!boardHalSdMounted() && !boardHalEnsureSd()) {
        if (outMsg && outCap > 0U) snprintf(outMsg, outCap, "NO MICROSD MOUNTED");
        return false;
    }
    if (!SD_MMC.exists("/LOGS")) {
        (void)SD_MMC.mkdir("/LOGS");
    }
    File f = SD_MMC.open("/LOGS/gunkdiag_events.txt", FILE_WRITE);
    if (!f) {
        if (outMsg && outCap > 0U) snprintf(outMsg, outCap, "SD OPEN /LOGS FAILED");
        return false;
    }

    GdEventLogEntry snap[GD_EVENT_LOG_CAPACITY]{};
    const size_t cnt = errorLogCopyNewestFirst(snap, GD_EVENT_LOG_CAPACITY);

    f.println("======================================================================");
    f.println("  GunkDiag(TM) On-Device Error & Event Log Export");
    f.printf ("  Entries: %u (newest first)  |  Uptime: %lu ms\r\n",
              static_cast<unsigned>(cnt), static_cast<unsigned long>(millis()));
    f.println("======================================================================");
    for (size_t i = 0U; i < cnt; ++i) {
        const GdEventLogEntry& e = snap[i];
        const char* sev = (e.severity == GD_EVT_ERROR) ? "ERROR"
                        : (e.severity == GD_EVT_WARN)  ? "WARN "
                                                       : "INFO ";
        const uint32_t sec  = e.timestampMs / 1000UL;
        const uint32_t dsec = (e.timestampMs % 1000UL) / 100UL;
        f.printf("[%02lu:%02lu.%lu] [%s] [%-10s] %s",
                 static_cast<unsigned long>(sec / 60UL),
                 static_cast<unsigned long>(sec % 60UL),
                 static_cast<unsigned long>(dsec),
                 sev,
                 e.sourceTag,
                 e.summary);
        if (e.repeatCount > 1U) {
            f.printf(" (x%u)", static_cast<unsigned>(e.repeatCount));
        }
        f.println();
        if (e.detail[0] != '\0') {
            f.printf("             Detail: %s\r\n", e.detail);
        }
    }
    f.flush();
    f.close();

    if (outMsg && outCap > 0U) {
        snprintf(outMsg, outCap, "SAVED /LOGS/gunkdiag_events.txt (%u)", static_cast<unsigned>(cnt));
    }
    return true;
}
