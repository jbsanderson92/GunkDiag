/*
 * GunkDiag(TM) - Internal NVS Security Store & On-Device PSRAM USB File Collector
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#pragma once
#ifndef GUNKDIAG_SEC_NVS_PROVISION_H_
#define GUNKDIAG_SEC_NVS_PROVISION_H_

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

bool secNvsHasStoredVault();
bool secNvsReadVaultBlob(uint8_t*& outBuf, size_t& outLen);
bool secNvsWriteVaultBlob(const uint8_t* buf, size_t len);
bool secNvsClearVaultBlob();

// Standalone USB-C virtual setup drive (ICM_BOOT_SEC_USB). Never returns.
void secUsbProvisionStandaloneRun();

#endif // GUNKDIAG_SEC_NVS_PROVISION_H_
