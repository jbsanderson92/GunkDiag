/*
 * GunkDiag(TM) - IcmLinkPort / IcmRouter Shim over GunkDong(TM) USB-C Host
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "icm_link.h"
#include "gunkdong_usb_host.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include <string.h>

namespace {

struct ShimPacket {
    IcmPacketHeader hdr;
    uint8_t         payload[ICM_MAX_PAYLOAD_LEN];
};

constexpr size_t  kIngressQueueDepth = 160U;
SemaphoreHandle_t s_ingMtx           = nullptr;
ShimPacket*       s_ingRing          = nullptr;
size_t            s_ingHead          = 0U;
size_t            s_ingTail          = 0U;
size_t            s_ingCount         = 0U;
IcmLinkPort*     s_activePort       = nullptr;
uint8_t          s_seqGen           = 1U;
portMUX_TYPE     s_telemMux         = portMUX_INITIALIZER_UNLOCKED;

// Passive Saab NG9-3 P-Bus + I-Bus broadcast decoder state
IcmTelemFullPayload s_telem{};
bool     s_telemInit        = false;
bool     s_seenPbusEver     = false;
bool     s_seenIbusEver     = false;
uint32_t s_lastPbusRxMs     = 0;
uint32_t s_lastIbusRxMs     = 0;
uint32_t s_lastHbSynthMs    = 0;
uint32_t s_lastTelemSynthMs = 0;
uint32_t s_pbusTxCount      = 0;
uint32_t s_ibusTxCount      = 0;
uint16_t s_lastPbusIds[4]   = { 0xFFFFU, 0xFFFFU, 0xFFFFU, 0xFFFFU };
uint16_t s_lastIbusIds[4]   = { 0xFFFFU, 0xFFFFU, 0xFFFFU, 0xFFFFU };
char     s_vin700[18]       = {};
uint8_t  s_vin700Mask       = 0;
volatile bool s_card7PollOk = false;
uint32_t s_lastCard7PollMs  = 0;
IcmTelemT8LivePayload s_t8Live{};

void ensureTelemDefaults() {
    if (s_telemInit) return;
    memset(&s_telem, 0, sizeof(s_telem));
    s_telem.coolant_c    = -99;
    s_telem.ambient_c    = -99;
    s_telem.atf_c        = -99;
    s_telem.iat_c        = -99;
    s_telem.rem_fuel_pct = -1;
    s_telem.inst_brt     = 255;
    s_telem.rtc_year     = 2026;
    s_telem.rtc_month    = 12;
    s_telem.rtc_day      = 22;
    s_telem.rtc_hour     = -1;
    s_telem.rtc_min      = -1;
    s_telem.rtc_sec      = -1;
    s_t8Live.flags       = static_cast<uint8_t>(ICM_T8_LIVE_KNK_UNCFG | ICM_T8_LIVE_MIS_UNCFG);
    s_telemInit          = true;
}

void pushRecentId(uint16_t arr[4], uint16_t id) {
    if (arr[0] == id) return;
    arr[3] = arr[2];
    arr[2] = arr[1];
    arr[1] = arr[0];
    arr[0] = id;
}

// Strict filter blocking ALL permanent in-dash ICM2 / SID / Virtual O-Bus spoof frames
bool isBlockedHeadUnitSpoofCanId(uint16_t canId) {
    switch (canId) {
        case 0x045U: // ICM2 infotainment marriage reply
        case 0x135U: // ICM2 audio keepalive
        case 0x310U: // ICM2 SIDC / steering wheel button broadcast
        case 0x460U: // SID / dimmer forwarding
        case 0x488U: // Trionic 8 immobilizer responder
        case 0x547U: // ICM2 UUDT diagnostic spoof response
        case 0x627U: // ICM2 VNMF ring keepalive
        case 0x647U: // ICM2 diagnostic spoof response
        case 0x670U: // BCM master clock write
        case 0x740U: // SIDC select broadcast
            return true;
        default:
            // Also block Virtual O-Bus spoof response IDs 0x551..0x55A & 0x651..0x65A
            if ((canId >= 0x551U && canId <= 0x55AU) || (canId >= 0x651U && canId <= 0x65AU)) {
                return true;
            }
            return false;
    }
}

void decodePassiveSaabBroadcast(const GunkRawCanFrame& f, uint32_t nowMs) {
    const uint16_t id  = static_cast<uint16_t>(f.can_id & 0x7FFU);
    const uint8_t  dlc = (f.dlc > 8U) ? 8U : f.dlc;
    const uint8_t* d   = f.data;

    bool emitVin = false;
    char completedVin[18] = {};

    portENTER_CRITICAL(&s_telemMux);
    ensureTelemDefaults();

    if (f.bus == 0U) {
        s_seenPbusEver = true;
        s_lastPbusRxMs = nowMs;
        pushRecentId(s_lastPbusIds, id);

        if (id == 0x110U && dlc >= 4U) {
            const uint16_t rawRpm = static_cast<uint16_t>((static_cast<uint16_t>(d[1]) << 8) | d[2]);
            s_telem.rpm = (rawRpm < 32000U) ? static_cast<uint16_t>(rawRpm / 4U) : 0U;
            if (s_telem.rpm > 350U) {
                s_telem.status_bits |= ICM_TEL_IGN_ON;
            }
        } else if ((id == 0x280U || id == 0x1A0U) && dlc >= 4U) {
            const uint16_t rawSpd = static_cast<uint16_t>((static_cast<uint16_t>(d[2]) << 8) | d[3]);
            // ESP 0x280 / 0x1A0 wheel speed in 0.1 km/h (or 1/16 km/h on 0x280 when scaled)
            s_telem.speed_kph10 = (id == 0x280U) ? static_cast<uint16_t>((rawSpd * 10UL) / 16UL) : rawSpd;
        } else if (id == 0x510U && dlc >= 3U) {
            s_telem.coolant_c = static_cast<int16_t>(static_cast<int>(d[1]) - 40);
            s_telem.iat_c     = static_cast<int16_t>(static_cast<int>(d[2]) - 40);
            s_telem.ext_flags |= ICM_EXT_IAT_VALID;
            if (s_telem.coolant_c >= 115) s_telem.telltale_bits |= ICM_TT_COOLANT_HOT;
            else                          s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_COOLANT_HOT);
        } else if (id == 0x518U && dlc >= 2U) {
            s_telem.atf_c = static_cast<int16_t>(static_cast<int>(d[1]) - 40);
        } else if (id == 0x300U && dlc >= 7U) {
            // Fuel level % (0..100) or raw tank liters -> %
            const uint8_t rawFuel = d[6];
            if (rawFuel <= 100U) {
                s_telem.rem_fuel_pct = static_cast<int8_t>(rawFuel);
            } else if (rawFuel != 0xFFU) {
                s_telem.rem_fuel_pct = static_cast<int8_t>((static_cast<uint16_t>(rawFuel) * 100U) / 254U);
            }
            if (s_telem.rem_fuel_pct >= 0 && s_telem.rem_fuel_pct <= 12) {
                s_telem.status_bits |= ICM_TEL_LOW_FUEL;
            } else {
                s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_LOW_FUEL);
            }
        } else if (id == 0x301U && dlc >= 3U) {
            if ((d[0] & 0x08U) != 0U) {
                s_telem.status_bits   |= ICM_TEL_MIL_ON;
                s_telem.telltale_bits |= ICM_TT_CEL;
            }
            // Manifold pressure (kPa -> relative PSI x 10 against ~101 kPa baro)
            const int kpa = static_cast<int>(d[1]);
            const int psiX10 = ((kpa - 101) * 145) / 100;
            s_telem.boost_psi_x10 = static_cast<int16_t>(psiX10);
            s_telem.boost_pct = (psiX10 <= 0) ? 0U : static_cast<uint8_t>(min(100, (psiX10 * 100) / 200));
        } else if (id == 0x320U && dlc >= 6U) {
            s_telem.gear_prndm = static_cast<uint8_t>((d[5] >> 2) & 0x07U);
            if (s_telem.gear_prndm == 2U) s_telem.ext_flags |= ICM_EXT_REVERSE_ACTIVE;
            else                          s_telem.ext_flags &= static_cast<uint8_t>(~ICM_EXT_REVERSE_ACTIVE);
            if ((d[3] & 0x01U) != 0U) s_telem.telltale_bits |= ICM_TT_TRANS;
        } else if (id == 0x7E8U && dlc >= 5U && d[1] == 0x41U) {
            // Passive OBD Mode 01 response decode (0x0B MAP, 0x0E Ign Timing Advance)
            if (d[2] == 0x0BU) {
                const int psiX10 = ((static_cast<int>(d[3]) - 101) * 145) / 100;
                s_telem.boost_psi_x10 = static_cast<int16_t>(psiX10);
                s_telem.boost_pct = (psiX10 <= 0) ? 0U : static_cast<uint8_t>(min(100, (psiX10 * 100) / 200));
            } else if (d[2] == 0x0EU) {
                // Timing advance = (A / 2.0) - 64.0 deg -> x10 = A * 5 - 640
                s_t8Live.ign_deg_x10 = static_cast<int16_t>(static_cast<int>(d[3]) * 5 - 640);
                s_t8Live.flags |= static_cast<uint8_t>(ICM_T8_LIVE_IGN_VALID | ICM_T8_LIVE_IGN_OBD_FB | ICM_T8_LIVE_POLL_ACTIVE);
                s_t8Live.flags &= static_cast<uint8_t>(~ICM_T8_LIVE_POLL_ERR);
            }
        }
    } else if (f.bus == 1U) {
        s_seenIbusEver = true;
        s_lastIbusRxMs = nowMs;
        pushRecentId(s_lastIbusIds, id);

        if (id == 0x060U && dlc >= 3U) {
            s_telem.ign_060_word = static_cast<uint16_t>((static_cast<uint16_t>(d[0]) << 8) | d[1]);
            if (d[2] > 20U) {
                s_telem.battery_mv = static_cast<uint16_t>(d[2]) * 100U; // Fallback if dongle VBAT unavailable
            }
            if ((d[1] & 0xC0U) != 0U) s_telem.status_bits |= ICM_TEL_IGN_ON;
            else if (s_telem.rpm == 0U) s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_IGN_ON);
        } else if (id == 0x108U && dlc >= 6U) {
            if ((d[5] & 0x01U) != 0U) {
                s_telem.status_bits   |= ICM_TEL_MIL_ON;
                s_telem.telltale_bits |= ICM_TT_CEL;
            }
        } else if (id == 0x210U && dlc >= 2U) {
            const uint8_t espSt = static_cast<uint8_t>((d[0] >> 5) & 0x03U);
            if (espSt == 1U) { s_telem.telltale_bits |= ICM_TT_ESP_OFF; s_telem.status_bits |= ICM_TEL_ESP_OFF_ACTIVE; }
            else             { s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_ESP_OFF); s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_ESP_OFF_ACTIVE); }
            if (espSt == 2U) s_telem.telltale_bits |= ICM_TT_ESP_FAULT;
            else             s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_ESP_FAULT);
        } else if (id == 0x211U && dlc >= 2U) {
            if ((d[0] & 0x20U) != 0U) s_telem.status_bits |= ICM_TEL_LEFT_BLINK;
            else                      s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_LEFT_BLINK);
            if ((d[0] & 0x40U) != 0U) s_telem.status_bits |= ICM_TEL_RIGHT_BLINK;
            else                      s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_RIGHT_BLINK);
        } else if (id == 0x370U && dlc >= 2U) {
            if ((d[0] & 0x08U) != 0U) s_telem.ext_flags |= ICM_EXT_REVERSE_ACTIVE;
            if ((d[1] & 0x04U) != 0U) s_telem.status_bits |= ICM_TEL_BRAKE;
            else                      s_telem.status_bits &= static_cast<uint16_t>(~ICM_TEL_BRAKE);
        } else if (id == 0x380U && dlc >= 2U) {
            if ((d[0] & 0x20U) != 0U) s_telem.telltale_bits |= ICM_TT_PARK_BRAKE;
            else                      s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_PARK_BRAKE);
        } else if (id == 0x440U && dlc >= 3U) {
            if ((d[0] & 0x40U) != 0U) s_telem.telltale_bits |= ICM_TT_COOLANT_LOW;
            else                      s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_COOLANT_LOW);
            if ((d[1] & 0x10U) != 0U) s_telem.telltale_bits |= ICM_TT_BRAKE_FLUID;
            else                      s_telem.telltale_bits &= static_cast<uint16_t>(~ICM_TT_BRAKE_FLUID);
        } else if (id == 0x520U && dlc >= 7U) {
            // BCM clock & ambient temperature broadcast
            if ((d[5] & 0x80U) == 0U && d[2] < 24U && d[3] < 60U && d[4] < 60U) {
                s_telem.rtc_hour = static_cast<int8_t>(d[2]);
                s_telem.rtc_min  = static_cast<int8_t>(d[3]);
                s_telem.rtc_sec  = static_cast<int8_t>(d[4]);
                s_telem.rtc_stat = 2U;
            }
            if (d[6] != 0xFFU) {
                s_telem.ambient_c = static_cast<int16_t>((static_cast<int>(d[6]) / 2) - 40);
            }
        } else if ((id == 0x700U || id == 0x690U) && dlc == 8U) {
            // Saab I-Bus segmented VIN broadcast: seg 1 (chars 0..6), seg 2 (chars 7..13), seg 3 (chars 14..16)
            const uint8_t seg = d[0];
            if (seg == 1U) {
                memcpy(&s_vin700[0], &d[1], 7);
                s_vin700Mask |= 0x01U;
            } else if (seg == 2U) {
                memcpy(&s_vin700[7], &d[1], 7);
                s_vin700Mask |= 0x02U;
            } else if (seg == 3U) {
                memcpy(&s_vin700[14], &d[1], 3);
                s_vin700[17] = '\0';
                s_vin700Mask |= 0x04U;
            }
            if (s_vin700Mask == 0x07U) {
                bool printable = true;
                for (int i = 0; i < 17; ++i) {
                    const char c = s_vin700[i];
                    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) {
                        printable = false;
                        break;
                    }
                }
                if (printable) {
                    memcpy(completedVin, s_vin700, 18);
                    emitVin = true;
                }
                s_vin700Mask = 0U;
            }
        }
    }
    portEXIT_CRITICAL(&s_telemMux);

    if (emitVin) {
        IcmVinPayload vp{};
        memcpy(vp.vin, completedVin, 18);
        (void)icmInjectIngressPacket(ICM_NODE_C6_IBUS_RTC, ICM_MSG_VIN, &vp, sizeof(vp));
    }
}

void onDongleRawCanRx(const GunkRawCanFrame& f) {
    if (f.bus > 1U) return;
    const uint32_t nowMs = millis();

    decodePassiveSaabBroadcast(f, nowMs);

    IcmCanFramePayload cf{};
    cf.bus_id      = (f.bus == 0U) ? ICM_BUS_PBUS : ICM_BUS_IBUS;
    cf.frame_flags = (f.flags & 0x01U) ? ICM_CAN_FLAG_EXT_ID : ICM_CAN_FLAG_NONE;
    cf.can_id      = static_cast<uint16_t>(f.can_id & 0x7FFU);
    cf.ts_ms       = f.timestamp_us ? static_cast<uint32_t>(f.timestamp_us / 1000UL) : nowMs;
    cf.dlc         = (f.dlc > 8U) ? 8U : f.dlc;
    memcpy(cf.data, f.data, cf.dlc);

    const uint8_t srcNode = (f.bus == 0U) ? ICM_NODE_C6_PBUS_HPD : ICM_NODE_C6_IBUS_RTC;
    if (!icmInjectIngressPacket(srcNode, ICM_MSG_CAN_FRAME, &cf, sizeof(cf))) {
        if (s_activePort) s_activePort->noteDrop();
    } else if (s_activePort) {
        s_activePort->noteRx(sizeof(IcmPacketHeader) + sizeof(cf));
    }
}

void ensureShimQueue() {
    if (!s_ingMtx) {
        s_ingMtx = xSemaphoreCreateMutex();
    }
    if (!s_ingRing) {
        s_ingRing = static_cast<ShimPacket*>(
            heap_caps_calloc(kIngressQueueDepth, sizeof(ShimPacket), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!s_ingRing) {
            s_ingRing = static_cast<ShimPacket*>(
                heap_caps_calloc(kIngressQueueDepth, sizeof(ShimPacket), MALLOC_CAP_8BIT));
        }
    }
    ensureTelemDefaults();
    g_dongle.setRawCanRxHook(onDongleRawCanRx);
}

bool popIngressPacket(ShimPacket& out) {
    if (!s_ingMtx || !s_ingRing) return false;
    if (xSemaphoreTake(s_ingMtx, pdMS_TO_TICKS(5)) != pdTRUE) return false;
    bool got = false;
    if (s_ingCount > 0U) {
        out = s_ingRing[s_ingTail];
        s_ingTail = (s_ingTail + 1U) % kIngressQueueDepth;
        s_ingCount--;
        got = true;
    }
    xSemaphoreGive(s_ingMtx);
    return got;
}

} // namespace

bool icmInjectIngressPacket(uint8_t srcNode, uint8_t msgType, const void* payload, uint8_t payloadLen) {
    if (!s_ingMtx || !s_ingRing || payloadLen > ICM_MAX_PAYLOAD_LEN) return false;
    ShimPacket pkt{};
    pkt.hdr.ver_flags   = ICM_VER_FLAGS(ICM_PROTO_VERSION, ICM_FLAG_NONE);
    pkt.hdr.msg_type    = msgType;
    pkt.hdr.src_node    = srcNode;
    pkt.hdr.dst_node    = ICM_NODE_S3_MASTER;
    pkt.hdr.seq         = ++s_seqGen;
    pkt.hdr.payload_len = payloadLen;
    if (payload && payloadLen > 0U) {
        memcpy(pkt.payload, payload, payloadLen);
    }
    if (xSemaphoreTake(s_ingMtx, pdMS_TO_TICKS(5)) != pdTRUE) return false;
    if (s_ingCount >= kIngressQueueDepth) {
        s_ingTail = (s_ingTail + 1U) % kIngressQueueDepth;
        s_ingCount--;
    }
    s_ingRing[s_ingHead] = pkt;
    s_ingHead = (s_ingHead + 1U) % kIngressQueueDepth;
    s_ingCount++;
    xSemaphoreGive(s_ingMtx);
    return true;
}

void icmSetCard7PollingAllowed(bool allow) {
    s_card7PollOk = allow;
}

void IcmLinkPort::begin(HardwareSerial* serial, int rxPin, int txPin,
                        uint32_t baud, size_t rxBufBytes, size_t txBufBytes) {
    (void)serial;
    (void)rxPin;
    (void)txPin;
    (void)rxBufBytes;
    (void)txBufBytes;
    baud_         = baud;
    s_activePort  = this;
    ensureShimQueue();
}

void IcmLinkPort::serviceTx() {}
void IcmLinkPort::sendSyncDelimiter() {}

void IcmLinkPort::noteRx(size_t bytes) {
    rxBytes_ += static_cast<uint32_t>(bytes);
    rxPackets_++;
    consecValidPkts_++;
    lastRxMs_ = millis();
}

void IcmLinkPort::noteTx() {
    txPackets_++;
}

void IcmRouter::init(uint8_t localNodeId, IcmLinkPort* portA, IcmLinkPort* portB) {
    localNodeId_ = localNodeId;
    portA_       = portA;
    portB_       = portB;
    if (portA_) s_activePort = portA_;
    ensureShimQueue();
}

bool IcmRouter::send(uint8_t dstNode, uint8_t msgType, uint8_t flags,
                     const void* payload, uint8_t payloadLen) {
    (void)dstNode;
    (void)flags;
    ensureShimQueue();

    // 1. Explicitly drop all SID-HPD, Virtual O-Bus, ICM2 head-unit, Window & Crank messages (0 bus TX!)
    switch (msgType) {
        case ICM_MSG_HPD_RAW:
        case ICM_MSG_HPD_TEXT:
        case ICM_MSG_HPD_ICON_BRT:
        case ICM_MSG_HPD_STATUS:
        case ICM_MSG_SID_CTRL:
        case ICM_MSG_SID_CELL:
        case ICM_MSG_SID_FB_DIRTY:
        case ICM_MSG_ICM2_BUTTON:
        case ICM_MSG_ICM2_CUSTOM_310:
        case ICM_MSG_MARRIAGE_SYNC:
        case ICM_MSG_WINDOW_CTRL:
        case ICM_MSG_CRANK_CMD:
        case ICM_MSG_CHIME_EVENT:
        case ICM_MSG_SPECIAL_CFG:
        case ICM_MSG_RTC_SET:
            return true;
        default:
            break;
    }

    // 2. UI Bus Mode: track whether Card 7 Trionic live polling is permitted
    if (msgType == ICM_MSG_UI_BUS_MODE && payload && payloadLen >= sizeof(IcmUiBusModePayload)) {
        IcmUiBusModePayload bm{};
        memcpy(&bm, payload, sizeof(bm));
        s_card7PollOk = ((bm.mode_flags & ICM_UIBUS_POLL_T8_CARD7) != 0U) &&
                        ((bm.mode_flags & ICM_UIBUS_SCREEN_AWAKE) != 0U);
        return true;
    }

    // 3. Bus Diagnostic Snapshot Request -> synthesize real GunkDong P-Bus + I-Bus diagnostics
    if (msgType == ICM_MSG_BUS_DIAG) {
        GunkDongLiveState st{};
        g_dongle.getLiveState(st);

        IcmBusDiagPayload dp{};
        dp.twai_state    = st.protoReady ? 1U : 0xFFU;
        dp.th8056_mode   = 0U;
        dp.can_rx_frames = st.pbusRxCount;
        dp.can_tx_frames = s_pbusTxCount;
        memcpy(dp.last_rx_ids, s_lastPbusIds, sizeof(dp.last_rx_ids));
        (void)icmInjectIngressPacket(ICM_NODE_C6_PBUS_HPD, ICM_MSG_BUS_DIAG, &dp, sizeof(dp));

        IcmBusDiagPayload di{};
        di.twai_state    = st.protoReady ? 1U : 0xFFU;
        di.th8056_mode   = st.swcanMode;
        di.can_rx_frames = st.ibusRxCount;
        di.can_tx_frames = s_ibusTxCount;
        memcpy(di.last_rx_ids, s_lastIbusIds, sizeof(di.last_rx_ids));
        (void)icmInjectIngressPacket(ICM_NODE_C6_IBUS_RTC, ICM_MSG_BUS_DIAG, &di, sizeof(di));
        return true;
    }

    // 4. Outbound CAN Frame (Flasher, SaabDiagEngine, TCM, Tech 2, USB SLCan)
    if (msgType == ICM_MSG_CAN_FRAME && payload && payloadLen >= sizeof(IcmCanFramePayload)) {
        IcmCanFramePayload cf{};
        memcpy(&cf, payload, sizeof(cf));

        // Never transmit self-spoofed head-unit or SID frames on the vehicle bus
        if ((cf.frame_flags & (ICM_CAN_FLAG_SELF_TX | ICM_CAN_FLAG_SYNTH_TEST)) != 0U ||
            isBlockedHeadUnitSpoofCanId(cf.can_id)) {
            return true;
        }

        const uint8_t gdBus = (cf.bus_id == ICM_BUS_PBUS) ? 0U : 1U;
        bool ok = true;

        // Optional 12V High-Voltage SW-CAN Wake-Up pulse on I-Bus
        if (gdBus == 1U && (cf.frame_flags & ICM_CAN_FLAG_HV_WAKE) != 0U) {
            const uint32_t nowMs = millis();
            const bool skipPulse = ((cf.frame_flags & ICM_CAN_FLAG_HV_SKIP_IF_AWAKE) != 0U) &&
                                   (s_lastIbusRxMs != 0U) && ((nowMs - s_lastIbusRxMs) <= 500UL);
            if (!skipPulse) {
                ok = g_dongle.setSwcanMode(3U, true, 5U, 150U, cf.can_id ? cf.can_id : 0x100U);
            }
        }

        // Send the CAN frame (unless dlc == 0 wake-only pseudo-frame)
        if (cf.dlc > 0U || (cf.frame_flags & ICM_CAN_FLAG_HV_WAKE) == 0U) {
            const bool extId = (cf.frame_flags & ICM_CAN_FLAG_EXT_ID) != 0U;
            ok = g_dongle.sendRawCan(gdBus, cf.can_id, cf.data, (cf.dlc > 8U) ? 8U : cf.dlc, extId);
            if (ok) {
                if (gdBus == 0U) s_pbusTxCount++;
                else             s_ibusTxCount++;
                if (portA_) portA_->noteTx();
            }
        }

        if ((cf.frame_flags & ICM_CAN_FLAG_TX_ACK_REQ) != 0U) {
            IcmCanTxAckPayload ack{};
            ack.bus_id = cf.bus_id;
            ack.tx_ok  = ok ? 1U : 0U;
            ack.can_id = cf.can_id;
            ack.ticket = cf.ts_ms;
            const uint8_t srcNode = (gdBus == 0U) ? ICM_NODE_C6_PBUS_HPD : ICM_NODE_C6_IBUS_RTC;
            (void)icmInjectIngressPacket(srcNode, ICM_MSG_CAN_TX_ACK, &ack, sizeof(ack));
        }
        return ok;
    }

    // 5. CAN Bitrate Switch (e.g. GMLAN SW-CAN 33.333k <-> 83.333k high-speed flasher)
    if (msgType == ICM_MSG_CAN_BITRATE && payload && payloadLen >= sizeof(IcmCanBitratePayload)) {
        IcmCanBitratePayload req{};
        memcpy(&req, payload, sizeof(req));
        const uint8_t gdBus = (req.bus_id == ICM_BUS_PBUS) ? 0U : 1U;
        uint32_t targetRate = req.bitrate;
        if (req.action == ICM_BITRATE_ACT_RESTORE || targetRate == 0U) {
            targetRate = (gdBus == 0U) ? 500000UL : 33333UL;
        }
        bool ok = true;
        if (gdBus == 1U) {
            const uint8_t swMode = (targetRate >= 80000UL) ? 1U : 3U;
            (void)g_dongle.setSwcanMode(swMode, false, 0U, 0U, 0U);
        }
        ok = g_dongle.configureCanBus(gdBus, targetRate, true, false, !g_dongle.isBleLinkActive());

        IcmCanBitratePayload rep{};
        rep.bus_id  = req.bus_id;
        rep.action  = ICM_BITRATE_ACT_REPLY;
        rep.status  = ok ? ICM_BITRATE_ST_OK : ICM_BITRATE_ST_TWAI_ERR;
        rep.seq     = req.seq;
        rep.bitrate = targetRate;
        const uint8_t srcNode = (gdBus == 0U) ? ICM_NODE_C6_PBUS_HPD : ICM_NODE_C6_IBUS_RTC;
        (void)icmInjectIngressPacket(srcNode, ICM_MSG_CAN_BITRATE, &rep, sizeof(rep));
        return ok;
    }

    return true;
}

void IcmRouter::poll(RxCallback onLocalPacket, void* ctx) {
    ensureShimQueue();
    const uint32_t nowMs = millis();

    // Synthesize GunkDong link heartbeats every 400 ms so P-Bus / I-Bus link pills reflect live USB-C + CAN state
    if ((nowMs - s_lastHbSynthMs) >= 400UL) {
        s_lastHbSynthMs = nowMs;
        GunkDongLiveState st{};
        g_dongle.getLiveState(st);
        if (st.protoReady) {
            IcmHeartbeatPayload hbP{};
            hbP.uptime_ms    = nowMs;
            hbP.status_flags = static_cast<uint8_t>(ICM_HB_FLG_PEER_OK | (st.pbusActive ? ICM_HB_FLG_BUS_OK : 0U));
            hbP.rx_frames    = st.pbusRxCount;
            hbP.tx_frames    = s_pbusTxCount;
            hbP.link_flags   = static_cast<uint8_t>(ICM_HB_LINK_VALID |
                               (s_seenPbusEver ? ICM_HB_LINK_EXT_SEEN : 0U) |
                               (((s_lastPbusRxMs != 0U) && ((nowMs - s_lastPbusRxMs) <= ICM_LINK_LIVE_WINDOW_MS)) ? ICM_HB_LINK_EXT_LIVE : 0U));
            (void)icmInjectIngressPacket(ICM_NODE_C6_PBUS_HPD, ICM_MSG_HEARTBEAT, &hbP, sizeof(hbP));

            IcmHeartbeatPayload hbI{};
            hbI.uptime_ms    = nowMs;
            hbI.status_flags = static_cast<uint8_t>(ICM_HB_FLG_PEER_OK | (st.ibusActive ? ICM_HB_FLG_BUS_OK : 0U));
            hbI.rx_frames    = st.ibusRxCount;
            hbI.tx_frames    = s_ibusTxCount;
            hbI.link_flags   = static_cast<uint8_t>(ICM_HB_LINK_VALID |
                               (s_seenIbusEver ? ICM_HB_LINK_EXT_SEEN : 0U) |
                               (((s_lastIbusRxMs != 0U) && ((nowMs - s_lastIbusRxMs) <= ICM_LINK_LIVE_WINDOW_MS)) ? ICM_HB_LINK_EXT_LIVE : 0U));
            (void)icmInjectIngressPacket(ICM_NODE_C6_IBUS_RTC, ICM_MSG_HEARTBEAT, &hbI, sizeof(hbI));
        }
    }

    // Synthesize unified 20 Hz telemetry snapshot when GunkDong is attached
    if ((nowMs - s_lastTelemSynthMs) >= 50UL) {
        s_lastTelemSynthMs = nowMs;
        GunkDongLiveState st{};
        g_dongle.getLiveState(st);
        if (st.protoReady) {
            IcmTelemFullPayload snap{};
            portENTER_CRITICAL(&s_telemMux);
            snap = s_telem;
            portEXIT_CRITICAL(&s_telemMux);
            snap.c6_1_link_ok = 1U;
            snap.pbus_ok      = st.pbusActive ? 1U : 0U;
            snap.ibus_ok      = st.ibusActive ? 1U : 0U;
            if (st.vbatMv > 0U) {
                snap.battery_mv = st.vbatMv;
            }
            if (!st.pbusActive) {
                snap.rpm = 0U;
            }
            (void)icmInjectIngressPacket(ICM_NODE_C6_IBUS_RTC, ICM_MSG_TELEM_FULL, &snap, sizeof(snap));
        }

        // Optional Card-7 Trionic 8 live OBD timing/MAP poll (runs ONLY when Card 7 is active & P-Bus is live)
        if (s_card7PollOk && st.protoReady && st.pbusActive && (nowMs - s_lastCard7PollMs) >= T8_POLL_INTERVAL_MS) {
            s_lastCard7PollMs = nowMs;
            static uint8_t s_c7Toggle = 0U;
            const uint8_t pid = ((s_c7Toggle++ & 1U) == 0U) ? 0x0EU : 0x0BU;
            const uint8_t obdReq[8] = { 0x02U, 0x01U, pid, 0U, 0U, 0U, 0U, 0U };
            (void)g_dongle.sendRawCan(0U, 0x7E0U, obdReq, 8U, false);

            IcmTelemT8LivePayload t8Snap{};
            portENTER_CRITICAL(&s_telemMux);
            t8Snap = s_t8Live;
            portEXIT_CRITICAL(&s_telemMux);
            (void)icmInjectIngressPacket(ICM_NODE_C6_PBUS_HPD, ICM_MSG_TELEM_T8_LIVE, &t8Snap, sizeof(t8Snap));
        }
    }

    // Drain queued packets to caller
    ShimPacket pkt{};
    uint8_t budget = 64U;
    while (budget-- > 0U && popIngressPacket(pkt)) {
        if (onLocalPacket) {
            onLocalPacket(pkt.hdr, pkt.payload, ctx);
        }
    }
}

void IcmRouter::serviceTx() {}
