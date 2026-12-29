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

#include <stddef.h>
#include <stdint.h>

class IcmLinkPort;
class IcmRouter;

void ledEnableStandaloneRun(IcmLinkPort* port, IcmRouter* router);

// ---- In-Process Session API (PSRAM-allocated on entry, freed on exit to SCR_CAT_APPS) ----
bool        ledEnableInProcOpen();
void        ledEnableInProcClose();
bool        ledEnableInProcIsOpen();
bool        ledEnableInProcIsBusy();
bool        ledEnableInProcIsWriteActive();
uint32_t    ledEnableInProcStateSeq();

bool        ledEnableInProcIsLoaded();
bool        ledEnableInProcHasUnsavedEdits();
bool        ledEnableInProcHasStockBackup();
bool        ledEnableInProcTowbarDetected();
const char* ledEnableInProcVin();
const char* ledEnableInProcStatusText();

int         ledEnableInProcLampCount();
const char* ledEnableInProcLampLabel(int idx);
bool        ledEnableInProcLampAvailable(int idx);
bool        ledEnableInProcLampIsLed(int idx);
bool        ledEnableInProcLampChanged(int idx);
void        ledEnableInProcToggleLamp(int idx);
void        ledEnableInProcSetAllLamps(bool enableLed);

bool        ledEnableInProcRequestRead();
bool        ledEnableInProcRequestSave();
bool        ledEnableInProcRequestPreview3s();
bool        ledEnableInProcRestoreStockToEdit(char* msgOut, size_t msgCap);

#endif // GUNKDIAG_LED_ENABLE_STANDALONE_H_
