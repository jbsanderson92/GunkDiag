/*
 * GunkArcade_GPL (app1 @ 0x650000) — Minimal Boot & Display Handoff Constants
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Clean standalone header for the app1 arcade partition (zero diagnostic,
 * immobilizer, or vehicle programming definitions).
 */
#ifndef GUNKARCADE_GPL_SHARED_PROTOCOL_H
#define GUNKARCADE_GPL_SHARED_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "user_config.h"

#ifndef UART_BRIDGE_BAUD
#define UART_BRIDGE_BAUD 1000000UL
#endif

enum IcmPowerMode : uint8_t {
    ICM_PWR_SLEEP_OFF = 0x00,
    ICM_PWR_KEY_IN    = 0x01,
    ICM_PWR_LOCK_ACC  = 0x02,
    ICM_PWR_IGN_ON    = 0x03,
    ICM_PWR_RUN_CRANK = 0x04
};

#ifndef ICM_GEAR_PRNDM_PARK
#define ICM_GEAR_PRNDM_PARK 0x01U
#endif

enum IcmBusLinkState : uint8_t {
    ICM_LINK_ST_NO_C6  = 0,
    ICM_LINK_ST_NO_BUS = 1,
    ICM_LINK_ST_LIVE   = 2,
    ICM_LINK_ST_QUIET  = 3,
    ICM_LINK_ST_NO_ACK = 4,
    ICM_LINK_ST_ERR    = 5
};

#endif // GUNKARCADE_GPL_SHARED_PROTOCOL_H
