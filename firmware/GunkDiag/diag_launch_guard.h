/*
 * GunkDiag(TM) - Handheld Diagnostic & Flasher Launch Safety Interlocks
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Pure OBD-II diagnostic client: zero ICM2 / Virtual O-Bus head-unit spoofing.
 * Enforces parked vehicle (speed == 0), engine stopped (RPM == 0), and
 * GunkDong 10.70 V pre-flight battery voltage guard before flasher sessions.
 */
#pragma once
#ifndef GUNKDIAG_DIAG_LAUNCH_GUARD_H_
#define GUNKDIAG_DIAG_LAUNCH_GUARD_H_

#include <stdint.h>
#include "shared_state.h"
#include "gunkdong_usb_host.h"

class IcmRouter;

inline void icm2CoexistAttachRouter(IcmRouter* router, bool toolModeActive) {
    (void)router;
    (void)toolModeActive;
}

inline void icm2CoexistInitOnSdReady(IcmRouter* router, bool forceWake, bool lockSpi = true) {
    (void)router;
    (void)forceWake;
    (void)lockSpi;
}

inline void icm2CoexistTick(bool ignOrToolActive, bool lockSpi = true) {
    (void)ignOrToolActive;
    (void)lockSpi;
}

inline void icm2CoexistTeeToolIbusTx(uint16_t canId, uint8_t dlc, const uint8_t* data) {
    (void)canId;
    (void)dlc;
    (void)data;
}

inline void icm2CoexistSetSwcanHighSpeed(bool highSpeed83k) {
    (void)highSpeed83k;
}

inline bool icm2S3ResponderActive() {
    return false; // GunkDiag NEVER spoofs in-dash ICM2 or Virtual O-Bus nodes
}

inline bool icm2CheckTech2LaunchAllowed(const VehicleStateSnapshot& st, uint32_t nowMs, const char*& reasonOut) {
    const bool busLive = (st.lastTelemMs != 0U) && ((nowMs - st.lastTelemMs) < 2000UL);
    if (!busLive) {
        reasonOut = nullptr;
        return true;
    }
    if (st.speedKph10 > 0U) {
        reasonOut = "GUNK68K BLOCKED: PARK VEHICLE";
        return false;
    }
    if (st.zeroSpeedSinceMs == 0U || (nowMs - st.zeroSpeedSinceMs) < 1000UL) {
        reasonOut = "GUNK68K BLOCKED: HOLD STOP 1S";
        return false;
    }
    reasonOut = nullptr;
    return true;
}

inline bool icm2CheckFlasherLaunchAllowed(const VehicleStateSnapshot& st, uint32_t nowMs, const char*& reasonOut) {
    static char s_vbatReason[64];
    (void)nowMs;
    if (st.speedKph10 > 0U) {
        reasonOut = "FLASHER BLOCKED: CAR MOVING";
        return false;
    }
    if (st.rpm > 0U) {
        reasonOut = "FLASHER BLOCKED: ENGINE ON";
        return false;
    }
    GunkDongLiveState gd{};
    g_dongle.getLiveState(gd);
    const uint16_t effMv = (gd.vbatMv > 0U) ? gd.vbatMv : st.batteryMv;
    if (!((gd.usbAttached || gd.bleConnected) && gd.protoReady) || effMv < 6000U) {
        reasonOut = "CONNECT TO VEHICLE OBD PORT & TURN KEY ON";
        return false;
    }
    if (!g_dongle.checkFlashVoltagePreFlight(s_vbatReason, sizeof(s_vbatReason))) {
        reasonOut = s_vbatReason;
        return false;
    }
    reasonOut = nullptr;
    return true;
}

#endif // GUNKDIAG_DIAG_LAUNCH_GUARD_H_
