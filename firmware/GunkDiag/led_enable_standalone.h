/*
 * GunkDiag(TM) - Clean-Room Saab NG9-3 Exterior LED Enable (UEC 0x24F / REC 0x249)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Clean-room implementation over GunkDong(TM) hardware-timed ISO-TP:
 *  - Zero third-party lamp tool code
 *  - Exact ICM67 Saab Matte switch-card UI
 *  - Automatic pristine backup to /LIGHTING_BACKUPS/<VIN>_stock_lighting.bin & 1-tap restore
 *  - Trailer / Towbar Installed detection (AHM 0x25E + REC 0x45/0x46) & confirmation modal
 *  - 3-second GMLAN $AE (CPID 0x02) live lamp test watching I-Bus 0x380 exterior bulb faults
 */
#pragma once
#ifndef GUNKDIAG_LED_ENABLE_STANDALONE_H_
#define GUNKDIAG_LED_ENABLE_STANDALONE_H_

class IcmLinkPort;
class IcmRouter;

void ledEnableStandaloneRun(IcmLinkPort* port, IcmRouter* router);

#endif // GUNKDIAG_LED_ENABLE_STANDALONE_H_
