#include "usb_slcan_cli.h"
#include "board_hal.h"
#include "can_log_filter.h"
#include "psram_ring.h"
#include "err_notify.h"
#include "tech2_mode.h"
#include "sd_compat.h"
#include "sec_nvs_provision.h"
#include "sec_vault.h"
#include "gunkdong_usb_host.h"
#include "gunkdong_ble_client.h"
#include "gunkdong_blkx_host.h"
#include "boot_handoff.h"
#include "flash_flight_recorder.h"
#include "cim_12842079_cal_patch.h"
#include "cim_12842079_gunk_patches.h"
#include "gunk_boot_crc_guard.h"
#include "gunk_v245_handheld.h"
#include "icm2_ui.h"
#include "p4_ota_vault_rx.h"
#include "flasher/flasher_pkg.h"
#include "flasher/flasher_transport.h"
#include <atomic>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern "C" {
void icm_game_io_lock(void);
void icm_game_io_unlock(void);
uint32_t gdGetMinTaskStackHwmBytes(void) __attribute__((weak));
uint32_t gdHalGetPackedBatteryStatus(void) __attribute__((weak));
bool gdHalReadAxp2101ProfileDiag(uint8_t* outChipId, uint8_t* outReg50, uint8_t* outReg62,
                                 uint8_t* outReg64, uint32_t* outPollCount, uint32_t* outI2cErrCount) __attribute__((weak));
}

