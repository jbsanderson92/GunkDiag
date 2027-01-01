/*
 * GunkDiag(TM) - Internal Transport & Telemetry Protocol Definitions
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#ifndef SAAB_ICM2_SHARED_PROTOCOL_H
#define SAAB_ICM2_SHARED_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "user_config.h"

#ifndef UART_BRIDGE_BAUD
#define UART_BRIDGE_BAUD           1000000UL
#endif
#define ICM_PROTO_VERSION          0x01U
#define ICM_COBS_DELIMITER         0x00U
#define ICM_MAX_PAYLOAD_LEN        192U
#define ICM_HEADER_LEN             6U
#define ICM_CRC_LEN                1U
#define ICM_MAX_RAW_FRAME_LEN      (ICM_HEADER_LEN + ICM_MAX_PAYLOAD_LEN + ICM_CRC_LEN)
#define ICM_MAX_WIRE_FRAME_LEN     (ICM_MAX_RAW_FRAME_LEN + 2U)

#define ICM_VER_FLAGS(ver, flags)  ((uint8_t)((((ver) & 0x0FU) << 4) | ((flags) & 0x0FU)))
#define ICM_GET_VERSION(vf)        ((uint8_t)(((vf) >> 4) & 0x0FU))
#define ICM_GET_FLAGS(vf)          ((uint8_t)((vf) & 0x0FU))

enum IcmNodeId {
    ICM_NODE_S3_MASTER   = 0x00,
    ICM_NODE_C6_PBUS_HPD = 0x01,
    ICM_NODE_C6_IBUS_RTC = 0x02,
    ICM_NODE_BROADCAST   = 0xFF
};

enum IcmPktFlags {
    ICM_FLAG_NONE      = 0x00,
    ICM_FLAG_ACK_REQ   = 0x01,
    ICM_FLAG_IS_ACK    = 0x02,
    ICM_FLAG_HIGH_PRIO = 0x04,
    ICM_FLAG_RELAYED   = 0x08
};

enum IcmBusId {
    ICM_BUS_NONE         = 0x00,
    ICM_BUS_PBUS         = 0x01, // 500 kbps P-Bus
    ICM_BUS_IBUS         = 0x02, // 33.333 kbps / 83.333 kbps SW-CAN I-Bus
    ICM_BUS_SID_HPD      = 0x03, // Disabled on handheld
    ICM_BUS_VIRTUAL_OBUS = 0x04  // Disabled on handheld
};

enum IcmCanFrameFlags {
    ICM_CAN_FLAG_NONE             = 0x00,
    ICM_CAN_FLAG_SELF_TX          = 0x01,
    ICM_CAN_FLAG_SLCAN_INJ        = 0x02, // Injected from USB SLCan / Quick DTC / SaabDiagVM
    ICM_CAN_FLAG_EXT_ID           = 0x04,
    ICM_CAN_FLAG_RTR              = 0x08,
    ICM_CAN_FLAG_SYNTH_TEST       = 0x10,
    ICM_CAN_FLAG_HV_WAKE          = 0x20, // Force 12V HV Wake-Up pulse on GunkDong SW-CAN
    ICM_CAN_FLAG_TX_ACK_REQ       = 0x40, // Request ICM_MSG_CAN_TX_ACK reply echoing ticket in ts_ms
    ICM_CAN_FLAG_HV_SKIP_IF_AWAKE = 0x80  // Skip 12V HV pulse if external I-Bus RX occurred within last 500 ms
};

enum IcmPowerMode {
    ICM_PWR_SLEEP_OFF = 0x00,
    ICM_PWR_KEY_IN    = 0x01,
    ICM_PWR_LOCK_ACC  = 0x02,
    ICM_PWR_IGN_ON    = 0x03,
    ICM_PWR_RUN_CRANK = 0x04
};

enum IcmPowerFlags {
    ICM_PWR_FLG_KEY_IN        = 0x01,
    ICM_PWR_FLG_IGN_ON        = 0x02,
    ICM_PWR_FLG_ENGINE_RUN    = 0x04,
    ICM_PWR_FLG_TURTLE_ACTIVE = 0x08,
    ICM_PWR_FLG_SID_SLEEPING  = 0x10,
    ICM_PWR_FLG_COMM_MUTED_28 = 0x20
};

enum IcmDashButtonId {
    ICM_BTN_NONE_IDLE     = 0x00,
    ICM_BTN_ESP_OFF       = 0x01,
    ICM_BTN_NIGHT_PANEL   = 0x02,
    ICM_BTN_CLEAR         = 0x03,
    ICM_BTN_SERVICE_RESET = 0x04,
    ICM_BTN_CUSTOM_MENU   = 0x05,
    ICM_BTN_MORE          = 0x06,
    ICM_BTN_BRT_UP        = 0x07,
    ICM_BTN_BRT_DOWN      = 0x08,
    ICM_BTN_SELECT        = 0x09
};

enum IcmDashButtonAction {
    ICM_BTN_ACT_RELEASE         = 0x00,
    ICM_BTN_ACT_PRESS           = 0x01,
    ICM_BTN_ACT_TOGGLE          = 0x02,
    ICM_BTN_ACT_MOMENTARY_PULSE = 0x03
};

enum IcmWindowDoorNode {
    ICM_WIN_DDM  = 0x00,
    ICM_WIN_PDM  = 0x01,
    ICM_WIN_RLDM = 0x02,
    ICM_WIN_RRDM = 0x03
};

enum IcmWindowDir {
    ICM_WIN_STOP = 0x00,
    ICM_WIN_UP   = 0x01,
    ICM_WIN_DOWN = 0x02
};

enum IcmChimeType {
    ICM_CHIME_OFF          = 0x00,
    ICM_CHIME_BLINK_CLICK  = 0x01,
    ICM_CHIME_DOOR_KEY     = 0x02,
    ICM_CHIME_SPA_BEEP     = 0x03,
    ICM_CHIME_WARNING_DING = 0x04
};

enum IcmDiagCommand {
    ICM_DIAG_SCAN_ALL   = 0x01,
    ICM_DIAG_CLEAR_ALL  = 0x02,
    ICM_DIAG_READ_VIN   = 0x03,
    ICM_DIAG_T8_SEED_27 = 0x04
};

enum IcmImmoEventType {
    ICM_IMMO_EVT_T8_CHAL_480   = 0x01,
    ICM_IMMO_EVT_T8_RESP_488   = 0x02,
    ICM_IMMO_EVT_T8_SEED_27    = 0x03,
    ICM_IMMO_EVT_ICM_MARRY_040 = 0x04,
    ICM_IMMO_EVT_ICM_MARRY_045 = 0x05
};

enum IcmSidPageId {
    ICM_SID_PAGE_DTE        = 0x00,
    ICM_SID_PAGE_FUEL_AVG   = 0x01,
    ICM_SID_PAGE_AVG_SPEED  = 0x02,
    ICM_SID_PAGE_SPEED_WARN = 0x03,
    ICM_SID_PAGE_TRIP_DIST  = 0x04,
    ICM_SID_PAGE_DATE       = 0x05,
    ICM_SID_PAGE_COUNT      = 0x06
};

enum IcmHeartbeatFlags {
    ICM_HB_FLG_BUS_OK         = (1U << 0),
    ICM_HB_FLG_PEER_OK        = (1U << 1),
    ICM_HB_FLG_PERIPH_OK      = (1U << 2),
    ICM_HB_FLG_BUS_OFF        = (1U << 3),
    ICM_HB_FLG_STREAM_PBUS    = (1U << 4),
    ICM_HB_FLG_STREAM_IBUS    = (1U << 5),
    ICM_HB_FLG_FLASH_SAFE     = (1U << 6),
    ICM_HB_FLG_STREAM_RAW_CAN = (ICM_HB_FLG_STREAM_PBUS | ICM_HB_FLG_STREAM_IBUS)
};

enum IcmHbLinkFlags : uint8_t {
    ICM_HB_LINK_VALID       = (1U << 0),
    ICM_HB_LINK_EXT_SEEN    = (1U << 1),
    ICM_HB_LINK_EXT_LIVE    = (1U << 2),
    ICM_HB_LINK_TX_FAIL     = (1U << 3),
    ICM_HB_LINK_ERR_PASSIVE = (1U << 4),
    ICM_HB_LINK_BUS_OFF     = (1U << 5),
    ICM_HB_LINK_SLEEP       = (1U << 6)
};
#define ICM_LINK_LIVE_WINDOW_MS 2500UL

enum IcmBusLinkState : uint8_t {
    ICM_LINK_ST_NO_C6  = 0,
    ICM_LINK_ST_NO_BUS = 1,
    ICM_LINK_ST_LIVE   = 2,
    ICM_LINK_ST_QUIET  = 3,
    ICM_LINK_ST_NO_ACK = 4,
    ICM_LINK_ST_ERR    = 5
};

static inline uint8_t icm_compute_bus_link_state(bool c6Online, uint8_t hbStatusFlags, uint8_t linkFlags, uint8_t tec) {
    if (!c6Online) return (uint8_t)ICM_LINK_ST_NO_C6;
    if ((linkFlags & ICM_HB_LINK_VALID) == 0U) {
        if ((hbStatusFlags & ICM_HB_FLG_BUS_OFF) != 0U) return (uint8_t)ICM_LINK_ST_ERR;
        return ((hbStatusFlags & ICM_HB_FLG_BUS_OK) != 0U) ? (uint8_t)ICM_LINK_ST_LIVE : (uint8_t)ICM_LINK_ST_NO_BUS;
    }
    if (((hbStatusFlags & ICM_HB_FLG_BUS_OFF) != 0U) || ((linkFlags & ICM_HB_LINK_BUS_OFF) != 0U)) {
        return (uint8_t)ICM_LINK_ST_ERR;
    }
    if ((linkFlags & ICM_HB_LINK_EXT_LIVE) != 0U) return (uint8_t)ICM_LINK_ST_LIVE;
    if (((linkFlags & ICM_HB_LINK_TX_FAIL) != 0U) || (tec >= 128U)) return (uint8_t)ICM_LINK_ST_NO_ACK;
    if ((linkFlags & ICM_HB_LINK_EXT_SEEN) != 0U) return (uint8_t)ICM_LINK_ST_QUIET;
    return (uint8_t)ICM_LINK_ST_NO_BUS;
}

static inline const char* icm_bus_link_label(bool isPbus, uint8_t state) {
    switch (state) {
        case ICM_LINK_ST_NO_C6:  return isPbus ? "P: NO USB" : "I: NO USB";
        case ICM_LINK_ST_NO_BUS: return isPbus ? "P: NO BUS" : "I: NO BUS";
        case ICM_LINK_ST_LIVE:   return isPbus ? "P: LIVE"   : "I: LIVE";
        case ICM_LINK_ST_QUIET:  return isPbus ? "P: QUIET"  : "I: SLEEP";
        case ICM_LINK_ST_NO_ACK: return isPbus ? "P: NO ACK" : "I: NO ACK";
        case ICM_LINK_ST_ERR:    return isPbus ? "P: ERR"    : "I: ERR";
        default:                 return isPbus ? "P: ?"      : "I: ?";
    }
}

enum IcmExtTelemFlags {
    ICM_EXT_REVERSE_ACTIVE = (1U << 0),
    ICM_EXT_IAT_VALID      = (1U << 1),
    ICM_EXT_SCAN_BUSY      = (1U << 2)
};

enum IcmSidCtrlFlags {
    ICM_SID_CTRL_NONE          = 0x00,
    ICM_SID_CTRL_SLEEP_OFF     = 0x01,
    ICM_SID_CTRL_NIGHT_PANEL   = 0x02,
    ICM_SID_CTRL_CHECK_POPUP   = 0x04,
    ICM_SID_CTRL_FORCE_REINIT  = 0x08,
    ICM_SID_CTRL_RAW_TILE_MODE = 0x10,
    ICM_SID_CTRL_CLOCK_24H     = 0x20,
    ICM_SID_CTRL_ORANGE_RAW    = 0x40,
    ICM_SID_CTRL_TOOL_HOLD     = 0x80
};

enum IcmSidTransMode {
    ICM_SID_TRANS_OFF  = 0x00,
    ICM_SID_TRANS_FADE = 0x01
};

#define ICM_SID_STYLE_MASK        0x03U
#define ICM_SID_STYLE_TRANS_FADE  0x80U

enum IcmTelemStatusBits {
    ICM_TEL_LOW_FUEL       = (1U << 0),
    ICM_TEL_BRAKE          = (1U << 1),
    ICM_TEL_LEFT_BLINK     = (1U << 2),
    ICM_TEL_RIGHT_BLINK    = (1U << 3),
    ICM_TEL_COMFORT_BLINK  = (1U << 4),
    ICM_TEL_NIGHT_PANEL    = (1U << 5),
    ICM_TEL_CHMSL_ACT      = (1U << 6),
    ICM_TEL_CHMSL_ON       = (1U << 7),
    ICM_TEL_MIL_ON         = (1U << 8),
    ICM_TEL_HEADLIGHTS_ON  = (1U << 9),
    ICM_TEL_TURTLE_ACTIVE  = (1U << 10),
    ICM_TEL_SID_SLEEPING   = (1U << 11),
    ICM_TEL_IGN_ON         = (1U << 12),
    ICM_TEL_MARRIED_045    = (1U << 13),
    ICM_TEL_ESP_OFF_ACTIVE = (1U << 14),
    ICM_TEL_SERVICE_ACK    = (1U << 15)
};

enum IcmTelltaleBits : uint16_t {
    ICM_TT_CEL           = (1U << 0),
    ICM_TT_TRANS         = (1U << 1),
    ICM_TT_SRS           = (1U << 2),
    ICM_TT_OIL           = (1U << 3),
    ICM_TT_ABS           = (1U << 4),
    ICM_TT_ESP_OFF       = (1U << 5),
    ICM_TT_ESP_FAULT     = (1U << 6),
    ICM_TT_BATT_CHG      = (1U << 7),
    ICM_TT_PARK_BRAKE    = (1U << 8),
    ICM_TT_BRAKE_FLUID   = (1U << 9),
    ICM_TT_COOLANT_LOW   = (1U << 10),
    ICM_TT_COOLANT_HOT   = (1U << 11)
};

enum IcmUiBusModeFlags : uint8_t {
    ICM_UIBUS_SCREEN_AWAKE      = (1U << 0),
    ICM_UIBUS_NEED_PBUS_SUMMARY = (1U << 1),
    ICM_UIBUS_POLL_T8_CARD7     = (1U << 2),
    ICM_UIBUS_OVR_QDTC_SCR      = (1U << 4),
    ICM_UIBUS_OVR_TECH2_MODAL   = (1U << 5),
    ICM_UIBUS_OVR_FLASHER_SCR   = (1U << 6)
};

enum IcmT8LiveFlags : uint8_t {
    ICM_T8_LIVE_IGN_VALID   = (1U << 0),
    ICM_T8_LIVE_IGN_OBD_FB  = (1U << 1),
    ICM_T8_LIVE_KNK_VALID   = (1U << 2),
    ICM_T8_LIVE_KNK_UNCFG   = (1U << 3),
    ICM_T8_LIVE_MIS_VALID   = (1U << 4),
    ICM_T8_LIVE_MIS_UNCFG   = (1U << 5),
    ICM_T8_LIVE_POLL_ACTIVE = (1U << 6),
    ICM_T8_LIVE_POLL_ERR    = (1U << 7)
};

enum IcmDashFbBits {
    ICM_DFB_ESP_210_OFF    = (1U << 0),
    ICM_DFB_ESP_210_FAULT  = (1U << 1),
    ICM_DFB_SVC_REQ_ACTIVE = (1U << 2),
    ICM_DFB_SVC_DUE_440    = (1U << 3),
    ICM_DFB_UNIT_IMPERIAL  = (1U << 4),
    ICM_DFB_LOCK_DRV_FIRST = (1U << 5),
    ICM_DFB_MORE_AUX_ON    = (1U << 6),
    ICM_DFB_DOORS_LOCKED   = (1U << 7)
};

enum IcmSpecialFlags {
    ICM_SPEC_COMFORT_BLINKERS   = (1U << 0),
    ICM_SPEC_EXTRA_MASTER       = (1U << 1),
    ICM_SPEC_EXTRA_FRONT_FOG    = (1U << 2),
    ICM_SPEC_EXTRA_REAR_FOG     = (1U << 3),
    ICM_SPEC_EXTRA_REAR_BRAKE   = (1U << 4),
    ICM_SPEC_EXTRA_REAR_REVERSE = (1U << 5),
    ICM_SPEC_CHMSL_3BLINK       = (1U << 6),
    ICM_SPEC_PUSH_START         = (1U << 7)
};

enum IcmCrankAction {
    ICM_CRANK_STOP = 0x00,
    ICM_CRANK_HOLD = 0x01
};

enum IcmCrankStatusBits {
    ICM_CRANK_ST_ACTIVE   = (1U << 0),
    ICM_CRANK_ST_COOLDOWN = (1U << 1),
    ICM_CRANK_ST_IMMO_RDY = (1U << 2),
    ICM_CRANK_ST_SEEN_110 = (1U << 3)
};

enum IcmPingNodeFlags {
    ICM_PING_FLG_AUTH_OK      = (1U << 0),
    ICM_PING_FLG_PERIPH_OK    = (1U << 1),
    ICM_PING_FLG_TRICKLE_ZERO = (1U << 2),
    ICM_PING_FLG_VIN_MATCH    = (1U << 3),
    ICM_PING_FLG_BUS_OK       = (1U << 4)
};

enum IcmMsgType {
    ICM_MSG_HEARTBEAT        = 0x01,
    ICM_MSG_ACK              = 0x02,
    ICM_MSG_LOG_FLUSH        = 0x03,
    ICM_MSG_POWER_STATE      = 0x04,
    ICM_MSG_PING_REQ         = 0x05,
    ICM_MSG_PING_RESP        = 0x06,
    ICM_MSG_SYNTH_BURST_CTRL = 0x07,
    ICM_MSG_UI_BUS_MODE      = 0x08,
    ICM_MSG_BUS_DIAG         = 0x09,

    ICM_MSG_CAN_FRAME        = 0x10,
    ICM_MSG_CAN_LOG_BATCH    = 0x11,
    ICM_MSG_SLCAN_CTRL       = 0x12,
    ICM_MSG_CAN_TX_ACK       = 0x13,
    ICM_MSG_CAN_BITRATE      = 0x14,

    ICM_MSG_HPD_RAW          = 0x20,
    ICM_MSG_HPD_TEXT         = 0x21,
    ICM_MSG_HPD_ICON_BRT     = 0x22,
    ICM_MSG_HPD_STATUS       = 0x23,
    ICM_MSG_SID_CTRL         = 0x24,
    ICM_MSG_SID_CELL         = 0x25,
    ICM_MSG_SID_FB_DIRTY     = 0x26,

    ICM_MSG_RTC_STATUS       = 0x30,
    ICM_MSG_RTC_SET          = 0x31,
    ICM_MSG_MARRIAGE_SYNC    = 0x3A,

    ICM_MSG_TELEM_PBUS       = 0x40,
    ICM_MSG_TELEM_FULL       = 0x41,
    ICM_MSG_TELEM_T8_LIVE    = 0x42,
    ICM_MSG_SYS_SLEEP        = 0x45,

    ICM_MSG_ICM2_BUTTON      = 0x50,
    ICM_MSG_ICM2_CUSTOM_310  = 0x51,
    ICM_MSG_WINDOW_CTRL      = 0x52,
    ICM_MSG_CHIME_EVENT      = 0x53,
    ICM_MSG_SPECIAL_CFG      = 0x54,
    ICM_MSG_CRANK_CMD        = 0x55,

    ICM_MSG_DIAG_CMD         = 0x60,
    ICM_MSG_DIAG_DTC         = 0x61,
    ICM_MSG_DIAG_DONE        = 0x62,
    ICM_MSG_VIN              = 0x63,
    ICM_MSG_IMMO_LOG         = 0x64,
    ICM_MSG_OBUS_EVENT       = 0x65
};

#pragma pack(push, 1)

typedef struct {
    uint8_t ver_flags;
    uint8_t msg_type;
    uint8_t src_node;
    uint8_t dst_node;
    uint8_t seq;
    uint8_t payload_len;
} IcmPacketHeader;

typedef struct {
    uint32_t uptime_ms;
    uint8_t  status_flags;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t can_drops;
    uint32_t uart_drops;
    uint16_t crc_errors;
    uint8_t  twai_tx_err;
    uint8_t  twai_rx_err;
    uint8_t  link_flags;
} IcmHeartbeatPayload;

typedef struct {
    uint8_t acked_seq;
    uint8_t acked_type;
    uint8_t status;
} IcmAckPayload;

typedef struct {
    uint8_t reason;
    uint8_t reserved;
} IcmLogFlushPayload;

typedef struct {
    uint8_t power_mode;
    uint8_t key_060[3];
    uint8_t ism_090;
    uint8_t ign_140;
    uint8_t key_out_rem_sec;
    uint8_t flags;
} IcmPowerStatePayload;

typedef struct {
    uint32_t ping_seq;
    uint32_t tx_us;
} IcmPingReqPayload;

typedef struct {
    uint32_t ping_seq;
    uint32_t echo_tx_us;
    uint32_t uart_baud;
    uint8_t  node_flags;
    uint8_t  rtc_trickle_reg;
    uint16_t crc_errors;
    uint32_t uart_drops;
} IcmPingRespPayload;

typedef struct {
    uint8_t  enable;
    uint8_t  frames_per_batch;
    uint16_t interval_ms;
    uint16_t duration_ms;
    uint16_t magic;
} IcmSynthBurstCtrlPayload;

typedef struct {
    uint8_t mode_flags;
    uint8_t active_card;
    uint8_t active_scr;
    uint8_t seq;
} IcmUiBusModePayload;

typedef struct {
    uint8_t  twai_state;
    uint8_t  th8056_mode;
    uint8_t  tec;
    uint8_t  rec;
    uint32_t bus_err;
    uint32_t can_rx_frames;
    uint32_t can_tx_frames;
    uint16_t last_rx_ids[4];
    uint32_t hpd_tx_frames;
    uint32_t hpd_rx_frames;
} IcmBusDiagPayload;

typedef struct {
    uint8_t  bus_id;
    uint8_t  frame_flags;
    uint16_t can_id;
    uint32_t ts_ms;
    uint8_t  dlc;
    uint8_t  data[8];
} IcmCanFramePayload;

typedef struct {
    uint16_t dt_ms;
    uint16_t id_dlc_flags;
    uint8_t  data[8];
} IcmPackedCanRecord;

#define ICM_PACK_CAN_META(id, dlc, self_tx) \
    ((uint16_t)(((uint16_t)(id) & 0x07FFU) | (((uint16_t)(dlc) & 0x0FU) << 11) | ((self_tx) ? 0x8000U : 0U)))
#define ICM_UNPACK_CAN_ID(meta)   ((uint16_t)((meta) & 0x07FFU))
#define ICM_UNPACK_CAN_DLC(meta)  ((uint8_t)(((meta) >> 11) & 0x0FU))
#define ICM_UNPACK_SELF_TX(meta)  (((meta) & 0x8000U) != 0U)

#define ICM_CAN_BATCH_MAX_RECORDS 12U
typedef struct {
    uint8_t            bus_id;
    uint8_t            count;
    uint32_t           base_ts_ms;
    IcmPackedCanRecord records[ICM_CAN_BATCH_MAX_RECORDS];
} IcmCanLogBatchPayload;

typedef struct {
    uint8_t open;
    uint8_t bus_id;
    uint8_t timestamps;
} IcmSlcanCtrlPayload;

typedef struct {
    uint8_t  bus_id;
    uint8_t  tx_ok;
    uint16_t can_id;
    uint32_t ticket;
} IcmCanTxAckPayload;

enum IcmCanBitrateAction : uint8_t {
    ICM_BITRATE_ACT_SET     = 0x00,
    ICM_BITRATE_ACT_RESTORE = 0x01,
    ICM_BITRATE_ACT_REPLY   = 0x80
};
enum IcmCanBitrateStatus : uint8_t {
    ICM_BITRATE_ST_OK          = 0x00,
    ICM_BITRATE_ST_UNSUPPORTED = 0x01,
    ICM_BITRATE_ST_TWAI_ERR    = 0x02,
    ICM_BITRATE_ST_NOT_SAFE    = 0x03
};
typedef struct {
    uint8_t  bus_id;
    uint8_t  action;
    uint8_t  status;
    uint8_t  seq;
    uint32_t bitrate;
    uint32_t reserved;
} IcmCanBitratePayload;

typedef struct {
    uint8_t dir;
    uint8_t len;
    uint8_t raw[64];
} IcmHpdRawPayload;

typedef struct {
    uint8_t  region_id;
    uint8_t  sub_id_hi;
    uint8_t  sub_id_lo;
    uint16_t x_pos;
    uint8_t  y_pos;
    uint8_t  width;
    uint8_t  font;
    uint8_t  style;
    uint8_t  visible;
    char     text[36];
} IcmHpdTextPayload;

typedef struct {
    uint8_t icon_id;
    uint8_t icon_state;
    uint8_t green_brt;
    uint8_t amber_brt;
    uint8_t night_panel;
    uint8_t display_off;
} IcmHpdIconBrtPayload;

typedef struct {
    uint8_t link_ok;
    uint8_t wake_5v_on;
    uint8_t active_mode;
    uint8_t last_reply_cmd;
    uint8_t last_err_code;
    uint8_t tx_retries;
} IcmHpdStatusPayload;

typedef struct {
    uint8_t  mode_flags;
    uint8_t  green_brt;
    uint8_t  orange_brt;
    uint8_t  icon_id;
    uint8_t  icon_style;
    uint8_t  door_mask;
    uint8_t  active_page;
    uint8_t  warn_queue_cnt;
    uint16_t frame_gen;
} IcmSidCtrlPayload;

typedef struct {
    uint8_t  layout_id;
    uint8_t  slot_idx;
    uint16_t x_pos;
    uint8_t  y_pos;
    uint8_t  width;
    uint8_t  font;
    uint8_t  style;
    uint8_t  visible;
    uint8_t  commit_draw;
    char     text[32];
} IcmSidCellPayload;

#define ICM_SID_TILE_BATCH_MAX 2U
typedef struct {
    uint8_t panel;
    uint8_t tile_idx;
    uint8_t bits[64];
} IcmSidTile64;

typedef struct {
    uint8_t      tile_count;
    uint8_t      flags;
    IcmSidTile64 tiles[ICM_SID_TILE_BATCH_MAX];
} IcmSidFbDirtyPayload;

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  dow;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  rtc_stat;
    uint8_t  bcm_520_valid;
} IcmRtcStatusPayload;

typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  sync_bcm_0x670;
} IcmRtcSetPayload;

typedef enum : uint8_t {
    ICM_MAR_ACT_STATUS        = 0x00,
    ICM_MAR_ACT_ARM_LEARN     = 0x01,
    ICM_MAR_ACT_RESET_SAS     = 0x02,
    ICM_MAR_ACT_SET_VIN       = 0x03,
    ICM_MAR_ACT_PROPOSE_CODES = 0x04,
    ICM_MAR_ACT_FAKE_CODES    = 0x05
} IcmMarriageSyncAction;

typedef struct {
    uint8_t  action;
    uint8_t  married;
    uint16_t code_a;
    uint16_t code_b;
    char     vin[18];
} IcmMarriageSyncPayload;

typedef struct {
    uint8_t  pbus_ok;
    uint8_t  mil_on;
    uint8_t  gear_prndm;
    uint8_t  pbus_dtc_count;
    uint16_t rpm;
    uint16_t speed_kph10;
    uint8_t  boost_pct;
    uint8_t  throttle_pct;
    int16_t  coolant_c;
    int16_t  atf_c;
    uint8_t  fuel_raw_300;
    uint8_t  esp_flags;
    uint32_t pbus_drops;
    int16_t  boost_psi_x10;
    uint8_t  crank_status;
    int16_t  iat_c;
    uint8_t  ext_flags;
    uint8_t  trans_warn;
} IcmTelemPbusPayload;

typedef struct {
    uint8_t  c6_1_link_ok;
    uint8_t  pbus_ok;
    uint8_t  ibus_ok;
    uint8_t  dash_fb_flags;
    uint16_t rpm;
    uint16_t speed_kph10;
    int16_t  coolant_c;
    int16_t  ambient_c;
    int16_t  atf_c;
    int8_t   rem_fuel_pct;
    uint32_t used_fuel_ml;
    uint8_t  boost_pct;
    uint8_t  door_mask;
    uint8_t  gear_prndm;
    uint8_t  inst_brt;
    uint16_t rtc_year;
    uint8_t  rtc_month;
    uint8_t  rtc_day;
    int8_t   rtc_hour;
    int8_t   rtc_min;
    int8_t   rtc_sec;
    uint8_t  rtc_stat;
    uint16_t ign_060_word;
    uint8_t  ign_140_byte;
    uint16_t battery_mv;
    uint8_t  key_out_rem_sec;
    uint8_t  dtc_count;
    uint16_t status_bits;
    uint32_t total_drops;
    int16_t  boost_psi_x10;
    uint8_t  crank_status;
    int16_t  iat_c;
    uint8_t  ext_flags;
    uint16_t telltale_bits;
} IcmTelemFullPayload;

typedef struct {
    uint8_t  flags;
    uint8_t  last_nrc;
    int16_t  ign_deg_x10;
    uint16_t knk_cnt[4];
    uint16_t missf_cnt[4];
    uint16_t err_seq;
} IcmTelemT8LivePayload;

enum IcmSysSleepAction : uint8_t {
    ICM_SYS_WAKE        = 0x00,
    ICM_SYS_ENTER_SLEEP = 0x01,
    ICM_SYS_PBUS_QUIET  = 0x02
};

typedef struct {
    uint8_t  action;
    uint8_t  wake_source;
    uint16_t flags;
} IcmSysSleepPayload;

typedef struct {
    uint8_t  button_id;
    uint8_t  action;
    uint16_t pulse_ms;
    uint8_t  manual_dimmer;
} IcmDashButtonPayload;

typedef struct {
    uint8_t unit_cfg;
    uint8_t door_lock_mask;
    uint8_t frame_0x310[8];
} IcmCustom310Payload;

typedef struct {
    uint8_t  door_node;
    uint8_t  dir;
    uint16_t hold_ttl_ms;
} IcmWindowCtrlPayload;

typedef struct {
    uint8_t  chime_type;
    uint16_t on_duration_ms;
    uint8_t  param_b1;
    uint8_t  param_b2;
} IcmChimePayload;

typedef enum : uint8_t {
    ICM_DBG_OFF        = 0x00,
    ICM_DBG_ON_PASSIVE = 0x01,
    ICM_DBG_ON_ESP_BTN = 0x02,
    ICM_DBG_ON_FAKE    = 0x03,
    ICM_DBG_MODE_MAX   = 0x03
} IcmDebugBusMode;

typedef enum : uint8_t {
    ICM_BUSTX_VIRTUAL_OBUS    = (1U << 0),
    ICM_BUSTX_MARRIAGE_045    = (1U << 1),
    ICM_BUSTX_ICM2_PERIODIC   = (1U << 2),
    ICM_BUSTX_HV_WAKE_100     = (1U << 3),
    ICM_BUSTX_T8_CARD7_POLL   = (1U << 4),
    ICM_BUSTX_ESP_BTN_PASSIVE = (1U << 5),
    ICM_BUSTX_BLINKERS_MASTER = (1U << 6),
    ICM_BUSTX_CFG_VALID       = (1U << 7)
} IcmBusTxCfgFlags;

static inline uint8_t icm_default_bustx_for_debug(uint8_t dbgMode) {
    (void)dbgMode;
    return 0x00U;
}

#define ICM_TWAI_DIAG_LISTEN_ONLY_BIT 0x80U

#define ICM_BLINK_CNT_MASK           0x07U
#define ICM_BLINK_TAP_NORMAL_350     0x00U
#define ICM_BLINK_TAP_SHORT_250      0x08U
#define ICM_BLINK_TAP_RELAXED_450    0x10U
#define ICM_BLINK_OPT_NO_OPP_CANCEL  0x20U
#define ICM_BLINK_OPT_HIGHWAY_PLUS2  0x40U
#define ICM_BLINK_OPT_NO_HAZ_ABORT   0x80U
#define ICM_BLINK_OPT_FOG_ALL_SPEEDS 0x00U


typedef struct {
    uint8_t special_flags;
    uint8_t cfg_seq;
    uint8_t debug_mode;
    uint8_t bus_tx_flags;
    uint8_t blink_count;
} IcmSpecialCfgPayload;

typedef struct {
    uint8_t  action;
    uint8_t  hold_seq;
    uint16_t hold_ttl_ms;
} IcmCrankCmdPayload;

typedef struct {
    uint8_t cmd;
    uint8_t bus_mask;
    uint8_t status_mask;
} IcmDiagCmdPayload;

typedef struct {
    uint8_t  bus_id;
    char     ecu_tag[6];
    uint16_t req_id;
    uint16_t dtc_raw;
    uint8_t  failure_type;
    uint8_t  status;
} IcmDiagDtcPayload;

typedef struct {
    uint8_t bus_id;
    uint8_t op_result;
    uint8_t ecus_heard;
    uint8_t dtcs_found;
    uint8_t mil_active;
    uint8_t cmd;
} IcmDiagDonePayload;

typedef struct {
    char vin[18];
} IcmVinPayload;

typedef struct {
    uint8_t  event_type;
    uint8_t  bus_id;
    uint16_t can_id;
    uint8_t  sec_level;
    uint8_t  cipher_verified;
    uint8_t  seed_or_chal[8];
    uint8_t  key_or_resp[8];
    uint8_t  raw_can[8];
} IcmImmoLogPayload;

typedef struct {
    uint16_t req_id;
    uint16_t resp_id;
    uint8_t  sid;
    uint8_t  subfunc;
    uint8_t  was_rejected;
    uint8_t  nrc_code;
} IcmObusEventPayload;

#pragma pack(pop)

#ifdef __cplusplus
static_assert(sizeof(IcmPacketHeader)      == 6,   "IcmPacketHeader size mismatch");
static_assert(sizeof(IcmHeartbeatPayload)  == 26,  "IcmHeartbeatPayload size mismatch");
static_assert(sizeof(IcmAckPayload)        == 3,   "IcmAckPayload size mismatch");
static_assert(sizeof(IcmLogFlushPayload)   == 2,   "IcmLogFlushPayload size mismatch");
static_assert(sizeof(IcmPowerStatePayload) == 8,   "IcmPowerStatePayload size mismatch");
static_assert(sizeof(IcmPingReqPayload)    == 8,   "IcmPingReqPayload size mismatch");
static_assert(sizeof(IcmPingRespPayload)   == 20,  "IcmPingRespPayload size mismatch");
static_assert(sizeof(IcmSynthBurstCtrlPayload) == 8, "IcmSynthBurstCtrlPayload size mismatch");
static_assert(sizeof(IcmUiBusModePayload)  == 4,   "IcmUiBusModePayload size mismatch");
static_assert(sizeof(IcmBusDiagPayload)    == 32,  "IcmBusDiagPayload size mismatch");
static_assert(sizeof(IcmCanFramePayload)   == 17,  "IcmCanFramePayload size mismatch");
static_assert(sizeof(IcmPackedCanRecord)   == 12,  "IcmPackedCanRecord size mismatch");
static_assert(sizeof(IcmCanLogBatchPayload)== 150, "IcmCanLogBatchPayload size mismatch");
static_assert(sizeof(IcmSlcanCtrlPayload)  == 3,   "IcmSlcanCtrlPayload size mismatch");
static_assert(sizeof(IcmCanTxAckPayload)   == 8,   "IcmCanTxAckPayload size mismatch");
static_assert(sizeof(IcmCanBitratePayload) == 12,  "IcmCanBitratePayload size mismatch");
static_assert(sizeof(IcmHpdRawPayload)     == 66,  "IcmHpdRawPayload size mismatch");
static_assert(sizeof(IcmHpdTextPayload)    == 46,  "IcmHpdTextPayload size mismatch");
static_assert(sizeof(IcmHpdIconBrtPayload) == 6,   "IcmHpdIconBrtPayload size mismatch");
static_assert(sizeof(IcmHpdStatusPayload)  == 6,   "IcmHpdStatusPayload size mismatch");
static_assert(sizeof(IcmSidCtrlPayload)    == 10,  "IcmSidCtrlPayload size mismatch");
static_assert(sizeof(IcmSidCellPayload)    == 42,  "IcmSidCellPayload size mismatch");
static_assert(sizeof(IcmSidTile64)         == 66,  "IcmSidTile64 size mismatch");
static_assert(sizeof(IcmSidFbDirtyPayload) == 134, "IcmSidFbDirtyPayload size mismatch");
static_assert(sizeof(IcmRtcStatusPayload)  == 10,  "IcmRtcStatusPayload size mismatch");
static_assert(sizeof(IcmRtcSetPayload)     == 8,   "IcmRtcSetPayload size mismatch");
static_assert(sizeof(IcmMarriageSyncPayload)==24,  "IcmMarriageSyncPayload size mismatch");
static_assert(sizeof(IcmTelemPbusPayload)  == 27,  "IcmTelemPbusPayload size mismatch");
static_assert(sizeof(IcmTelemFullPayload)  == 52,  "IcmTelemFullPayload size mismatch");
static_assert(sizeof(IcmTelemT8LivePayload)== 22,  "IcmTelemT8LivePayload size mismatch");
static_assert(sizeof(IcmSysSleepPayload)   == 4,   "IcmSysSleepPayload size mismatch");
static_assert(sizeof(IcmDashButtonPayload) == 5,   "IcmDashButtonPayload size mismatch");
static_assert(sizeof(IcmCustom310Payload)  == 10,  "IcmCustom310Payload size mismatch");
static_assert(sizeof(IcmWindowCtrlPayload) == 4,   "IcmWindowCtrlPayload size mismatch");
static_assert(sizeof(IcmChimePayload)      == 5,   "IcmChimePayload size mismatch");
static_assert(sizeof(IcmSpecialCfgPayload) == 5,   "IcmSpecialCfgPayload size mismatch");
static_assert(sizeof(IcmCrankCmdPayload)   == 4,   "IcmCrankCmdPayload size mismatch");
static_assert(sizeof(IcmDiagCmdPayload)    == 3,   "IcmDiagCmdPayload size mismatch");
static_assert(sizeof(IcmDiagDtcPayload)    == 13,  "IcmDiagDtcPayload size mismatch");
static_assert(sizeof(IcmDiagDonePayload)   == 6,   "IcmDiagDonePayload size mismatch");
static_assert(sizeof(IcmVinPayload)        == 18,  "IcmVinPayload size mismatch");
static_assert(sizeof(IcmImmoLogPayload)    == 30,  "IcmImmoLogPayload size mismatch");
static_assert(sizeof(IcmObusEventPayload)  == 8,   "IcmObusEventPayload size mismatch");
#endif

static inline uint32_t icm_elapsed_ms(uint32_t now_ms, uint32_t ts_ms) {
    const int32_t diff = static_cast<int32_t>(now_ms - ts_ms);
    return (diff > 0) ? static_cast<uint32_t>(diff) : 0UL;
}

static inline uint8_t icm_crc8_j1850(const uint8_t* data, size_t len) {
    uint8_t crc = 0xFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (uint8_t b = 0; b < 8U; ++b) {
            if (crc & 0x80U) {
                crc = (uint8_t)((crc << 1) ^ 0x1DU);
            } else {
                crc <<= 1;
            }
        }
    }
    return (uint8_t)(crc ^ 0xFFU);
}

#endif // SAAB_ICM2_SHARED_PROTOCOL_H
