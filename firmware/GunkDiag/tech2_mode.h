/*
 * GunkDiag(TM) - Public DIY Stub (Tech 2 PCMCIA ROM Runner Omitted in Public DIY Build)
 */
#pragma once
#ifndef S3_MASTER_TECH2_MODE_H
#define S3_MASTER_TECH2_MODE_H

#include <stdint.h>

#define GUNKDIAG_HAS_TECH2_RUNNER 0

class IcmLinkPort;
class IcmRouter;

inline bool consumeTech2BootFlag() { return false; }
inline void requestTech2Reboot() {}
inline void tech2ModeSetup(IcmLinkPort*, IcmRouter*) {}
inline void tech2ModeLoop() {}
inline void tech2InjectLocalIbusRx(uint16_t, uint8_t, const uint8_t*) {}
inline void tech2ShowToast(const char*, const char*, uint32_t) {}

#endif // S3_MASTER_TECH2_MODE_H