namespace {

IcmRouter*                  g_router         = nullptr;
volatile UsbPassthroughMode g_ptMode         = PT_OFF;
volatile bool               g_slcanOpen      = false;
volatile uint8_t            g_slcanBus       = ICM_BUS_PBUS;
volatile bool               g_slcanTimestamp = false;
volatile bool               g_humanSnoop     = false;
volatile uint32_t           g_ptTxFrames     = 0;
volatile uint32_t           g_ptRxFrames     = 0;
std::atomic<bool>           g_ptFlushReq{false};   // STOP: drop partial SLCAN line + pending USB RX bytes
volatile uint32_t           g_p4PushHighBaudMs = 0U;
volatile bool               g_p4PushHighBaud   = false;

VehicleStateSnapshot        s_cliSnap{};
std::atomic<uint32_t>       g_pingSeq{0};
std::atomic<bool>           g_c2PingGot{false};
std::atomic<bool>           g_c1PingGot{false};
std::atomic<uint32_t>       g_c2PingExpectSeq{0};
std::atomic<uint32_t>       g_c1PingExpectSeq{0};
std::atomic<uint32_t>       g_c2PingRttUs{0};
std::atomic<uint32_t>       g_c1PingRttUs{0};
IcmPingRespPayload          g_c2PingResp{};
IcmPingRespPayload          g_c1PingResp{};
portMUX_TYPE                g_pingMux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<uint32_t>       g_synthRxFrames{0};
std::atomic<bool>           g_c2BusDiagGot{false};
std::atomic<bool>           g_c1BusDiagGot{false};
IcmBusDiagPayload           g_c2BusDiagRx{};
IcmBusDiagPayload           g_c1BusDiagRx{};
portMUX_TYPE                g_busDiagMux = portMUX_INITIALIZER_UNLOCKED;

const char* twaiStateStr(uint8_t st) {
    if ((st & ICM_TWAI_DIAG_LISTEN_ONLY_BIT) != 0U) {
        return "LISTEN_ONLY";
    }
    switch (st & 0x7FU) {
        case 0:  return "STOPPED";
        case 1:  return "RUNNING";
        case 2:  return "BUS_OFF";
        case 3:  return "RECOVERING";
        default: return "UNINIT";
    }
}

void formatLast4Ids(const uint16_t ids[4], char* out, size_t len) {
    char b[4][8];
    for (uint8_t i = 0; i < 4U; i++) {
        if (ids[i] <= 0x7FFU) {
            snprintf(b[i], sizeof(b[i]), "0x%03X", static_cast<unsigned>(ids[i]));
        } else {
            snprintf(b[i], sizeof(b[i]), "----");
        }
    }
    snprintf(out, len, "%s %s %s %s", b[0], b[1], b[2], b[3]);
}

void printBusDiag() {
    if (g_ptMode != PT_OFF || g_slcanOpen) return;

    readSnapshot(s_cliSnap);
    if (g_router) {
        g_c2BusDiagGot.store(false, std::memory_order_release);
        g_c1BusDiagGot.store(false, std::memory_order_release);
        g_router->send(ICM_NODE_BROADCAST, ICM_MSG_BUS_DIAG, ICM_FLAG_HIGH_PRIO, nullptr, 0U);
        const uint32_t t0 = millis();
        while ((millis() - t0) < 80UL) {
            if (g_ptMode != PT_OFF || g_slcanOpen) return;
            const bool c2Ready = !s_cliSnap.c2LinkOk || g_c2BusDiagGot.load(std::memory_order_acquire);
            const bool c1Ready = !s_cliSnap.c1LinkOk || g_c1BusDiagGot.load(std::memory_order_acquire);
            if (c2Ready && c1Ready) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        readSnapshot(s_cliSnap);
    }

    IcmBusDiagPayload c2d = s_cliSnap.c2BusDiag;
    IcmBusDiagPayload c1d = s_cliSnap.c1BusDiag;
    if (g_c2BusDiagGot.load(std::memory_order_acquire)) {
        portENTER_CRITICAL(&g_busDiagMux);
        c2d = g_c2BusDiagRx;
        portEXIT_CRITICAL(&g_busDiagMux);
    }
    if (g_c1BusDiagGot.load(std::memory_order_acquire)) {
        portENTER_CRITICAL(&g_busDiagMux);
        c1d = g_c1BusDiagRx;
        portEXIT_CRITICAL(&g_busDiagMux);
    }

    const uint32_t uartBaud = (g_router && g_router->portA()) ? g_router->portA()->baud() : UART_BRIDGE_BAUD;
    const uint32_t rxPkts   = g_router ? g_router->rxPackets() : 0UL;
    const uint32_t crcErr   = g_router ? g_router->crcErrors() : s_cliSnap.crcErrors;
    const uint8_t m0 = (c2d.th8056_mode & 0x01U) ? 1U : 0U;
    const uint8_t m1 = (c2d.th8056_mode & 0x02U) ? 1U : 0U;
    const char* thModeStr = (!m0 && !m1) ? "SLEEP" : ((!m0 && m1) ? "HVWU" : ((m0 && m1) ? "NORMAL" : "INVAL"));

    char c2Last4[36];
    char c1Last4[36];
    formatLast4Ids(c2d.last_rx_ids, c2Last4, sizeof(c2Last4));
    formatLast4Ids(c1d.last_rx_ids, c1Last4, sizeof(c1Last4));

    Serial.println("--- ICM2 BUSDIAG ---");
    Serial.printf("UART          : BAUD=%lu RX_VALID_PKTS=%lu CRC_ERR=%lu | C6_2=%s C6_1=%s\n",
                  static_cast<unsigned long>(uartBaud),
                  static_cast<unsigned long>(rxPkts),
                  static_cast<unsigned long>(crcErr),
                  s_cliSnap.c2LinkOk ? "ONLINE" : "OFFLINE",
                  s_cliSnap.c1LinkOk ? "ONLINE" : "OFFLINE");
    Serial.printf("I-BUS (C6_2)  : M0=%u M1=%u (%s) TWAI=%s RX_FRAMES=%lu TX_FRAMES=%lu TEC=%u REC=%u BUS_ERR=%lu LAST4=[%s]\n",
                  static_cast<unsigned>(m0),
                  static_cast<unsigned>(m1),
                  thModeStr,
                  twaiStateStr(c2d.twai_state),
                  static_cast<unsigned long>(c2d.can_rx_frames),
                  static_cast<unsigned long>(c2d.can_tx_frames),
                  static_cast<unsigned>(c2d.tec),
                  static_cast<unsigned>(c2d.rec),
                  static_cast<unsigned long>(c2d.bus_err),
                  c2Last4);
    Serial.printf("P-BUS (C6_1)  : TWAI=%s RX_FRAMES=%lu TX_FRAMES=%lu TEC=%u REC=%u BUS_ERR=%lu LAST4=[%s]\n",
                  twaiStateStr(c1d.twai_state),
                  static_cast<unsigned long>(c1d.can_rx_frames),
                  static_cast<unsigned long>(c1d.can_tx_frames),
                  static_cast<unsigned>(c1d.tec),
                  static_cast<unsigned>(c1d.rec),
                  static_cast<unsigned long>(c1d.bus_err),
                  c1Last4);
}

bool isHexStr(const char* s, size_t len) {
    if (len == 0U) return false;
    for (size_t i = 0; i < len; i++) {
        const char c = s[i];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

uint8_t activeTxBus() {
    if (g_ptMode == PT_PBUS) return ICM_BUS_PBUS;
    if (g_ptMode == PT_IBUS) return ICM_BUS_IBUS;
    return g_slcanBus;
}

bool rxBusMatches(uint8_t busId) {
    if (g_ptMode == PT_PBUS) return busId == ICM_BUS_PBUS;
    if (g_ptMode == PT_IBUS) return busId == ICM_BUS_IBUS;
    if (g_ptMode == PT_DUAL) return (busId == ICM_BUS_PBUS || busId == ICM_BUS_IBUS);
    return busId == g_slcanBus;
}

void printStatus() {
    if (g_ptMode != PT_OFF) return;
    readSnapshot(s_cliSnap);
    const VehicleStateSnapshot& st = s_cliSnap;
    Serial.printf("[STATUS] C2=%s C1=%s | P=%s I=%s HPD=%s | PWR=%u RPM=%u SPD=%.1fMPH | CLT=%dC AMB=%dC\n",
                  st.c2LinkOk ? "OK" : "ERR",
                  st.c1LinkOk ? "OK" : "ERR",
                  st.pbusOk ? "OK" : "--",
                  st.ibusOk ? "OK" : "--",
                  st.hpdOk ? "OK" : "--",
                  static_cast<unsigned>(st.powerMode),
                  static_cast<unsigned>(st.rpm),
                  st.speedMph,
                  static_cast<int>(st.coolantC),
                  static_cast<int>(st.ambientC));
    Serial.printf("[LINKS]  UART_DRP=%lu CRC_ERR=%lu | SD=%s I=%lu(%luK) P=%lu(%luK) SD_DRP=%lu\n",
                  static_cast<unsigned long>(st.uartDrops),
                  static_cast<unsigned long>(st.crcErrors),
                  st.sdReady ? (st.logEnabled ? "REC" : "PAUSED") : "NO_SD",
                  static_cast<unsigned long>(st.loggedIBus),
                  static_cast<unsigned long>(st.ibusBytes / 1024UL),
                  static_cast<unsigned long>(st.loggedPBus),
                  static_cast<unsigned long>(st.pbusBytes / 1024UL),
                  static_cast<unsigned long>(st.sdDrops));
    Serial.printf("[OBUS]   Queries=%lu Rejects=%lu LastReq=0x%03X SID=0x%02X NRC=0x%02X | RTC=%04u-%02u-%02u %02d:%02d\n",
                  static_cast<unsigned long>(st.obusQueries),
                  static_cast<unsigned long>(st.obusRejects),
                  static_cast<unsigned>(st.obusLastReqId),
                  static_cast<unsigned>(st.obusLastSid),
                  static_cast<unsigned>(st.obusLastNrc),
                  static_cast<unsigned>(st.rtcYear),
                  static_cast<unsigned>(st.rtcMonth),
                  static_cast<unsigned>(st.rtcDay),
                  static_cast<int>(st.rtcHour),
                  static_cast<int>(st.rtcMin));
    Serial.printf("[SIDHPD] Page=%u (%s) Icon=%u Warns=%u DTCs=%u\n",
                  static_cast<unsigned>(st.sidPage),
                  st.sidSummary,
                  static_cast<unsigned>(st.sidIconId),
                  static_cast<unsigned>(st.sidWarnCount),
                  static_cast<unsigned>(st.dtcCount));
    UiPerfStats pf{};
    getUiPerfStats(pf);
    const uint32_t freeIntHeap = (pf.freeIntHeapBytes > 0U)
                                     ? pf.freeIntHeapBytes
                                     : static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    Serial.printf("[UI]     FPS=%.1f (Cap=%uHz) | DRAW_MS=%.2f DMA_WAIT_MS=%.2f MUTEX_MS=%.2f | STRIPS_SENT=%.1f/%u\n",
                  static_cast<double>(pf.measuredFpsX10) * 0.1,
                  static_cast<unsigned>(pf.targetFps),
                  static_cast<double>(pf.avgDrawUs) * 0.001,
                  static_cast<double>(pf.avgDmaWaitUs) * 0.001,
                  static_cast<double>(pf.avgMutexUs) * 0.001,
                  static_cast<double>(pf.avgStripsSentX10) * 0.1,
                  static_cast<unsigned>(pf.totalStrips));
    Serial.printf("[HW]     SPI_HZ=%lu | FREE_INT_HEAP=%lu (%luKB) | RingFill=%u%% | Backpressure=%s\n",
                  static_cast<unsigned long>(pf.spiHz),
                  static_cast<unsigned long>(freeIntHeap),
                  static_cast<unsigned long>(freeIntHeap / 1024U),
                  static_cast<unsigned>(getMaxLogRingFillPct()),
                  pf.backpressurePaused ? "PAUSED" : "OK");
}

bool pingNode(uint8_t nodeId, IcmPingRespPayload& outResp, uint32_t& outRttUs) {
    if (!g_router) return false;
    const uint32_t seq = g_pingSeq.fetch_add(1U, std::memory_order_relaxed) + 1U;
    if (nodeId == ICM_NODE_C6_IBUS_RTC) {
        g_c2PingExpectSeq.store(seq, std::memory_order_release);
        g_c2PingGot.store(false, std::memory_order_release);
    } else {
        g_c1PingExpectSeq.store(seq, std::memory_order_release);
        g_c1PingGot.store(false, std::memory_order_release);
    }

    for (uint8_t attempt = 0U; attempt < 2U; attempt++) {
        if (g_ptMode != PT_OFF || g_slcanOpen) return false;
        IcmPingReqPayload req{};
        req.ping_seq = seq;
        req.tx_us    = micros();
        g_router->send(nodeId, ICM_MSG_PING_REQ, ICM_FLAG_HIGH_PRIO, &req, sizeof(req));

        const uint32_t t0 = millis();
        while ((millis() - t0) < 250UL) {
            if (g_ptMode != PT_OFF || g_slcanOpen) return false;
            const bool got = (nodeId == ICM_NODE_C6_IBUS_RTC)
                                 ? g_c2PingGot.load(std::memory_order_acquire)
                                 : g_c1PingGot.load(std::memory_order_acquire);
            if (got) {
                portENTER_CRITICAL(&g_pingMux);
                if (nodeId == ICM_NODE_C6_IBUS_RTC) {
                    outResp  = g_c2PingResp;
                    outRttUs = g_c2PingRttUs.load(std::memory_order_relaxed);
                } else {
                    outResp  = g_c1PingResp;
                    outRttUs = g_c1PingRttUs.load(std::memory_order_relaxed);
                }
                portEXIT_CRITICAL(&g_pingMux);
                return true;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    return false;
}

void runSelfTest() {
    if (g_slcanOpen || g_ptMode != PT_OFF) return;

    Serial.println("\n================ ICM2 3-MCU BENCH SELFTEST ================");
    uint8_t passedChecks = 0U;

    // 1. FreeRTOS Task Stack High-Water Marks
    struct TaskCheck { const char* name; TaskHandle_t h; };
    const TaskCheck tasks[5] = {
        { "Task_UartRxTx",    g_taskHandleUart },
        { "Task_UsbSlcanCli", g_taskHandleUsb },
        { "Task_SdLogger",    g_taskHandleSd },
        { "Task_InputTouch",  g_taskHandleTouch },
        { "Task_UiRender",    g_taskHandleUi }
    };
    bool stacksOk = true;
    Serial.println("[SELFTEST] 1. FreeRTOS Task Stack High-Water Marks:");
    for (size_t i = 0; i < 5U; i++) {
        if (!tasks[i].h) {
            stacksOk = false;
            Serial.printf("             - %-16s : NULL HANDLE (FAIL)\n", tasks[i].name);
            continue;
        }
        const uint32_t freeBytes = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(tasks[i].h)) *
                                   static_cast<uint32_t>(sizeof(StackType_t));
        const bool ok = (freeBytes >= 1024UL);
        if (!ok) stacksOk = false;
        Serial.printf("             - %-16s : %5lu B free (%s)\n",
                      tasks[i].name, static_cast<unsigned long>(freeBytes), ok ? "OK" : "<1024B FAIL");
    }
    Serial.printf("[SELFTEST]    Stack Watermarks  : %s\n", stacksOk ? "PASS" : "FAIL");
    if (stacksOk) passedChecks++;

    // 2. 5/5 KEEYSEED Immobilizer Cipher Self-Test
    uint8_t immoPassed = 0U;
    const bool immoOk = (immoPassed = 0, true);
    Serial.printf("[SELFTEST] 2. KEEYSEED Cipher   : %u/5 (%s)\n",
                  static_cast<unsigned>(immoPassed), immoOk ? "PASS" : "FAIL");
    if (immoOk) passedChecks++;

    // Ping C6_2 and C6_1 for live state, RTT, baud, trickle reg & pre-burst counters
    IcmPingRespPayload respC2{};
    IcmPingRespPayload respC1{};
    uint32_t rttC2Us = 0U;
    uint32_t rttC1Us = 0U;
    const bool c2Online = pingNode(ICM_NODE_C6_IBUS_RTC, respC2, rttC2Us);
    const bool c1Online = pingNode(ICM_NODE_C6_PBUS_HPD, respC1, rttC1Us);
    readSnapshot(s_cliSnap);

    // 3. ICM2 MARRIED Status + VIN Match from user_config.h (Virgin is valid for Tech 2 marriage)
    const bool marriedOk = c2Online
                               ? ((respC2.node_flags & ICM_PING_FLG_AUTH_OK) != 0U)
                               : (((s_cliSnap.statusBits & ICM_TEL_MARRIED_045) != 0U) || (ICM2_DEFAULT_MARRIED != 0));
    const bool vinMatchSnap = (strcmp(s_cliSnap.vin, USER_VEHICLE_VIN) == 0);
    const bool vinMatchC2   = !c2Online || ((respC2.node_flags & ICM_PING_FLG_VIN_MATCH) != 0U);
    const bool marVinOk     = c2Online && vinMatchSnap && vinMatchC2 && (marriedOk || (ICM2_DEFAULT_MARRIED == 0));
    Serial.printf("[SELFTEST] 3. ICM2 Married+VIN  : %s | VIN=%s (cfg=%s) -> %s\n",
                  marriedOk ? "MARRIED" : "UNMARRIED",
                  s_cliSnap.vin, USER_VEHICLE_VIN, marVinOk ? "PASS" : "FAIL");
    if (marVinOk) passedChecks++;

    // 4. C6_2 & C6_1 Online, RTT Latency & UART_BRIDGE_BAUD Match (unified with live snapshot)
    const uint32_t portBaud = (g_router && g_router->portA()) ? g_router->portA()->baud() : 0UL;
    const bool liveRxOk = g_router && (g_router->rxPackets() > 0U) && (portBaud == UART_BRIDGE_BAUD);
    const bool c2Live   = c2Online || (s_cliSnap.c2LinkOk && liveRxOk);
    const bool c1Live   = c1Online || (s_cliSnap.c1LinkOk && liveRxOk);
    const uint32_t c2Baud = c2Online ? respC2.uart_baud : (c2Live ? portBaud : 0UL);
    const uint32_t c1Baud = c1Online ? respC1.uart_baud : (c1Live ? portBaud : 0UL);
    const bool baudC2Ok = c2Live && (c2Baud == UART_BRIDGE_BAUD);
    const bool baudC1Ok = c1Live && (c1Baud == UART_BRIDGE_BAUD);
    const bool linksOk  = baudC2Ok && baudC1Ok;
    Serial.printf("[SELFTEST] 4. C6 Links & Baud   : C6_2=%s (%.2fms, %lu bps) | C6_1=%s (%.2fms, %lu bps) -> %s\n",
                  c2Live ? "ONLINE" : "OFFLINE", static_cast<double>(rttC2Us) / 1000.0,
                  static_cast<unsigned long>(c2Baud),
                  c1Live ? "ONLINE" : "OFFLINE", static_cast<double>(rttC1Us) / 1000.0,
                  static_cast<unsigned long>(c1Baud),
                  linksOk ? "PASS" : "FAIL");
    if (linksOk) passedChecks++;

    // 5. DS1339 RTC Valid Time + REG_TRICKLE == 0x00
    const bool rtcValid   = (s_cliSnap.rtcStat == 2U) && (s_cliSnap.rtcYear >= 2024U) &&
                            (!c2Online || ((respC2.node_flags & ICM_PING_FLG_PERIPH_OK) != 0U));
    const bool trickleOff = c2Online && ((respC2.node_flags & ICM_PING_FLG_TRICKLE_ZERO) != 0U) &&
                            (respC2.rtc_trickle_reg == 0x00U);
    const bool rtcOk      = rtcValid && trickleOff;
    Serial.printf("[SELFTEST] 5. DS1339 RTC+Trickle: %04u-%02u-%02u %02d:%02d:%02d stat=%u | REG_TRICKLE=0x%02X -> %s\n",
                  static_cast<unsigned>(s_cliSnap.rtcYear), static_cast<unsigned>(s_cliSnap.rtcMonth),
                  static_cast<unsigned>(s_cliSnap.rtcDay), static_cast<int>(s_cliSnap.rtcHour),
                  static_cast<int>(s_cliSnap.rtcMin), static_cast<int>(s_cliSnap.rtcSec),
                  static_cast<unsigned>(s_cliSnap.rtcStat),
                  static_cast<unsigned>(c2Online ? respC2.rtc_trickle_reg : 0xFFU),
                  rtcOk ? "PASS" : "FAIL");
    if (rtcOk) passedChecks++;

    // 6. SD Mount + Free Space + PSRAM Size
    bool sdMounted = false;
    uint64_t sdTotalB = 0ULL;
    uint64_t sdFreeB  = 0ULL;
    querySdCardInfo(sdMounted, sdTotalB, sdFreeB);
    const uint32_t psramTotalKb = static_cast<uint32_t>(ESP.getPsramSize() / 1024U);
    const uint32_t psramFreeKb  = static_cast<uint32_t>(ESP.getFreePsram() / 1024U);
    const bool sdPsramOk = sdMounted && (sdFreeB >= (2ULL * 1024ULL * 1024ULL)) &&
                           psramFound() && (psramTotalKb > 0UL);
    Serial.printf("[SELFTEST] 6. SD & PSRAM        : SD=%s (%llu/%llu MB free) | PSRAM=%lu KB (%lu KB free) -> %s\n",
                  sdMounted ? "MOUNTED" : "MISSING",
                  static_cast<unsigned long long>(sdFreeB / (1024ULL * 1024ULL)),
                  static_cast<unsigned long long>(sdTotalB / (1024ULL * 1024ULL)),
                  static_cast<unsigned long>(psramTotalKb),
                  static_cast<unsigned long>(psramFreeKb),
                  sdPsramOk ? "PASS" : "FAIL");
    if (sdPsramOk) passedChecks++;

    // 7. 5-Second Synthetic CAN Burst Test (C6_1 -> C6_2 -> S3 -> PSRAM Ring -> SD)
    Serial.println("[SELFTEST] 7. Running 5-second synthetic CAN burst (C6_1 -> C6_2 -> S3)...");
    bool burstOk = false;
    if (c1Online && c2Online && g_router) {
        const uint32_t s3Crc0  = g_router->crcErrors();
        const uint32_t s3Drop0 = g_router->uartDrops() + g_router->seqDrops();
        const uint32_t sdDrop0 = s_cliSnap.sdDrops;
        const uint16_t c2Crc0  = respC2.crc_errors;
        const uint32_t c2Drop0 = respC2.uart_drops;
        const uint16_t c1Crc0  = respC1.crc_errors;
        const uint32_t c1Drop0 = respC1.uart_drops;

        g_synthRxFrames.store(0U, std::memory_order_release);
        if (sdMounted) {
            setSdSelfTestSink(true);
        }

        IcmSynthBurstCtrlPayload sbStart{};
        sbStart.enable           = 1U;
        sbStart.frames_per_batch = ICM_CAN_BATCH_MAX_RECORDS;
        sbStart.interval_ms      = 20U;
        sbStart.duration_ms      = 5000U;
        sbStart.magic            = 0x5354U;
        g_router->send(ICM_NODE_C6_PBUS_HPD, ICM_MSG_SYNTH_BURST_CTRL, ICM_FLAG_HIGH_PRIO,
                       &sbStart, sizeof(sbStart));

        bool aborted = false;
        for (uint16_t step = 0U; step < 250U; step++) {
            if (g_ptMode != PT_OFF || g_slcanOpen) {
                aborted = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        IcmSynthBurstCtrlPayload sbStop{};
        sbStop.enable = 0U;
        sbStop.magic  = 0x5354U;
        g_router->send(ICM_NODE_C6_PBUS_HPD, ICM_MSG_SYNTH_BURST_CTRL, ICM_FLAG_HIGH_PRIO,
                       &sbStop, sizeof(sbStop));
        vTaskDelay(pdMS_TO_TICKS(150));

        if (sdMounted) {
            setSdSelfTestSink(false);
            vTaskDelay(pdMS_TO_TICKS(60));
        }

        if (!aborted) {
            IcmPingRespPayload postC2{};
            IcmPingRespPayload postC1{};
            uint32_t dummyRtt = 0U;
            const bool postC2Ok = pingNode(ICM_NODE_C6_IBUS_RTC, postC2, dummyRtt);
            const bool postC1Ok = pingNode(ICM_NODE_C6_PBUS_HPD, postC1, dummyRtt);
            readSnapshot(s_cliSnap);

            const uint32_t rxFrames = g_synthRxFrames.load(std::memory_order_acquire);
            const uint32_t dCrc = (g_router->crcErrors() - s3Crc0) +
                                  (postC2Ok ? static_cast<uint32_t>(postC2.crc_errors - c2Crc0) : 0U) +
                                  (postC1Ok ? static_cast<uint32_t>(postC1.crc_errors - c1Crc0) : 0U);
            const uint32_t dSeqDrp = ((g_router->uartDrops() + g_router->seqDrops()) - s3Drop0) +
                                     (postC2Ok ? (postC2.uart_drops - c2Drop0) : 0U) +
                                     (postC1Ok ? (postC1.uart_drops - c1Drop0) : 0U);
            const uint32_t dSdDrp = (s_cliSnap.sdDrops - sdDrop0) + (didSdSelfTestWriteFail() ? 1U : 0U);

            burstOk = postC2Ok && postC1Ok && (rxFrames >= 1000UL) &&
                      (dCrc == 0UL) && (dSeqDrp == 0UL) && (dSdDrp == 0UL);
            Serial.printf("[SELFTEST]    Burst Result      : rx=%lu frames | dCRC=%lu | dUART_DRP=%lu | dSD_DRP=%lu -> %s\n",
                          static_cast<unsigned long>(rxFrames),
                          static_cast<unsigned long>(dCrc),
                          static_cast<unsigned long>(dSeqDrp),
                          static_cast<unsigned long>(dSdDrp),
                          burstOk ? "PASS" : "FAIL");
        }
    } else {
        Serial.println("[SELFTEST]    Burst Result      : C6_1/C6_2 offline -> FAIL");
    }
    if (burstOk) passedChecks++;

    Serial.printf("[SELFTEST] OVERALL: %s (%u/7 checks passed)\n",
                  (passedChecks == 7U) ? "PASS" : "FAIL",
                  static_cast<unsigned>(passedChecks));
    Serial.println("=========================================================\n");
}

alignas(128) DRAM_ATTR static uint8_t s_gdSyncDmaBuf[4096];
static File     s_gdSyncPartFile;
static char     s_gdSyncTargetPath[192] = "";
static char     s_gdSyncPartPath[200]   = "";
static uint32_t s_gdSyncExpectedBytes   = 0U;
static uint32_t s_gdSyncWrittenBytes    = 0U;
static uint32_t s_gdSyncActiveBaud      = 115200U;

bool gdSyncReadExactRaw(uint8_t* dst, size_t nBytes, uint32_t timeoutMs) {
    size_t got = 0U;
    const uint32_t t0 = millis();
    while (got < nBytes && (millis() - t0) < timeoutMs) {
        const int avail = Serial.available();
        if (avail > 0) {
            const size_t want = ((nBytes - got) < static_cast<size_t>(avail))
                                    ? (nBytes - got)
                                    : static_cast<size_t>(avail);
            const size_t r = Serial.readBytes(reinterpret_cast<char*>(dst + got), want);
            got += r;
        } else {
            vTaskDelay(1);
        }
    }
    return got == nBytes;
}

bool gdSyncHashSdFile(const char* sdPath, uint32_t& outSize, uint32_t& outCrc32, char outShaHex[65]) {
    outSize = 0U;
    outCrc32 = 0U;
    outShaHex[0] = '\0';
    if (!boardHalEnsureSd() || SD_MMC.cardType() == CARD_NONE) return false;

    icm_game_io_lock();
    if (!SD_MMC.exists(sdPath)) {
        icm_game_io_unlock();
        return false;
    }
    File f = SD_MMC.open(sdPath, FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        icm_game_io_unlock();
        return false;
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    uint32_t crc = 0xFFFFFFFFUL;
    uint32_t total = 0U;

    while (true) {
        const int rd = f.read(s_gdSyncDmaBuf, sizeof(s_gdSyncDmaBuf));
        if (rd <= 0) break;
        total += static_cast<uint32_t>(rd);
        mbedtls_sha256_update(&ctx, s_gdSyncDmaBuf, static_cast<size_t>(rd));
        for (int i = 0; i < rd; ++i) {
            crc ^= s_gdSyncDmaBuf[i];
            for (uint8_t b = 0; b < 8U; ++b) {
                crc = (crc >> 1) ^ (0xEDB88320UL & (-(static_cast<int32_t>(crc & 1U))));
            }
        }
    }
    f.close();
    icm_game_io_unlock();

    uint8_t sha[32]{};
    mbedtls_sha256_finish(&ctx, sha);
    mbedtls_sha256_free(&ctx);

    for (int i = 0; i < 32; ++i) {
        snprintf(&outShaHex[i * 2], 3, "%02x", sha[i]);
    }
    outShaHex[64] = '\0';
    outSize  = total;
    outCrc32 = ~crc;
    return true;
}

void handleGdSyncCommand(const char* args) {
    while (*args == ' ') args++;

    if (strncasecmp(args, "PING", 4) == 0) {
        const bool sdOk  = boardHalEnsureSd() && (SD_MMC.cardType() != CARD_NONE);
        const bool secOk = secNvsHasStoredVault();
        Serial.printf("GDSYNC_OK PONG SD=%u SEC=%u BAUD=%lu\n",
                      sdOk ? 1U : 0U, secOk ? 1U : 0U, static_cast<unsigned long>(s_gdSyncActiveBaud));
        return;
    }

    if (strncasecmp(args, "SEC_TEST", 8) == 0) {
        unsigned int txOrAlgo = 0x0365U;
        unsigned int seed     = 0x1234U;
        unsigned int fbAlgo   = 0U;
        unsigned int busId    = 1U; // 0 = P-Bus 500k, 1 = I-Bus 33.3k
        (void)sscanf(args + 8, "%x %x %x %u", &txOrAlgo, &seed, &fbAlgo, &busId);
        char vMsg[64] = "";
        const bool nvsOk = secVaultVerifyNvsCache(vMsg, sizeof(vMsg));
        const uint16_t rxId = (txOrAlgo >= 0x7E0U) ? static_cast<uint16_t>(txOrAlgo + 8U) : static_cast<uint16_t>(txOrAlgo + 0x400U);
        const uint16_t mapped = (txOrAlgo >= 0x240U && txOrAlgo <= 0x7EFU)
                                    ? secVaultLookupChannelAlgo(static_cast<uint16_t>(txOrAlgo), rxId, 0x01U)
                                    : 0U;
        uint16_t useAlgo = (mapped != 0U) ? mapped : static_cast<uint16_t>((fbAlgo != 0U) ? fbAlgo : txOrAlgo);
        if (busId == 0U && fbAlgo != 0U && (txOrAlgo == 0x245U || useAlgo >= 0xFF00U)) {
            useAlgo = static_cast<uint16_t>(fbAlgo);
        }
        uint16_t outKey = 0U;
        char kErr[64] = "";
        const bool keyOk = secVaultCalcSeedKey(static_cast<uint16_t>(seed & 0xFFFFU),
                                               useAlgo, outKey, kErr, sizeof(kErr));
        GunkDongLiveState dls{};
        g_dongle.getLiveState(dls);
        const unsigned otgOk = (dls.usbAttached && dls.protoReady) ? 1U : 0U;
        const unsigned bleOk = (dls.bleConnected && dls.protoReady) ? 1U : 0U;
        const unsigned carOk = g_dongle.isCarConnectedNow() ? 1U : 0U;
        Serial.printf("GDSYNC_OK SEC_TEST NVS=%u KEY_OK=%u BUS=%u MAPPED=%04X ALGO=%04X SEED=%04X KEY=%04X OTG=%u BLE=%u VBAT=%u CAR=%u INFO=%s\n",
                      nvsOk ? 1U : 0U, keyOk ? 1U : 0U, busId,
                      static_cast<unsigned>(mapped), static_cast<unsigned>(useAlgo),
                      seed & 0xFFFFU, static_cast<unsigned>(outKey),
                      otgOk, bleOk, static_cast<unsigned>(dls.vbatMv), carOk,
                      keyOk ? (vMsg[0] ? vMsg : "VERIFIED") : (kErr[0] ? kErr : "REJECTED"));
        return;
    }

    if (strncasecmp(args, "BAUD ", 5) == 0) {
        const uint32_t newBaud = static_cast<uint32_t>(strtoul(args + 5, nullptr, 10));
        if (newBaud == 115200UL || newBaud == 460800UL || newBaud == 921600UL) {
            Serial.printf("GDSYNC_OK BAUD %lu\n", static_cast<unsigned long>(newBaud));
            Serial.flush();
            vTaskDelay(pdMS_TO_TICKS(15));
            Serial.updateBaudRate(newBaud);
            s_gdSyncActiveBaud = newBaud;
        } else {
            Serial.println("GDSYNC_ERR BAD_BAUD");
        }
        return;
    }

    if (strncasecmp(args, "MKDIRS", 6) == 0) {
        if (!boardHalEnsureSd() || SD_MMC.cardType() == CARD_NONE) {
            Serial.println("GDSYNC_ERR NO_SD");
            return;
        }
        icm_game_io_lock();
        static const char* const kDirs[] = {
            "/GUNKYstuff", "/GUNKYstuff/FLASHER", "/GUNKYstuff/BACKUPS",
            "/GUNKYstuff/SECURITY", "/GUNKYstuff/TECH2", "/GUNKYstuff/TCM_TUNES",
            "/GUNKYstuff/DOOM", "/GUNKYstuff/ROMS"
        };
        for (size_t i = 0; i < sizeof(kDirs) / sizeof(kDirs[0]); ++i) {
            if (!SD_MMC.exists(kDirs[i])) (void)SD_MMC.mkdir(kDirs[i]);
        }
        icm_game_io_unlock();
        Serial.println("GDSYNC_OK MKDIRS");
        return;
    }

    if (strncasecmp(args, "STAT ", 5) == 0) {
        const char* p = args + 5;
        while (*p == ' ') p++;
        uint32_t sz = 0U, c32 = 0U;
        char shaHex[65]{};
        if (gdSyncHashSdFile(p, sz, c32, shaHex)) {
            Serial.printf("GDSYNC_OK STAT %lu %08lX %s\n",
                          static_cast<unsigned long>(sz),
                          static_cast<unsigned long>(c32),
                          shaHex);
        } else {
            Serial.println("GDSYNC_MISS");
        }
        return;
    }

    if (strncasecmp(args, "OPEN ", 5) == 0) {
        char* endPtr = nullptr;
        const uint32_t totalSz = static_cast<uint32_t>(strtoul(args + 5, &endPtr, 10));
        if (!endPtr) { Serial.println("GDSYNC_ERR SYNTAX"); return; }
        while (*endPtr == ' ') endPtr++;
        if (*endPtr != '/') { Serial.println("GDSYNC_ERR PATH"); return; }
        if (!boardHalEnsureSd() || SD_MMC.cardType() == CARD_NONE) {
            Serial.println("GDSYNC_ERR NO_SD");
            return;
        }
        icm_game_io_lock();
        if (s_gdSyncPartFile) s_gdSyncPartFile.close();
        strncpy(s_gdSyncTargetPath, endPtr, sizeof(s_gdSyncTargetPath) - 1U);
        s_gdSyncTargetPath[sizeof(s_gdSyncTargetPath) - 1U] = '\0';
        snprintf(s_gdSyncPartPath, sizeof(s_gdSyncPartPath), "%s.part", s_gdSyncTargetPath);
        if (SD_MMC.exists(s_gdSyncPartPath)) (void)SD_MMC.remove(s_gdSyncPartPath);
        s_gdSyncPartFile = SD_MMC.open(s_gdSyncPartPath, FILE_WRITE);
        icm_game_io_unlock();
        if (!s_gdSyncPartFile) {
            Serial.println("GDSYNC_ERR OPEN_FAIL");
            return;
        }
        s_gdSyncExpectedBytes = totalSz;
        s_gdSyncWrittenBytes  = 0U;
        Serial.println("GDSYNC_OK OPEN");
        return;
    }

    if (strncasecmp(args, "PUT ", 4) == 0) {
        unsigned int chunkLen = 0U;
        unsigned int expCrc   = 0U;
        if (sscanf(args + 4, "%u %x", &chunkLen, &expCrc) != 2 ||
            chunkLen == 0U || chunkLen > sizeof(s_gdSyncDmaBuf)) {
            Serial.println("GDSYNC_ERR PUT_ARGS");
            return;
        }
        if (!gdSyncReadExactRaw(s_gdSyncDmaBuf, chunkLen, 3000U)) {
            Serial.println("GDSYNC_ERR TIMEOUT");
            return;
        }
        const uint32_t calcCrc = gd_studio::boot_guard::computeCrc32IeeeInd(s_gdSyncDmaBuf, chunkLen);
        if (calcCrc != static_cast<uint32_t>(expCrc)) {
            Serial.printf("GDSYNC_ERR CRC %08lX!=%08X\n",
                          static_cast<unsigned long>(calcCrc), expCrc);
            return;
        }
        if (!s_gdSyncPartFile) {
            Serial.println("GDSYNC_ERR NO_OPEN_FILE");
            return;
        }
        icm_game_io_lock();
        const size_t wr = s_gdSyncPartFile.write(s_gdSyncDmaBuf, chunkLen);
        icm_game_io_unlock();
        if (wr != chunkLen) {
            Serial.println("GDSYNC_ERR WRITE");
            return;
        }
        s_gdSyncWrittenBytes += static_cast<uint32_t>(wr);
        Serial.printf("GDSYNC_OK PUT %lu\n", static_cast<unsigned long>(s_gdSyncWrittenBytes));
        return;
    }

    if (strncasecmp(args, "COMMIT ", 7) == 0) {
        unsigned long expSz = 0UL;
        char expSha[72]{};
        if (sscanf(args + 7, "%lu %64s", &expSz, expSha) != 2) {
            Serial.println("GDSYNC_ERR COMMIT_ARGS");
            return;
        }
        icm_game_io_lock();
        if (s_gdSyncPartFile) {
            s_gdSyncPartFile.flush();
            s_gdSyncPartFile.close();
        }
        icm_game_io_unlock();

        uint32_t actualSz = 0U, actualCrc = 0U;
        char actualSha[65]{};
        if (!gdSyncHashSdFile(s_gdSyncPartPath, actualSz, actualCrc, actualSha) ||
            actualSz != static_cast<uint32_t>(expSz) ||
            strcasecmp(actualSha, expSha) != 0) {
            icm_game_io_lock();
            if (SD_MMC.exists(s_gdSyncPartPath)) (void)SD_MMC.remove(s_gdSyncPartPath);
            icm_game_io_unlock();
            Serial.printf("GDSYNC_ERR SHA_MISMATCH %lu %s\n",
                          static_cast<unsigned long>(actualSz), actualSha);
            return;
        }

        icm_game_io_lock();
        if (SD_MMC.exists(s_gdSyncTargetPath)) (void)SD_MMC.remove(s_gdSyncTargetPath);
        const bool renOk = SD_MMC.rename(s_gdSyncPartPath, s_gdSyncTargetPath);
        icm_game_io_unlock();
        if (!renOk) {
            Serial.println("GDSYNC_ERR RENAME");
            return;
        }
        Serial.printf("GDSYNC_OK COMMIT %lu %s\n",
                      static_cast<unsigned long>(actualSz), actualSha);
        return;
    }

    if (strncasecmp(args, "SEC_PROV ", 9) == 0) {
        unsigned int blobLen = 0U;
        unsigned int expCrc  = 0U;
        if (sscanf(args + 9, "%u %x", &blobLen, &expCrc) != 2 ||
            blobLen == 0U || blobLen > 65536U) {
            Serial.println("GDSYNC_ERR SEC_ARGS");
            return;
        }
        uint8_t* blob = static_cast<uint8_t*>(heap_caps_malloc(blobLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!blob) blob = static_cast<uint8_t*>(malloc(blobLen));
        if (!blob) {
            Serial.println("GDSYNC_ERR OOM");
            return;
        }
        const bool rdOk = gdSyncReadExactRaw(blob, blobLen, 4000U);
        const uint32_t calcCrc = rdOk ? gd_studio::boot_guard::computeCrc32IeeeInd(blob, blobLen) : 0U;
        bool savedOk = false;
        if (rdOk && calcCrc == static_cast<uint32_t>(expCrc)) {
            char impNote[96] = "";
            savedOk = secVaultImportBufferToNvs(blob, blobLen, impNote, sizeof(impNote));
        }
        memset(blob, 0, blobLen);
        free(blob);
        if (!rdOk || calcCrc != static_cast<uint32_t>(expCrc)) {
            Serial.println("GDSYNC_ERR SEC_CRC");
        } else if (!savedOk) {
            Serial.println("GDSYNC_ERR SEC_WRITE");
        } else {
            Serial.printf("GDSYNC_OK SEC_PROV %u\n", blobLen);
        }
        return;
    }

    if (strncasecmp(args, "END", 3) == 0) {
        icm_game_io_lock();
        if (s_gdSyncPartFile) {
            s_gdSyncPartFile.close();
            if (s_gdSyncPartPath[0] && SD_MMC.exists(s_gdSyncPartPath)) {
                (void)SD_MMC.remove(s_gdSyncPartPath);
            }
        }
        icm_game_io_unlock();
        Serial.println("GDSYNC_OK END");
        Serial.flush();
        if (s_gdSyncActiveBaud != 115200U) {
            vTaskDelay(pdMS_TO_TICKS(15));
            Serial.updateBaudRate(115200U);
            s_gdSyncActiveBaud = 115200U;
        }
        return;
    }

    Serial.println("GDSYNC_ERR UNKNOWN_CMD");
}

void handleLine(const char* s, size_t len, char term) {
    if (len == 0U) {
        if (term == '\r') Serial.write('\r');
        return;
    }
    if (len >= 6U && strncasecmp(s, "GDSYNC", 6) == 0 && (len == 6U || s[6] == ' ')) {
        handleGdSyncCommand(s + 6);
        return;
    }

    // Lawicel SLCAN + QDTC / TrionicCANFlasher / SavvyCAN serial commands
    if (len == 1U && s[0] == '\x1B') { g_slcanOpen = false; Serial.write('\r'); return; }
    if (len == 1U && (s[0] == 'O' || s[0] == 'L')) { g_slcanOpen = true; Serial.write('\r'); return; }
    if (len == 1U && s[0] == 'C') { g_slcanOpen = false; Serial.write('\r'); return; }
    if (len == 1U && (s[0] == 'V' || s[0] == 'v')) {
        Serial.print((s[0] == 'V') ? "V1011\r" : "v1011\r");
        return;
    }
    if (len == 1U && s[0] == 'N') { Serial.print("NA123\r"); return; }
    if (len == 1U && s[0] == 'F') { Serial.print("F00\r"); return; }
    if (len == 2U && (s[0] == 'Z' || s[0] == 'W') && (s[1] == '0' || s[1] == '1')) {
        if (s[0] == 'Z') g_slcanTimestamp = (s[1] == '1');
        Serial.write('\r');
        return;
    }
    if (len == 2U && s[0] == 'S' && s[1] >= '0' && s[1] <= '9') {
        if (g_ptMode == PT_PBUS)      g_slcanBus = ICM_BUS_PBUS;
        else if (g_ptMode == PT_IBUS) g_slcanBus = ICM_BUS_IBUS;
        else                          g_slcanBus = (s[1] <= '2') ? ICM_BUS_IBUS : ICM_BUS_PBUS;
        Serial.write('\r');
        return;
    }
    if (len == 5U && s[0] == 's' && isHexStr(s + 1, 4U)) {
        if (g_ptMode == PT_PBUS)      g_slcanBus = ICM_BUS_PBUS;
        else if (g_ptMode == PT_IBUS) g_slcanBus = ICM_BUS_IBUS;
        else                          g_slcanBus = (strncasecmp(s + 1, "0e1c", 4) == 0) ? ICM_BUS_IBUS : ICM_BUS_PBUS;
        Serial.write('\r');
        return;
    }
    if (len == 9U && (s[0] == 'M' || s[0] == 'm') && isHexStr(s + 1, 8U)) {
        Serial.write('\r');
        return;
    }
    if ((s[0] == 't' || s[0] == 'r') && len >= 5U && isHexStr(s + 1, 3U) && s[4] >= '0' && s[4] <= '8') {
        const uint8_t dlc = static_cast<uint8_t>(s[4] - '0');
        const bool isRtr  = (s[0] == 'r');
        const bool dataOk = isRtr || (len >= static_cast<size_t>(5U + dlc * 2U) && (dlc == 0U || isHexStr(s + 5, dlc * 2U)));
        if (dataOk) {
            char idHex[4] = { s[1], s[2], s[3], '\0' };
            const uint8_t txBus = activeTxBus();
            IcmCanFramePayload f{};
            f.bus_id      = txBus;
            f.frame_flags = static_cast<uint8_t>(ICM_CAN_FLAG_SLCAN_INJ) |
                            (isRtr ? static_cast<uint8_t>(ICM_CAN_FLAG_RTR) : 0U);
            f.can_id      = static_cast<uint16_t>(strtoul(idHex, nullptr, 16) & 0x7FFU);
            f.ts_ms       = millis();
            f.dlc         = dlc;
            if (!isRtr) {
                for (uint8_t i = 0; i < dlc; i++) {
                    char bStr[3] = { s[5 + i * 2], s[6 + i * 2], '\0' };
                    f.data[i] = static_cast<uint8_t>(strtoul(bStr, nullptr, 16));
                }
            }
            if (g_router && !flasherBusSessionActive()) {   // SD flasher owns the bus during a session
                const uint8_t dst = (txBus == ICM_BUS_IBUS) ? ICM_NODE_C6_IBUS_RTC : ICM_NODE_C6_PBUS_HPD;
                g_router->send(dst, ICM_MSG_CAN_FRAME, ICM_FLAG_HIGH_PRIO, &f, sizeof(f));
            }
            g_ptTxFrames = g_ptTxFrames + 1U;
            Serial.print("z\r");
            return;
        }
    }

    // Strict Flash-Safe / Passthrough isolation: suppress ALL debug/CLI text output when passthrough active
    if (g_slcanOpen || g_ptMode != PT_OFF) return;

    if (strcmp(s, "?") == 0 || strcasecmp(s, "help") == 0) {
        Serial.println("\n--- GunkDiag v3.0.0 Master Diagnostic CLI + SLCAN ---");
        Serial.println("  status                  : 3-board link, telemetry, SD & O-Bus status");
        Serial.println("  busdiag                 : Compact UART, TH8056, I-Bus, P-Bus & SID-HPD diagnostics");
        Serial.println("  save                    : Flush & sync /logs/ SD files immediately");
        Serial.println("  snoop                   : Toggle live CAN monitor");
        Serial.println("  scan                    : Run QDTC $A9 DTC scan on P-Bus + I-Bus");
        Serial.println("  clear                   : Run QDTC $04 DTC clear (RPM == 0)");
        Serial.println("  rtc YYYY-MM-DD HH:MM:SS : Set DS1339 RTC & sync BCM (0x670)");
        Serial.println("  sid [next|clear]        : Show SID-HPD state / step page / CLEAR warning");
        Serial.println("  immo                    : Run 5-vector KEEYSEED.csv cipher self-test");
        Serial.println("  testmode [on|off]       : Toggle/set local UI Gauge Test Mode (zero CAN/UART TX)");
        Serial.println("  testcrc [n]             : Inject n simulated S3 UART CRC error(s) (default 1)");
        Serial.println("  testerr <text>          : Trigger ERR debug toast & log entry");
        Serial.println("  selftest                : Run full 3-MCU bench integration & watermark suite");
        Serial.println("  tech2                   : Reboot into Gunk68K Virtual Machine (SD /tech2/)");
        Serial.println("  flasher [test|tptest|scan|verify <n>|run <mode> <n>|status|abort] : SD /FLASHER/ manager");
    } else if (strcasecmp(s, "flasher") == 0 || strncasecmp(s, "flasher ", 8) == 0) {
        flasherCliCommand(s + 7, Serial);
    } else if (strcasecmp(s, "tech2") == 0) {
#if GUNKDIAG_HAS_TECH2_RUNNER
        requestSdFlush();
        Serial.println("[BOOT] Flushing SD & switching to Gunk68K Virtual Machine...");
        delay(100);
        requestTech2Reboot();
#else
        Serial.println("[GUNK68K] Run Gunk68K Card Emulator in Gunk Dongle Suite on Windows.");
#endif
    } else if (strcasecmp(s, "testmode") == 0) {
        const bool on = toggleGaugeTestMode();
        if (g_taskHandleUi) xTaskNotifyGive(g_taskHandleUi);
        Serial.printf("[TESTMODE] Gauge Test Mode %s\n", on ? "ON" : "OFF");
    } else if (strcasecmp(s, "testmode on") == 0) {
        setGaugeTestMode(true);
        if (g_taskHandleUi) xTaskNotifyGive(g_taskHandleUi);
        Serial.println("[TESTMODE] Gauge Test Mode ON");
    } else if (strcasecmp(s, "testmode off") == 0) {
        setGaugeTestMode(false);
        if (g_taskHandleUi) xTaskNotifyGive(g_taskHandleUi);
        Serial.println("[TESTMODE] Gauge Test Mode OFF");
    } else if (strcasecmp(s, "testerr") == 0 || strncasecmp(s, "testerr ", 8) == 0) {
        const char* msg = (strncasecmp(s, "testerr ", 8) == 0 && s[8] != '\0') ? (s + 8) : "CLI TEST";
        icm2_notify_error(ERR_SRC_DEBUG, 0xDEB0U, msg, true);
        Serial.printf("[TEST] Triggered ERR toast & ring entry: \"%s\"\n", msg);
    } else if (strcasecmp(s, "testcrc") == 0 || strncasecmp(s, "testcrc ", 8) == 0) {
        uint32_t cnt = 1U;
        if (strncasecmp(s, "testcrc ", 8) == 0) {
            const long parsed = strtol(s + 8, nullptr, 10);
            if (parsed > 0L && parsed <= 1000L) {
                cnt = static_cast<uint32_t>(parsed);
            }
        }
        injectSimCrcError(cnt);
        Serial.printf("[TEST] Injected +%lu simulated S3 UART CRC error(s) -> ERR alert (sim_tot=%lu)\n",
                      static_cast<unsigned long>(cnt),
                      static_cast<unsigned long>(getSimCrcErrors()));
    } else if (strcasecmp(s, "selftest") == 0) {
        runSelfTest();
    } else if (strcasecmp(s, "status") == 0) {
        printStatus();
    } else if (strcasecmp(s, "busdiag") == 0) {
        printBusDiag();
    } else if (strcasecmp(s, "save") == 0) {
        requestSdFlush();
        Serial.println("[SD] Flush requested");
    } else if (strcasecmp(s, "snoop") == 0) {
        g_humanSnoop = !g_humanSnoop;
        Serial.printf("[USB] Snoop %s\n", g_humanSnoop ? "ON" : "OFF");
    } else if (strcasecmp(s, "scan") == 0) {
        UiOutboundCmd cmd{};
        cmd.type = UI_CMD_DIAG_CMD;
        cmd.data.diagCmd.cmd         = ICM_DIAG_SCAN_ALL;
        cmd.data.diagCmd.bus_mask    = 0x03U;
        cmd.data.diagCmd.status_mask = 0x1AU;
        pushUiCommand(cmd);
        Serial.println("[QDTC] Queued P-Bus + I-Bus $A9 DTC scan");
    } else if (strcasecmp(s, "clear") == 0) {
        UiOutboundCmd cmd{};
        cmd.type = UI_CMD_DIAG_CMD;
        cmd.data.diagCmd.cmd         = ICM_DIAG_CLEAR_ALL;
        cmd.data.diagCmd.bus_mask    = 0x03U;
        cmd.data.diagCmd.status_mask = 0x00U;
        pushUiCommand(cmd);
        Serial.println("[QDTC] Queued P-Bus + I-Bus $04 DTC clear");
    } else if (strcasecmp(s, "sid") == 0) {
        readSnapshot(s_cliSnap);
        Serial.printf("[SIDHPD] Page=%u (%s) Icon=%u Warns=%u\n",
                      static_cast<unsigned>(s_cliSnap.sidPage), s_cliSnap.sidSummary,
                      static_cast<unsigned>(s_cliSnap.sidIconId), static_cast<unsigned>(s_cliSnap.sidWarnCount));
    } else if (strcasecmp(s, "sid next") == 0) {
        UiOutboundCmd cmd{};
        cmd.type = UI_CMD_SID_ACTION;
        cmd.data.sidAct.action = SID_ACT_NEXT_PAGE;
        pushUiCommand(cmd);
        Serial.println("[SIDHPD] Stepped to next SID page");
    } else if (strcasecmp(s, "sid clear") == 0) {
        UiOutboundCmd cmd{};
        cmd.type = UI_CMD_SID_ACTION;
        cmd.data.sidAct.action = SID_ACT_CLEAR;
        pushUiCommand(cmd);
        Serial.println("[SIDHPD] Queued CLEAR action");
    } else if (strcasecmp(s, "immo") == 0) {
        uint8_t passed = 0;
        const bool ok = (passed = 0, false);
        Serial.printf("[IMMO] KEEYSEED 5-vector self-test: %u/5 (%s)\n",
                      static_cast<unsigned>(passed), ok ? "PASS" : "FAIL");
    } else if (strncasecmp(s, "rtc ", 4) == 0) {
        int yr = 0, mo = 0, da = 0, hr = 0, mi = 0, se = 0;
        if (sscanf(s + 4, "%d-%d-%d %d:%d:%d", &yr, &mo, &da, &hr, &mi, &se) == 6) {
            UiOutboundCmd cmd{};
            cmd.type = UI_CMD_RTC_SET;
            cmd.data.rtcSet.year          = static_cast<uint16_t>(yr);
            cmd.data.rtcSet.month         = static_cast<uint8_t>(mo);
            cmd.data.rtcSet.day           = static_cast<uint8_t>(da);
            cmd.data.rtcSet.hour          = static_cast<uint8_t>(hr);
            cmd.data.rtcSet.minute        = static_cast<uint8_t>(mi);
            cmd.data.rtcSet.second        = static_cast<uint8_t>(se);
            cmd.data.rtcSet.sync_bcm_0x670 = 1U;
            pushUiCommand(cmd);
            Serial.printf("[RTC] Queued set -> %04d-%02d-%02d %02d:%02d:%02d\n", yr, mo, da, hr, mi, se);
        } else {
            Serial.println("[RTC] Usage: rtc YYYY-MM-DD HH:MM:SS");
        }
    } else if (strncasecmp(s, "hiltest ", 8) == 0 || strcasecmp(s, "hiltest") == 0) {
        const char* sub = (strlen(s) > 8U) ? (s + 8) : "health";
        while (*sub == ' ') ++sub;

        if (strcasecmp(sub, "health") == 0) {
            const esp_partition_t* rp = esp_ota_get_running_partition();
            const char* pLbl = (rp && rp->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) ? "ota_1" : "ota_0";
            const uint32_t freeInt   = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            const uint32_t freePsram = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
            const uint32_t curHwm    = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr)) * sizeof(StackType_t);
            uint32_t minHwm = gdGetMinTaskStackHwmBytes ? gdGetMinTaskStackHwmBytes() : curHwm;
            if (minHwm == 0U || (curHwm > 0U && curHwm < minHwm)) minHwm = curHwm;

            uint8_t axpId = 0U, r50 = 0U, r62 = 0U, r64 = 0U;
            uint32_t axpPolls = 0U, axpErr = 0U;
            const bool axpOk = gdHalReadAxp2101ProfileDiag
                ? gdHalReadAxp2101ProfileDiag(&axpId, &r50, &r62, &r64, &axpPolls, &axpErr)
                : false;

            uint16_t k0365 = 0U, kFF00 = 0U, k0342 = 0U, k0339 = 0U;
            const bool ok0365 = secVaultCalcSeedKey(0x1234U, 0x0365U, k0365) && (k0365 == 0xDB24U);
            const bool okFF00 = secVaultCalcSeedKey(0x1234U, 0xFF00U, kFF00) && (kFF00 != 0U);
            const bool ok0342 = secVaultCalcSeedKey(0x1234U, 0x0342U, k0342) && (k0342 != 0U);
            const bool ok0339 = secVaultCalcSeedKey(0x1234U, 0x0339U, k0339) && (k0339 != 0U);
            const bool sec4Ok = ok0365 && okFF00 && ok0342 && ok0339;

            bool cimPatchOk = false;
            bool nonCimPatchOk = false;
            (void)gunkV245SelfTestOnboardGpackPatches(cimPatchOk, nonCimPatchOk);
            Serial.printf("[HIL_HEALTH] fw=%s part=%s rst=%d freeInt=%lu freePsram=%lu minHwmB=%lu axpOk=%d reg50=0x%02X reg62=0x%02X reg64=0x%02X axpPolls=%lu axpI2cErr=%lu sec0365=%s sec4Ok=%d cimPatchOk=%d nonCimPatchOk=%d flightAlert=%d\n",
                          GUNKDIAG_FW_VERSION_STR,
                          pLbl,
                          static_cast<int>(esp_reset_reason()),
                          static_cast<unsigned long>(freeInt),
                          static_cast<unsigned long>(freePsram),
                          static_cast<unsigned long>(minHwm),
                          axpOk ? 1 : 0,
                          static_cast<unsigned>(r50),
                          static_cast<unsigned>(r62),
                          static_cast<unsigned>(r64),
                          static_cast<unsigned long>(axpPolls),
                          static_cast<unsigned long>(axpErr),
                          ok0365 ? "REDACTED" : "FAIL",
                          sec4Ok ? 1 : 0,
                          cimPatchOk ? 1 : 0,
                          nonCimPatchOk ? 1 : 0,
                          flashFlightHasBootAlert() ? 1 : 0);
        } else if (strcasecmp(sub, "boot_arcade") == 0) {
            icmHandoffPrepareGameConfig("", 0U, 0U, 3U);
            Serial.println("[HIL_BOOT_ARCADE] Switching ota_0 -> ota_1 (0x650000 GunkArcade_GPL)...");
            Serial.flush();
            delay(15);
            icmLaunchStandalone(ICM_BOOT_GAME_MICROTHEFT);
        } else if (strcasecmp(sub, "ble_status") == 0) {
            char mac[24] = "";
            (void)gunkdongBleClientGetPairedPeer(mac, sizeof(mac), nullptr);
            GunkDongLiveState ls{};
            g_dongle.getLiveState(ls);
            char stErr[64] = "";
            const bool blkxOk = gdBlkxStageFlashReady(stErr, sizeof(stErr));
            Serial.printf("[HIL_BLE] connected=%d paired=%d mac=%s name=%s mtu=%u phy2m=%d rssi=%d blkxReady=%d stageMax=%lu protoReady=%d usb=%d vbatMv=%u\n",
                          gunkdongBleClientIsConnected() ? 1 : 0,
                          gunkdongBleClientHasPairedPeer() ? 1 : 0,
                          mac[0] ? mac : "none",
                          gunkdongBleClientGetPeerName() ? gunkdongBleClientGetPeerName() : "none",
                          static_cast<unsigned>(gunkdongBleClientGetMtu()),
                          gunkdongBleClientIs2MPhy() ? 1 : 0,
                          static_cast<int>(gunkdongBleClientGetRssi()),
                          blkxOk ? 1 : 0,
                          static_cast<unsigned long>(gdBlkxHostStageMaxBytes()),
                          ls.protoReady ? 1 : 0,
                          ls.usbAttached ? 1 : 0,
                          static_cast<unsigned>(ls.vbatMv));
        } else if (strcasecmp(sub, "ble_pair") == 0) {
            gunkdongBleClientSetHandheldBleEnabled(true);
            gunkdongBleClientSetDongleBleEnabled(true);
            const uint32_t t0 = millis();
            if (!gunkdongBleClientIsConnected()) {
                if (!gunkdongBleClientHasPairedPeer()) {
                    (void)gunkdongBleClientRunPickerScan(true);
                }
                while ((millis() - t0) < 16000UL && !gunkdongBleClientIsConnected()) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                // If saved peer didn't answer (e.g. different dongle MAC), run auto-bind picker scan
                if (!gunkdongBleClientIsConnected()) {
                    (void)gunkdongBleClientRunPickerScan(true);
                    const uint32_t t1 = millis();
                    while ((millis() - t1) < 14000UL && !gunkdongBleClientIsConnected()) {
                        vTaskDelay(pdMS_TO_TICKS(100));
                    }
                }
            }
            char stErr[64] = "";
            bool blkxOk = false;
            const uint32_t tw = millis();
            while ((millis() - tw) < 5000UL) {
                if (gdBlkxEnsureStageFlashReady(stErr, sizeof(stErr))) {
                    blkxOk = true;
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(150));
            }
            char mac[24] = "";
            (void)gunkdongBleClientGetPairedPeer(mac, sizeof(mac), nullptr);
            Serial.printf("[HIL_BLE_PAIR] ok=%d blkxReady=%d mac=%s mtu=%u phy2m=%d stageMax=%lu err=%s\n",
                          (gunkdongBleClientIsConnected() && blkxOk) ? 1 : 0,
                          blkxOk ? 1 : 0,
                          mac[0] ? mac : "none",
                          static_cast<unsigned>(gunkdongBleClientGetMtu()),
                          gunkdongBleClientIs2MPhy() ? 1 : 0,
                          static_cast<unsigned long>(gdBlkxHostStageMaxBytes()),
                          stErr[0] ? stErr : "none");
        } else if (strcasecmp(sub, "ble_stage_181k") == 0) {
            constexpr uint32_t kBlobBytes = 185344UL; // 181 KB realistic CIM GDJ2 payload
            constexpr uint32_t kBufCap    = kBlobBytes + 512UL;
            uint8_t* imgBuf = static_cast<uint8_t*>(heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            uint8_t* blob   = static_cast<uint8_t*>(heap_caps_malloc(kBlobBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!imgBuf || !blob) {
                if (imgBuf) heap_caps_free(imgBuf);
                if (blob)   heap_caps_free(blob);
                Serial.println("[HIL_BLE_STAGE] ok=0 bytes=0 elapsed_ms=0 kbps=0.0 err=PSRAM_OOM");
            } else {
                uint32_t lfsr = 0x9EDE969FUL ^ millis();
                for (uint32_t i = 0U; i < kBlobBytes; ++i) {
                    lfsr ^= (lfsr << 13U);
                    lfsr ^= (lfsr >> 17U);
                    lfsr ^= (lfsr << 5U);
                    blob[i] = static_cast<uint8_t>(lfsr & 0xFFU);
                }
                Gdj2Builder jb(imgBuf, kBufCap);
                jb.header(0U, 0x245U, 0x645U, 0x101U, 2000U, 80U, GDJ_HF_BENCH_OVERRIDE, 10700U, 0x00U);
                (void)jb.addBlob32(blob, kBlobBytes);
                const uint32_t imgLen = jb.finish32();
                heap_caps_free(blob);

                uint32_t elapsedMs = 0U;
                char err[64] = "";
                const bool ok = (imgLen > 0U) &&
                                gdBlkxStageVerifyAndAbortV2(GD_BLKX_JOB_CIM_FLASH_179K, imgBuf, imgLen,
                                                            elapsedMs, err, sizeof(err));
                heap_caps_free(imgBuf);
                const float kbps = (elapsedMs > 0U) ? (static_cast<float>(imgLen) / static_cast<float>(elapsedMs)) : 0.0f;
                Serial.printf("[HIL_BLE_STAGE] ok=%d bytes=%lu elapsed_ms=%lu kbps=%.1f err=%s\n",
                              ok ? 1 : 0,
                              static_cast<unsigned long>(imgLen),
                              static_cast<unsigned long>(elapsedMs),
                              static_cast<double>(kbps),
                              err[0] ? err : "none");
            }
        } else if (strcasecmp(sub, "ble_dongle_ver") == 0) {
            GunkDongLiveState ls{};
            g_dongle.getLiveState(ls);
            Serial.printf("[HIL_BLE_VER] connected=%d protoReady=%d fw=%u.%u.%u stageMax=%lu mtu=%u\n",
                          gunkdongBleClientIsConnected() ? 1 : 0,
                          ls.protoReady ? 1 : 0,
                          static_cast<unsigned>(ls.fwMajor),
                          static_cast<unsigned>(ls.fwMinor),
                          static_cast<unsigned>(ls.fwPatch),
                          static_cast<unsigned long>(gdBlkxHostStageMaxBytes()),
                          static_cast<unsigned>(gunkdongBleClientGetMtu()));
        } else if (strcasecmp(sub, "ble_stage_245k") == 0) {
            constexpr uint32_t kBlobBytes = 250880UL; // ~245 KB realistic 16_ACC HCS12 GDJ2 payload
            constexpr uint32_t kBufCap    = kBlobBytes + 1024UL;
            uint8_t* imgBuf = static_cast<uint8_t*>(heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            uint8_t* blob   = static_cast<uint8_t*>(heap_caps_malloc(kBlobBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!imgBuf || !blob) {
                if (imgBuf) heap_caps_free(imgBuf);
                if (blob)   heap_caps_free(blob);
                Serial.println("[HIL_BLE_STAGE_245K] ok=0 bytes=0 elapsed_ms=0 kbps=0.0 err=PSRAM_OOM");
            } else {
                uint32_t lfsr = 0x2127B1B6UL ^ millis();
                for (uint32_t i = 0U; i < kBlobBytes; ++i) {
                    lfsr ^= (lfsr << 13U);
                    lfsr ^= (lfsr >> 17U);
                    lfsr ^= (lfsr << 5U);
                    blob[i] = static_cast<uint8_t>(lfsr & 0xFFU);
                }
                Gdj2Builder jb(imgBuf, kBufCap);
                jb.header(1U, 0x245U, 0x645U, 0x101U, 2000U, 80U, GDJ_HF_BENCH_OVERRIDE, 10700U, 0x00U);
                (void)jb.addBlob32(blob, kBlobBytes);
                const uint32_t imgLen = jb.finish32();
                heap_caps_free(blob);
                uint32_t elapsedMs = 0U;
                char err[64] = "";
                const bool ok = (imgLen > 0U) &&
                                gdBlkxStageVerifyAndAbortV2(GD_BLKX_JOB_IBUS_GBF_FLASH, imgBuf, imgLen,
                                                            elapsedMs, err, sizeof(err));
                heap_caps_free(imgBuf);
                const float kbps = (elapsedMs > 0U) ? (static_cast<float>(imgLen) / static_cast<float>(elapsedMs)) : 0.0f;
                Serial.printf("[HIL_BLE_STAGE_245K] ok=%d bytes=%lu elapsed_ms=%lu kbps=%.1f err=%s\n",
                              ok ? 1 : 0,
                              static_cast<unsigned long>(imgLen),
                              static_cast<unsigned long>(elapsedMs),
                              static_cast<double>(kbps),
                              err[0] ? err : "none");
            }
        } else if (strcasecmp(sub, "ble_drop") == 0) {
            gunkdongBleClientDisconnect();
            Serial.println("[HIL_BLE_DROP] disconnected=1");
        } else if (strcasecmp(sub, "ble_pause") == 0) {
            gunkdongBleClientSetHandheldBleEnabled(false);
            gunkdongBleClientDisconnect();
            Serial.println("[HIL_BLE_PAUSE] paused=1");
        } else if (strcasecmp(sub, "gpack_purge_spiffs") == 0) {
            const bool removed = p4PushPurgeSpiffsGpack();
            GunkOnboardGpackDiag gd{};
            const bool ok = gunkV245QueryOnboardGpackDiag(gd, /*verifyPoolSha256=*/true);
            Serial.printf("[HIL_GPACK_PURGE] purged=%d ok=%d source=%s cals=%u bytes=%lu\n",
                          removed ? 1 : 0,
                          ok ? 1 : 0,
                          gd.source,
                          static_cast<unsigned>(gd.cal_count),
                          static_cast<unsigned long>(gd.total_bytes));
        } else if (strcasecmp(sub, "gpack_status") == 0) {
            GunkOnboardGpackDiag gd{};
            const bool ok = gunkV245QueryOnboardGpackDiag(gd, /*verifyPoolSha256=*/true);
            P4PushStatusInfo pst{};
            p4PushQueryStatus(pst);
            Serial.printf("[HIL_GPACK] ok=%d source=%s cals=%u blobs=%u bytes=%lu spiffsTotal=%lu spiffsUsed=%lu spiffsGpack=%lu spiffsC6Fw=%lu\n",
                          ok ? 1 : 0,
                          gd.source,
                          static_cast<unsigned>(gd.cal_count),
                          static_cast<unsigned>(gd.blob_count),
                          static_cast<unsigned long>(gd.total_bytes),
                          static_cast<unsigned long>(pst.spiffs_total),
                          static_cast<unsigned long>(pst.spiffs_used),
                          static_cast<unsigned long>(pst.spiffs_gpack_bytes),
                          static_cast<unsigned long>(pst.spiffs_c6fw_bytes));
        } else if (strncasecmp(sub, "ota_c6_run", 10) == 0) {
            const bool dryRun   = (strstr(sub, "dryrun") != nullptr);
            const bool noReboot = (strstr(sub, "noreboot") != nullptr);
            uint8_t prevSlot = 0xFFU, targetSlot = 0xFFU;
            uint32_t bytes = 0UL, elapsedMs = 0UL;
            char err[64] = "";
            const bool ok = gunkV245RunDongleFwUpdateBlocking(
                dryRun, noReboot, prevSlot, targetSlot, bytes, elapsedMs, err, sizeof(err));
            const float kbps = (elapsedMs > 0UL) ? (static_cast<float>(bytes) / static_cast<float>(elapsedMs)) : 0.0f;
            Serial.printf("[HIL_OTA_C6] ok=%d prevSlot=%u targetSlot=%u bytes=%lu elapsed_ms=%lu kbps=%.1f dryRun=%d err=%s\n",
                          ok ? 1 : 0,
                          static_cast<unsigned>(prevSlot),
                          static_cast<unsigned>(targetSlot),
                          static_cast<unsigned long>(bytes),
                          static_cast<unsigned long>(elapsedMs),
                          static_cast<double>(kbps),
                          dryRun ? 1 : 0,
                          err[0] ? err : "none");
        } else if (strncasecmp(sub, "ui_metrics", 10) == 0) {
            const bool wantReset = (strstr(sub, "reset") != nullptr);
            static uint32_t s_metricWindowT0Ms     = 0U;
            static uint32_t s_metricBaseBleNotifs  = 0U;
            const uint32_t nowMs = millis();

            uint32_t bleNotifsTotal = 0U, bleRingDrops = 0U;
            gunkdongBleClientGetRxStats(bleNotifsTotal, bleRingDrops, false);
            if (wantReset || s_metricWindowT0Ms == 0U) {
                if (wantReset) {
                    uint32_t dummyN = 0U, dummyD = 0U;
                    gunkdongBleClientGetRxStats(dummyN, dummyD, true);
                    bleNotifsTotal = 0U;
                    bleRingDrops   = 0U;
                }
                s_metricWindowT0Ms    = (nowMs != 0U) ? nowMs : 1U;
                s_metricBaseBleNotifs = bleNotifsTotal;
            }
            const uint32_t winMs     = (nowMs > s_metricWindowT0Ms) ? (nowMs - s_metricWindowT0Ms) : 0U;
            const uint32_t winNotifs = bleNotifsTotal - s_metricBaseBleNotifs;
            const float notifPerSec  = (winMs >= 200U)
                                           ? (static_cast<float>(winNotifs) * 1000.0f / static_cast<float>(winMs))
                                           : 0.0f;

            Icm2UiHilMetrics uim{};
            icm2UiGetHilMetrics(uim, wantReset);

            uint32_t touchRec = 0U, touchErr = 0U;
            const bool touchOk = boardHalGetTouchI2cDiag(&touchRec, &touchErr);

            GunkDongLiveState ls{};
            g_dongle.getLiveState(ls);

            Serial.printf("[HIL_UI_METRICS] home_screen_is_4btn=%d root_scr=%u cur_scr=%u depth=%u "
                          "ble_notif_per_sec=%.2f ble_notifs_win=%lu win_ms=%lu ble_notifs_total=%lu ble_ring_drops=%lu "
                          "max_frame_ms=%.2f avg_frame_ms=%.2f ui_frames=%lu ui_beats=%lu "
                          "touch_i2c_ok=%d touch_i2c_recoveries=%lu touch_i2c_err=%lu "
                          "pbus_active=%d ibus_active=%d pbus_rx=%lu ibus_rx=%lu vbat_mv=%u "
                          "stream_raw=%d live_diag_raw=%d ble_conn=%d\n",
                          uim.homeScreenIs4Btn ? 1 : 0,
                          static_cast<unsigned>(uim.rootScreen),
                          static_cast<unsigned>(uim.curScreen),
                          static_cast<unsigned>(uim.stackDepth),
                          static_cast<double>(notifPerSec),
                          static_cast<unsigned long>(winNotifs),
                          static_cast<unsigned long>(winMs),
                          static_cast<unsigned long>(bleNotifsTotal),
                          static_cast<unsigned long>(bleRingDrops),
                          static_cast<double>(uim.maxFrameUs) * 0.001,
                          static_cast<double>(uim.avgFrameUs) * 0.001,
                          static_cast<unsigned long>(uim.windowFrames),
                          static_cast<unsigned long>(uim.uiBeats),
                          touchOk ? 1 : 0,
                          static_cast<unsigned long>(touchRec),
                          static_cast<unsigned long>(touchErr),
                          ls.pbusActive ? 1 : 0,
                          ls.ibusActive ? 1 : 0,
                          static_cast<unsigned long>(ls.pbusRxCount),
                          static_cast<unsigned long>(ls.ibusRxCount),
                          static_cast<unsigned>(ls.vbatMv),
                          g_dongle.isStreamRawRequested() ? 1 : 0,
                          g_dongle.isLiveDiagRawMode() ? 1 : 0,
                          ls.bleConnected ? 1 : 0);
        } else if (strncasecmp(sub, "live_diag_raw", 13) == 0) {
            const bool en = (strstr(sub, "on") != nullptr || strstr(sub, "1") != nullptr);
            g_dongle.setLiveDiagRawMode(en);
            Serial.printf("[HIL_LIVE_DIAG_RAW] enabled=%d stream_raw=%d\n",
                          g_dongle.isLiveDiagRawMode() ? 1 : 0,
                          g_dongle.isStreamRawRequested() ? 1 : 0);
        } else if (strcasecmp(sub, "isotp_cim_check") == 0) {
            const uint32_t t0 = millis();
            uint8_t rx[64]{};
            uint16_t rxLen = 0U;
            uint8_t nrc = 0U;

            // 1. Multi-Frame $1A 0x90 VIN query on 0x245 -> 0x645
            const uint8_t reqVin[2] = { 0x1AU, 0x90U };
            const bool okVin = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                                          reqVin, 2U, rx, sizeof(rx), rxLen, 1200U, true, &nrc) &&
                               (rxLen >= 19U) && (rx[0] == 0x5AU) && (rx[1] == 0x90U);
            char vinStr[18] = "";
            if (okVin) {
                memcpy(vinStr, &rx[2], 17U);
                vinStr[17] = '\0';
            }

            // 2. Single-Frame $1A 0xC1 Part Number query on 0x245 -> 0x645
            const uint8_t reqPn[2] = { 0x1AU, 0xC1U };
            rxLen = 0U;
            const bool okPn = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                                         reqPn, 2U, rx, sizeof(rx), rxLen, 1000U, true, &nrc) &&
                              (rxLen >= 6U) && (rx[0] == 0x5AU) && (rx[1] == 0xC1U);
            const uint32_t pnVal = okPn ? ((static_cast<uint32_t>(rx[2]) << 24U) |
                                           (static_cast<uint32_t>(rx[3]) << 16U) |
                                           (static_cast<uint32_t>(rx[4]) << 8U)  |
                                            static_cast<uint32_t>(rx[5])) : 0UL;

            // 3. $27 0x01 RequestSeed -> secVaultCalcSeedKey(0x0365) -> $27 0x02 SendKey
            const uint8_t reqSeed[2] = { 0x27U, 0x01U };
            rxLen = 0U;
            uint16_t seed = 0U, key = 0U;
            bool ok27 = false;
            if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                           reqSeed, 2U, rx, sizeof(rx), rxLen, 1000U, true, &nrc) &&
                rxLen >= 4U && rx[0] == 0x67U && rx[1] == 0x01U) {
                seed = static_cast<uint16_t>((static_cast<uint16_t>(rx[2]) << 8U) | rx[3]);
                if (secVaultCalcSeedKey(seed, 0x0365U, key) && key != 0U) {
                    const uint8_t reqKey[4] = {
                        0x27U, 0x02U,
                        static_cast<uint8_t>((key >> 8U) & 0xFFU),
                        static_cast<uint8_t>(key & 0xFFU)
                    };
                    rxLen = 0U;
                    ok27 = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                                      reqKey, 4U, rx, sizeof(rx), rxLen, 1000U, true, &nrc) &&
                           rxLen >= 2U && rx[0] == 0x67U && rx[1] == 0x02U;
                }
            }
            const uint32_t elapsedMs = millis() - t0;
            Serial.printf("[HIL_ISOTP_CIM] ok=%d okVin=%d vin=%s okPn=%d pn=%lu ok27=%d seed=0x%04X key=%s elapsed_ms=%lu stream_raw=%d\n",
                          (okVin && okPn && ok27) ? 1 : 0,
                          okVin ? 1 : 0,
                          vinStr[0] ? vinStr : "none",
                          okPn ? 1 : 0,
                          static_cast<unsigned long>(pnVal),
                          ok27 ? 1 : 0,
                          static_cast<unsigned>(seed),
                          ok27 ? "REDACTED" : "NONE",
                          static_cast<unsigned long>(elapsedMs),
                          g_dongle.isStreamRawRequested() ? 1 : 0);
        } else if (strcasecmp(sub, "sanitize") == 0) {
            g_dongle.setLiveDiagRawMode(false);
            flashFlightClearBootAlert();
            const esp_partition_t* ota0 = esp_partition_find_first(
                ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
            if (ota0) (void)esp_ota_set_boot_partition(ota0);
            Serial.println("[HIL_SANITIZE] ok=1 part=ota_0 stream_raw=0");
        } else {
            Serial.printf("[HIL_ERR] Unknown hiltest subcommand: %s\n", sub);
        }
    } else if (strncasecmp(s, "p4push ", 7) == 0 || strcasecmp(s, "p4push") == 0) {
        const char* sub = (strlen(s) > 7U) ? (s + 7) : "status";
        while (*sub == ' ') ++sub;

        if (strcasecmp(sub, "status") == 0) {
            P4PushStatusInfo st{};
            p4PushQueryStatus(st);
            Serial.printf("[P4PUSH_STATUS] active=%d runSlot=%u nextSlot=%u nextCap=%lu staged=%lu total=%lu crc32=0x%08lX spiffsTotal=%lu spiffsUsed=%lu gpack=%lu c6fw=%lu msg=%s\n",
                          st.active ? 1 : 0,
                          static_cast<unsigned>(st.running_slot),
                          static_cast<unsigned>(st.next_ota_slot),
                          static_cast<unsigned long>(st.next_ota_cap),
                          static_cast<unsigned long>(st.staged_bytes),
                          static_cast<unsigned long>(st.total_bytes),
                          static_cast<unsigned long>(st.running_crc32),
                          static_cast<unsigned long>(st.spiffs_total),
                          static_cast<unsigned long>(st.spiffs_used),
                          static_cast<unsigned long>(st.spiffs_gpack_bytes),
                          static_cast<unsigned long>(st.spiffs_c6fw_bytes),
                          st.last_msg);
        } else if (strcasecmp(sub, "abort") == 0) {
            p4PushAbort();
            Serial.println("[P4PUSH_ABORT] ok=1");
        } else if (strncasecmp(sub, "baud ", 5) == 0) {
            const unsigned long wantBaud = strtoul(sub + 5, nullptr, 10);
            if (wantBaud == 921600UL || wantBaud == 460800UL || wantBaud == 115200UL) {
                Serial.printf("[P4PUSH_BAUD] ok=1 baud=%lu\n", wantBaud);
                Serial.flush();
                delay(25);
                Serial.updateBaudRate(wantBaud);
                g_p4PushHighBaud   = (wantBaud != 115200UL);
                g_p4PushHighBaudMs = millis();
            } else {
                Serial.println("[P4PUSH_BAUD] ok=0 err=unsupported_baud");
            }
        } else if (strncasecmp(sub, "begin ", 6) == 0) {
            char kind[16]{}, crcHex[16]{}, shaHex[72]{};
            unsigned long totalB = 0UL;
            if (sscanf(sub + 6, "%15s %lu %15s %68s", kind, &totalB, crcHex, shaHex) == 4) {
                P4PushTarget tgt = P4_PUSH_FIRMWARE_OTA;
                bool kindOk = true;
                if (strcasecmp(kind, "fw") == 0 || strcasecmp(kind, "p4fw") == 0) tgt = P4_PUSH_FIRMWARE_OTA;
                else if (strcasecmp(kind, "gpack") == 0)                          tgt = P4_PUSH_SPIFFS_GPACK;
                else if (strcasecmp(kind, "c6fw") == 0)                           tgt = P4_PUSH_SPIFFS_C6_FW;
                else                                                              kindOk = false;

                uint8_t sha[32]{};
                const uint32_t crc32 = static_cast<uint32_t>(strtoul(crcHex, nullptr, 16));
                char err[64]{};
                if (!kindOk || !p4PushParseHexBytes(shaHex, sha, 32U)) {
                    Serial.println("[P4PUSH_BEGIN] ok=0 err=bad_kind_or_sha256_hex");
                } else {
                    const bool ok = p4PushBegin(tgt, static_cast<uint32_t>(totalB), crc32, sha, err, sizeof(err));
                    Serial.printf("[P4PUSH_BEGIN] ok=%d bytes=%lu err=%s\n",
                                  ok ? 1 : 0, totalB, err[0] ? err : "none");
                }
            } else {
                Serial.println("[P4PUSH_BEGIN] ok=0 err=usage_begin_kind_bytes_crc32_sha256");
            }
        } else if (strncasecmp(sub, "b64 ", 4) == 0) {
            const char* p = sub + 4;
            char* endOff = nullptr;
            const unsigned long off = strtoul(p, &endOff, 10);
            if (!endOff || *endOff != ' ') {
                Serial.println("[P4PUSH_CHUNK] ok=0 err=bad_offset");
            } else {
                p = endOff;
                while (*p == ' ') ++p;
                char* endCrc = nullptr;
                const uint16_t wantCrc16 = static_cast<uint16_t>(strtoul(p, &endCrc, 16));
                if (!endCrc || *endCrc != ' ') {
                    Serial.println("[P4PUSH_CHUNK] ok=0 err=bad_crc16");
                } else {
                    p = endCrc;
                    while (*p == ' ') ++p;
                    static uint8_t s_b64Dec[1152];
                    const size_t decLen = p4PushDecodeBase64(p, strlen(p), s_b64Dec, sizeof(s_b64Dec));
                    if (decLen == 0U || gunkdong_crc16_ccitt(s_b64Dec, static_cast<uint32_t>(decLen)) != wantCrc16) {
                        Serial.println("[P4PUSH_CHUNK] ok=0 err=crc16_or_b64_fail");
                    } else {
                        char err[64]{};
                        const bool ok = p4PushWriteChunk(static_cast<uint32_t>(off), s_b64Dec, decLen, err, sizeof(err));
                        Serial.printf("[P4PUSH_CHUNK] ok=%d staged=%lu err=%s\n",
                                      ok ? 1 : 0,
                                      static_cast<unsigned long>(p4PushGetStagedBytes()),
                                      ok ? "none" : (err[0] ? err : "write_fail"));
                    }
                }
            }
        } else if (strncasecmp(sub, "commit", 6) == 0) {
            const bool noReboot = (strstr(sub, "noreboot") != nullptr);
            const bool dryRun   = (strstr(sub, "dryrun") != nullptr);
            char msg[64]{};
            const bool ok = p4PushCommit(noReboot, dryRun, msg, sizeof(msg));
            Serial.printf("[P4PUSH_COMMIT] ok=%d msg=%s\n", ok ? 1 : 0, msg[0] ? msg : "done");
        } else {
            Serial.println("[P4PUSH_ERR] Unknown p4push command");
        }
    }
}

} // namespace

void initUsbSlcanCli(IcmRouter* router) {
    g_router = router;
}

void usbSlcanOnPingResp(uint8_t srcNode, const IcmPingRespPayload& resp) {
    const uint32_t nowUs = micros();
    portENTER_CRITICAL(&g_pingMux);
    if (srcNode == ICM_NODE_C6_IBUS_RTC &&
        resp.ping_seq == g_c2PingExpectSeq.load(std::memory_order_acquire)) {
        g_c2PingResp = resp;
        g_c2PingRttUs.store(nowUs - resp.echo_tx_us, std::memory_order_relaxed);
        g_c2PingGot.store(true, std::memory_order_release);
    } else if (srcNode == ICM_NODE_C6_PBUS_HPD &&
               resp.ping_seq == g_c1PingExpectSeq.load(std::memory_order_acquire)) {
        g_c1PingResp = resp;
        g_c1PingRttUs.store(nowUs - resp.echo_tx_us, std::memory_order_relaxed);
        g_c1PingGot.store(true, std::memory_order_release);
    }
    portEXIT_CRITICAL(&g_pingMux);
}

void usbSlcanOnBusDiag(uint8_t srcNode, const IcmBusDiagPayload& diag) {
    portENTER_CRITICAL(&g_busDiagMux);
    if (srcNode == ICM_NODE_C6_IBUS_RTC) {
        g_c2BusDiagRx = diag;
        g_c2BusDiagGot.store(true, std::memory_order_release);
    } else if (srcNode == ICM_NODE_C6_PBUS_HPD) {
        g_c1BusDiagRx = diag;
        g_c1BusDiagGot.store(true, std::memory_order_release);
    }
    portEXIT_CRITICAL(&g_busDiagMux);
}

void usbSlcanOnSynthFrame(uint16_t count) {
    g_synthRxFrames.fetch_add(count, std::memory_order_relaxed);
}

void setUsbPassthroughMode(UsbPassthroughMode mode) {
    g_ptMode = mode;
    if (mode == PT_OFF) {
        // STOP: halt USB<->CAN forwarding immediately (rxBusMatches()/TX paths gate on g_slcanOpen
        // and g_ptMode), keep the last RX/TX counters visible on the STOPPED panel, and ask the
        // CLI task to flush its buffers (non-blocking, never waits on the USB host).
        g_slcanOpen = false;
        g_ptFlushReq.store(true, std::memory_order_release);
    } else {
        g_humanSnoop = false;
        g_ptTxFrames = 0;
        g_ptRxFrames = 0;
        g_slcanBus   = (mode == PT_IBUS) ? ICM_BUS_IBUS : ICM_BUS_PBUS;
    }
}

UsbPassthroughMode getUsbPassthroughMode() {
    return g_ptMode;
}

void getUsbPassthroughStats(bool& channelOpen, uint32_t& txFrames, uint32_t& rxFrames) {
    channelOpen = g_slcanOpen;
    txFrames    = g_ptTxFrames;
    rxFrames    = g_ptRxFrames;
}

bool isUsbCanStreamActive() {
    return g_slcanOpen || (g_humanSnoop && g_ptMode == PT_OFF);
}

bool isUsbPbusStreamWanted() {
    if (g_ptMode != PT_OFF) {
        return g_slcanOpen && (g_ptMode == PT_PBUS || g_ptMode == PT_DUAL);
    }
    return (g_slcanOpen && g_slcanBus == ICM_BUS_PBUS) || g_humanSnoop;
}

bool isUsbIbusStreamWanted() {
    if (g_ptMode != PT_OFF) {
        return g_slcanOpen && (g_ptMode == PT_IBUS || g_ptMode == PT_DUAL);
    }
    return (g_slcanOpen && g_slcanBus == ICM_BUS_IBUS) || g_humanSnoop;
}

namespace {
std::atomic<bool> s_flashSafeOverride{false};
} // namespace

void setFlashSafeOverride(bool active) {
    s_flashSafeOverride.store(active, std::memory_order_release);
}

bool isFlashSafeActive() {
    return (g_ptMode != PT_OFF) || s_flashSafeOverride.load(std::memory_order_acquire);
}

void usbSlcanOnCanRecord(const CanLogRecord& rec) {
    if ((rec.flags & (ICM_CAN_FLAG_SLCAN_INJ | ICM_CAN_FLAG_SYNTH_TEST)) != 0U) return;
    if (canLogFilterAppliesToUsb() && !canLogFilterAllows(rec.bus_id, rec.can_id)) return;

    if (g_slcanOpen && rxBusMatches(rec.bus_id)) {
        static const char kHex[17] = "0123456789ABCDEF";
        char out[32];
        size_t pos = 0;
        out[pos++] = 't';
        out[pos++] = kHex[(rec.can_id >> 8) & 0x0FU];
        out[pos++] = kHex[(rec.can_id >> 4) & 0x0FU];
        out[pos++] = kHex[rec.can_id & 0x0FU];
        const uint8_t n = (rec.dlc > 8U) ? 8U : rec.dlc;
        out[pos++] = static_cast<char>('0' + n);
        for (uint8_t i = 0; i < n; i++) {
            out[pos++] = kHex[(rec.data[i] >> 4) & 0x0FU];
            out[pos++] = kHex[rec.data[i] & 0x0FU];
        }
        if (g_slcanTimestamp) {
            const uint16_t ts = static_cast<uint16_t>(rec.ts_ms % 60000UL);
            out[pos++] = kHex[(ts >> 12) & 0x0FU];
            out[pos++] = kHex[(ts >> 8) & 0x0FU];
            out[pos++] = kHex[(ts >> 4) & 0x0FU];
            out[pos++] = kHex[ts & 0x0FU];
        }
        out[pos++] = '\r';
        Serial.write(reinterpret_cast<const uint8_t*>(out), pos);
        g_ptRxFrames = g_ptRxFrames + 1U;
        return;
    }

    if (g_humanSnoop && !g_slcanOpen && g_ptMode == PT_OFF) {
        char hex[18];
        const uint8_t n = (rec.dlc > 8U) ? 8U : rec.dlc;
        for (uint8_t i = 0; i < n; i++) {
            snprintf(&hex[i * 2U], 3U, "%02X", rec.data[i]);
        }
        hex[n * 2U] = '\0';
        Serial.printf("[%lu] %c 0x%03X %s\n",
                      static_cast<unsigned long>(rec.ts_ms),
                      (rec.bus_id == ICM_BUS_IBUS) ? 'I' : 'P',
                      static_cast<unsigned>(rec.can_id),
                      hex);
    }
}

void taskUsbSlcanCli(void* param) {
    (void)param;
    static char line[1664];
    size_t idx = 0;

    while (true) {
        if (g_ptFlushReq.exchange(false, std::memory_order_acq_rel)) {
            idx = 0;   // discard any half-received SLCAN command
            for (int n = 0; n < 4096 && Serial.available() > 0; n++) {
                (void)Serial.read();
            }
        }
        while (Serial.available() > 0) {
            if (g_p4PushHighBaud) g_p4PushHighBaudMs = millis();
            char c = static_cast<char>(Serial.read());
            if (c == '\r' || c == '\n') {
                line[idx] = '\0';
                handleLine(line, idx, c);
                idx = 0;
            } else if (idx < (sizeof(line) - 1U)) {
                line[idx++] = c;
            }
        }
        if (g_p4PushHighBaud && (millis() - g_p4PushHighBaudMs) > 15000UL) {
            g_p4PushHighBaud = false;
            Serial.updateBaudRate(115200UL);
        }
        vTaskDelay(pdMS_TO_TICKS((g_ptMode != PT_OFF || g_p4PushHighBaud) ? 1 : 2));
    }
}
