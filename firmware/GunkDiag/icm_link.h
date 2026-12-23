/*
 * GunkDiag(TM) - IcmLinkPort / IcmRouter Shim over GunkDong(TM) USB-C Host
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Bridges all ICM67 diagnostic, flasher, TCM, CIM, Tech 2, and passive gauge
 * apps directly onto GunkDong (VID 0x303A, PID 0x1001, COBS_NATIVE) while
 * enforcing zero SID-HPD output and zero ICM2 head-unit CAN spoofing.
 */
#ifndef ICM_COMMON_LINK_H
#define ICM_COMMON_LINK_H

#include <Arduino.h>
#include <HardwareSerial.h>
#include "freertos/FreeRTOS.h"
#include <stddef.h>
#include <stdint.h>

#include "user_config.h"
#include "shared_protocol.h"

class IcmLinkPort {
public:
    void begin(HardwareSerial* serial = nullptr,
               int rxPin = -1,
               int txPin = -1,
               uint32_t baud = UART_BRIDGE_BAUD,
               size_t rxBufBytes = 8192,
               size_t txBufBytes = 4096);

    void serviceTx();
    void sendSyncDelimiter();

    uint32_t rxBytes() const { return rxBytes_; }
    uint32_t baud() const { return baud_; }
    uint32_t rxPackets() const { return rxPackets_; }
    uint32_t consecValidPackets() const { return consecValidPkts_; }
    uint32_t txPackets() const { return txPackets_; }
    uint32_t crcErrors() const { return 0U; }
    uint32_t uartDrops() const { return drops_; }
    uint32_t seqDrops() const { return 0U; }
    uint32_t lastRxMs() const { return lastRxMs_; }

    void noteRx(size_t bytes);
    void noteTx();
    void noteDrop() { drops_++; }

private:
    uint32_t baud_            = UART_BRIDGE_BAUD;
    uint32_t rxBytes_         = 0;
    uint32_t rxPackets_       = 0;
    uint32_t consecValidPkts_ = 16;
    uint32_t txPackets_       = 0;
    uint32_t drops_           = 0;
    uint32_t lastRxMs_        = 0;
};

class IcmRouter {
public:
    using RxCallback = void (*)(const IcmPacketHeader& hdr, const uint8_t* payload, void* ctx);

    void init(uint8_t localNodeId, IcmLinkPort* portA, IcmLinkPort* portB = nullptr);

    bool send(uint8_t dstNode,
              uint8_t msgType,
              uint8_t flags,
              const void* payload,
              uint8_t payloadLen);

    void poll(RxCallback onLocalPacket, void* ctx);
    void serviceTx();

    uint8_t  localNodeId() const { return localNodeId_; }
    uint32_t rxBytes() const { return portA_ ? portA_->rxBytes() : 0U; }
    uint32_t crcErrors() const { return 0U; }
    uint32_t uartDrops() const { return portA_ ? portA_->uartDrops() : 0U; }
    uint32_t seqDrops() const { return 0U; }
    uint32_t rxPackets() const { return portA_ ? portA_->rxPackets() : 0U; }
    uint32_t txPackets() const { return portA_ ? portA_->txPackets() : 0U; }
    uint32_t relayedPackets() const { return 0U; }
    uint32_t lastPortARxMs() const { return portA_ ? portA_->lastRxMs() : 0U; }
    uint32_t lastPortBRxMs() const { return 0U; }
    const IcmLinkPort* portA() const { return portA_; }
    const IcmLinkPort* portB() const { return portB_; }

private:
    uint8_t      localNodeId_ = ICM_NODE_S3_MASTER;
    IcmLinkPort* portA_       = nullptr;
    IcmLinkPort* portB_       = nullptr;
};

// Injects a local packet into the active IcmRouter ingress queue (used by clean-room Quick DTC & Dongle RX)
bool icmInjectIngressPacket(uint8_t srcNode, uint8_t msgType, const void* payload, uint8_t payloadLen);

// Enables or pauses passive Trionic 8 Card-7 OBD/UDS live polling on 0x7E0/0x7E8
void icmSetCard7PollingAllowed(bool allow);

#endif // ICM_COMMON_LINK_H
