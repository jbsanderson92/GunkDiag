/*
 * GunkDiag(TM) v2.4.5 - Zero-DTC Gunk Modules, Extra Factory Options (MAUTO Shifters) & SDM 0x250 Airbag
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "gunk_v245_handheld.h"

#include "cim_12842079_gunk_patches.h"
#include "gunk_boot_crc_guard.h"
#include "gunk_fw_patches.h"
#include "gunkdong_usb_host.h"
#include "icm2_ui.h"
#include "sd_compat.h"
#include "sec_vault.h"

void icm2UiPostNonFaultToast(const char* msg);

#include <esp_heap_caps.h>
extern "C" {
#include <lgfx/utility/lgfx_miniz.h>
}

#include <cstring>
#include <vector>

namespace {

using namespace gd_studio;

struct GunkV245State {
    volatile bool busy       = false;
    bool          benchMode  = false;
    int           selMod     = 0; // 0=CIM, 1=REC, 2=UEC, 3=ACC
    bool          probed[4]  = {false, false, false, false};
    bool          online[4]  = {false, false, false, false};
    bool          gunked[4]  = {false, false, false, false};
    char          oemSw[4][18] = {"12842079AA", "12772126AE", "12783250BE", "12758248CA"};
    char          status[64] = "Ready - connect GunkDong USB-C / BLE";

    // CIM (<1s $3B F7: Steering-Wheel MAUTO Shifter Remap + TCM Sport/Winter + Comfort + No-ICM)
    uint8_t       cimUpBtn   = CIM_WBTN_SEEK_UP;
    uint8_t       cimDnBtn   = CIM_WBTN_SEEK_DN;
    uint8_t       cimMute    = CIM_MAUTO_MUTE_MGATE_AUTO;
    bool          cimComfort = true;
    uint8_t       cimFlashes = 3;
    bool          cimNoIcm   = false; // Default OFF (<1s $3B F7 toggleable, 93LC66A untouched!)
    uint8_t       cimTcmBtn  = CIM_TCM_BTN_OFF;
    bool          cimChime   = true;
    bool          tenderConfirmed = false;

    // REC (<1s $3B F7)
    bool          recStrobe  = true;
    uint8_t       recPulses  = 3;
    uint8_t       recBulb    = GUNK_BULB_HALOGEN_STOCK;
    uint8_t       recVreg    = GUNK_VREG_BULB_SAVER_12V6;

    // UEC (<1s $3B F7)
    bool          uecCorner  = true;
    bool          uecAccomp  = true;
    uint8_t       uecBulb    = GUNK_BULB_HALOGEN_STOCK;
    uint8_t       uecVreg    = GUNK_VREG_BULB_SAVER_12V6;

    // ACC (<1s $3B F7)
    bool          accStart   = true;
    uint8_t       accWinMode = 1; // 0=OFF, 1=CRACK ~10%, 2=25%
    uint8_t       accCoolC   = 55;

    // SDM 0x250 Airbag Squib Ohms & Non-Crash SRS Light State
    bool          sdmScanned = false;
    bool          sdmOnline  = false;
    uint16_t      sdmTxId    = 0x250U;
    char          sdmSwPn[18]= "--";
    bool          sdmCrashB0051 = false;
    uint8_t       sdmDtcCount   = 0;
    uint16_t      sdmDtcs[8]    = {};
    uint8_t       sdmDtcSym[8]  = {};
    float         sdmOhms[10]   = {};
    bool          sdmOhmValid[10] = {};
} s_v25;

static constexpr const char* kModShort[4] = {"03_CIM", "05_REC", "04_UEC", "16_ACC"};
static constexpr const char* kBulbNames[3] = {"HALOGEN", "SMART LED ~75mA", "FULL LED"};
static constexpr const char* kVregNames[3] = {"12.6V SAVER", "13.4V NIGHT", "100% DC"};
static constexpr const char* kTcmBtnNames[4] = {
    "OFF",
    "FOG 2X=SPORT",
    "FOG 2X=S/3X=W",
    "CRUISE S/W"
};
static constexpr const char* kSquibLabels[10] = {
    "Driver Frontal Stg1",
    "Driver Frontal Stg2",
    "Pass Frontal Stg1",
    "Pass Frontal Stg2",
    "Driver Seat Thorax",
    "Pass Seat Thorax",
    "Left Roof Curtain",
    "Right Roof Curtain",
    "Driver Pretensioner",
    "Pass Pretensioner"
};

void setStatusMsg(const char* msg) {
    strncpy(s_v25.status, msg ? msg : "", sizeof(s_v25.status) - 1U);
    s_v25.status[sizeof(s_v25.status) - 1U] = '\0';
    icm2UiMarkAllDirty();
}

void toastMsg(const char* msg) {
    setStatusMsg(msg);
    icm2UiPostNonFaultToast(msg);
}

bool unlockModule27Handheld(uint8_t bus, uint16_t txId, uint16_t rxId, uint16_t fallbackAlgo) {
    char vErr[64] = {};
    (void)secVaultEnsureLoaded(vErr, sizeof(vErr));
    uint16_t algo = secVaultLookupChannelAlgo(txId, rxId, 0x01U);
    if (algo == 0U) algo = fallbackAlgo;

    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t req10[2] = {0x10U, 0x02U};
    (void)g_dongle.transceiveHwIsotp(bus, txId, rxId, req10, 2U, rx, sizeof(rx), rxLen, 700U);

    const uint8_t reqSeed[2] = {0x27U, 0x01U};
    if (!g_dongle.transceiveHwIsotp(bus, txId, rxId, reqSeed, 2U, rx, sizeof(rx), rxLen, 900U) ||
        rxLen < 4U || rx[0] != 0x67U) {
        return false;
    }
    const uint16_t seed = (static_cast<uint16_t>(rx[2]) << 8) | rx[3];
    if (seed == 0x0000U) return true; // Already unlocked

    uint16_t key = 0;
    if (!secVaultCalcSeedKey(seed, algo, key, vErr, sizeof(vErr)) && fallbackAlgo != 0U && algo != fallbackAlgo) {
        if (!secVaultCalcSeedKey(seed, fallbackAlgo, key, vErr, sizeof(vErr))) return false;
    }
    const uint8_t reqKey[4] = {0x27U, 0x02U, static_cast<uint8_t>(key >> 8), static_cast<uint8_t>(key & 0xFFU)};
    return g_dongle.transceiveHwIsotp(bus, txId, rxId, reqKey, 4U, rx, sizeof(rx), rxLen, 900U) &&
           rxLen >= 2U && rx[0] == 0x67U;
}

bool readAsciiDid(uint8_t bus, uint16_t txId, uint8_t did, char* outBuf, size_t cap) {
    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t req[2] = {0x1AU, did};
    if (!g_dongle.transceiveHwIsotp(bus, txId, txId + 0x400U, req, 2U, rx, sizeof(rx), rxLen, 600U) ||
        rxLen < 6U || rx[0] != 0x5AU || rx[1] != did) {
        return false;
    }
    // Check numeric 4-byte BCD/U32 part number vs ASCII
    bool allPrintable = true;
    const size_t payLen = rxLen - 2U;
    for (size_t i = 0; i < payLen; ++i) {
        if (rx[2U + i] < 0x20U || rx[2U + i] > 0x7EU) { allPrintable = false; break; }
    }
    if (allPrintable && payLen >= 6U) {
        size_t w = 0;
        for (size_t i = 0; i < payLen && w + 1U < cap; ++i) {
            if (rx[2U + i] != ' ') outBuf[w++] = static_cast<char>(rx[2U + i]);
        }
        outBuf[w] = '\0';
        return w >= 4U;
    }
    if (payLen == 4U) {
        const uint32_t pn = (static_cast<uint32_t>(rx[2]) << 24) |
                            (static_cast<uint32_t>(rx[3]) << 16) |
                            (static_cast<uint32_t>(rx[4]) << 8)  | rx[5];
        if (pn >= 1000000UL && pn <= 99999999UL) {
            snprintf(outBuf, cap, "%lu", static_cast<unsigned long>(pn));
            return true;
        }
    }
    return false;
}

// Extract matching entry from /GUNKYstuff/FLASHER/<zipName> into PSRAM vector using ESP32 ROM miniz
bool extractZipEntryFromSd(const char* zipPath, const char* matchSub, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    File f = SD.open(zipPath, FILE_READ);
    if (!f) return false;
    const size_t fsz = f.size();
    if (fsz < 30U || fsz > 4UL * 1024UL * 1024UL) { f.close(); return false; }

    uint8_t* rawZip = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rawZip) { f.close(); return false; }
    const size_t got = f.read(rawZip, fsz);
    f.close();
    if (got != fsz) { heap_caps_free(rawZip); return false; }

    bool found = false;
    size_t pos = 0;
    while (pos + 30U <= fsz) {
        const uint32_t sig = static_cast<uint32_t>(rawZip[pos]) |
                             (static_cast<uint32_t>(rawZip[pos + 1]) << 8) |
                             (static_cast<uint32_t>(rawZip[pos + 2]) << 16) |
                             (static_cast<uint32_t>(rawZip[pos + 3]) << 24);
        if (sig != 0x04034B50UL) break;
        const uint16_t method  = static_cast<uint16_t>(rawZip[pos + 8])  | (static_cast<uint16_t>(rawZip[pos + 9])  << 8);
        const uint32_t compSz  = static_cast<uint32_t>(rawZip[pos + 18]) | (static_cast<uint32_t>(rawZip[pos + 19]) << 8) |
                                 (static_cast<uint32_t>(rawZip[pos + 20]) << 16) | (static_cast<uint32_t>(rawZip[pos + 21]) << 24);
        const uint32_t uncompSz= static_cast<uint32_t>(rawZip[pos + 22]) | (static_cast<uint32_t>(rawZip[pos + 23]) << 8) |
                                 (static_cast<uint32_t>(rawZip[pos + 24]) << 16) | (static_cast<uint32_t>(rawZip[pos + 25]) << 24);
        const uint16_t fnLen   = static_cast<uint16_t>(rawZip[pos + 26]) | (static_cast<uint16_t>(rawZip[pos + 27]) << 8);
        const uint16_t exLen   = static_cast<uint16_t>(rawZip[pos + 28]) | (static_cast<uint16_t>(rawZip[pos + 29]) << 8);
        const size_t dataOff   = pos + 30U + fnLen + exLen;
        if (dataOff + compSz > fsz) break;

        char nameBuf[128]{};
        const size_t copyN = (fnLen < sizeof(nameBuf) - 1U) ? fnLen : (sizeof(nameBuf) - 1U);
        memcpy(nameBuf, &rawZip[pos + 30U], copyN);
        nameBuf[copyN] = '\0';

        if (strstr(nameBuf, matchSub) != nullptr && uncompSz > 0U && uncompSz <= 512UL * 1024UL) {
            if (method == 0U && compSz == uncompSz) {
                outBytes.assign(&rawZip[dataOff], &rawZip[dataOff + uncompSz]);
                found = true;
                break;
            } else if (method == 8U) {
                outBytes.resize(uncompSz);
                const size_t dec = lgfx_tinfl_decompress_mem_to_mem(
                    outBytes.data(), uncompSz, &rawZip[dataOff], compSz, 0);
                if (dec == uncompSz) {
                    found = true;
                    break;
                }
                outBytes.clear();
            }
        }
        pos = dataOff + compSz;
    }
    heap_caps_free(rawZip);
    return found;
}

bool streamIbusGbfModule(uint16_t txId, uint16_t chunkBytes, bool postAeF0,
                         const std::vector<uint8_t>& drvGbf,
                         const std::vector<uint8_t>& appGbf) {
    const uint16_t rxId = txId + 0x400U;
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    const uint8_t f3E[8] = {0x01U, 0x3EU, 0, 0, 0, 0, 0, 0};
    const uint8_t f28[8] = {0x01U, 0x28U, 0, 0, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f3E, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(30));
    (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f28, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(80));

    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t a5Req[2] = {0xA5U, 0x01U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, txId, rxId, a5Req, 2U, rx, sizeof(rx), rxLen, 1500U) &&
        rxLen >= 1U && rx[0] == 0xE5U) {
        const uint8_t a5Go[8] = {0x02U, 0xA5U, 0x03U, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, txId, a5Go, 8U, false);
        vTaskDelay(pdMS_TO_TICKS(350));
    }

    if (!unlockModule27Handheld(GD_BUS_IBUS_SWCAN, txId, rxId, 0xFF00U)) {
        if (!unlockModule27Handheld(GD_BUS_IBUS_SWCAN, txId, rxId, 0x03FCU)) {
            const uint8_t f20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
            (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f20, 8U, false);
            return false;
        }
    }

    auto streamOne = [&](const std::vector<uint8_t>& gbf, const char* tag) -> bool {
        if (gbf.size() <= 20U) return false;
        const size_t total = gbf.size() - 20U;
        const uint8_t r34[6] = {0x34U, 0x00U,
                                static_cast<uint8_t>((total >> 24) & 0xFFU),
                                static_cast<uint8_t>((total >> 16) & 0xFFU),
                                static_cast<uint8_t>((total >> 8)  & 0xFFU),
                                static_cast<uint8_t>(total & 0xFFU)};
        if (!g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, txId, rxId, r34, 6U, rx, sizeof(rx), rxLen, 12000U) ||
            rxLen < 1U || rx[0] != 0x74U) {
            return false;
        }
        std::vector<uint8_t> pdu(2U + chunkBytes);
        size_t off = 0;
        while (off < total) {
            const size_t rem = total - off;
            const size_t n   = (rem > chunkBytes) ? chunkBytes : rem;
            const bool last  = (off + n >= total);
            pdu[0] = 0x36U;
            pdu[1] = last ? 0x80U : 0x00U;
            memcpy(&pdu[2], &gbf[20U + off], n);
            if (!g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, txId, rxId,
                                            pdu.data(), static_cast<uint16_t>(2U + n),
                                            rx, sizeof(rx), rxLen, 8000U) ||
                rxLen < 1U || rx[0] != 0x76U) {
                return false;
            }
            off += n;
            char pmsg[64];
            snprintf(pmsg, sizeof(pmsg), "%s %u%%", tag, static_cast<unsigned>((off * 100U) / total));
            setStatusMsg(pmsg);
        }
        return true;
    };

    if (!streamOne(drvGbf, "DRV") || !streamOne(appGbf, "APP")) {
        const uint8_t f20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f20, 8U, false);
        return false;
    }
    if (postAeF0) {
        const uint8_t aeF0[2] = {0xAEU, 0xF0U};
        (void)g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, txId, rxId, aeF0, 2U, rx, sizeof(rx), rxLen, 1200U);
    }
    return true;
}

bool ensureCim512BackupAndKeyGateHandheld() {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!g_dongle.isUsbConnected()) {
        toastMsg("WIRED USB-C CABLE REQUIRED FOR FLASHING");
        return false;
    }
    if (!g_dongle.isBenchOverrideEnabled() && ls.vbatMv > 0U && ls.vbatMv < 12000U) {
        toastMsg("CIM REQUIRES VBAT >= 12.0V + MAINTAINER");
        return false;
    }
    if (!s_v25.tenderConfirmed) {
        toastMsg("CONFIRM 12V BATTERY MAINTAINER ROW FIRST");
        return false;
    }

    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    char vinBuf[20]{};
    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t reqVin[2] = {0x1AU, 0x90U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqVin, 2U, rx, sizeof(rx), rxLen, 700U) &&
        rxLen >= 19U && rx[0] == 0x5AU) {
        size_t o = 0;
        for (size_t i = 2U; i < 19U && o < 17U; ++i) {
            const char c = static_cast<char>(rx[i]);
            vinBuf[o++] = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) ? c : 'X';
        }
        vinBuf[o] = '\0';
    }
    if (vinBuf[0] == '\0') {
        strncpy(vinBuf, ls.snoopedVin[0] ? ls.snoopedVin : "UNKNOWNVIN", 17U);
        vinBuf[17] = '\0';
    }

    // Valid Hitag2 Key Check before modifying 03_CIM (require authenticated key on car unless explicit bench mode)
    if (!s_v25.benchMode && !g_dongle.isBenchOverrideEnabled()) {
        const uint8_t reqKey[2] = {0x1AU, 0x45U};
        bool keyValid = false;
        if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqKey, 2U, rx, sizeof(rx), rxLen, 700U) &&
            rxLen >= 3U && rx[0] == 0x5AU) {
            keyValid = (rx[2] != 0x00U) || ls.ignKeyOn;
        } else {
            keyValid = ls.ignKeyOn;
        }
        if (!keyValid) {
            toastMsg("INSERT VALID HITAG2 KEY (IGN ON) FIRST");
            return false;
        }
    }

    // Auto-save read-only 512 B 93LC66A mirror backup to /GUNKYstuff/BACKUPS/CIM_<VIN>_93LC66A.bin if not already saved
    if (boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
        (void)SD_MMC.mkdir("/GUNKYstuff");
        (void)SD_MMC.mkdir("/GUNKYstuff/BACKUPS");
        char bakPath[96];
        snprintf(bakPath, sizeof(bakPath), "/GUNKYstuff/BACKUPS/CIM_%s_93LC66A.bin", vinBuf);
        if (!SD_MMC.exists(bakPath)) {
            setStatusMsg("Saving 512B 93LC66A backup...");
            if (unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0365U)) {
                uint8_t img512[512]{};
                bool readOk = true;
                for (uint16_t off = 0U; off < 512U; off = static_cast<uint16_t>(off + 32U)) {
                    const uint16_t addr = static_cast<uint16_t>(0x1200U + off);
                    const uint8_t req23[6] = {
                        0x23U, 0x00U,
                        static_cast<uint8_t>((addr >> 8) & 0xFFU),
                        static_cast<uint8_t>(addr & 0xFFU),
                        0x00U, 0x20U
                    };
                    if (!g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, req23, 6U, rx, sizeof(rx), rxLen, 700U) ||
                        rxLen < 33U || rx[0] != 0x63U) {
                        readOk = false;
                        break;
                    }
                    memcpy(&img512[off], &rx[1], 32U);
                }
                if (readOk) {
                    fs::File bf = SD_MMC.open(bakPath, FILE_WRITE);
                    if (bf) {
                        (void)boardHalSdWriteChunked(bf, img512, sizeof(img512));
                        bf.flush();
                        bf.close();
                    }
                }
            }
        }
    }
    return true;
}

bool flashOnePassCimHandheld() {
    if (!ensureCim512BackupAndKeyGateHandheld()) {
        return false;
    }
    std::vector<uint8_t> ldrGbf, appGbf, stock179k, patched179k;
    if ((!extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "02_MOD749", ldrGbf) &&
         !extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "MOD867", ldrGbf)) ||
        !extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_CIM_ECU6187_12842079_2006-2011.zip", "01_MOD6186", appGbf)) {
        toastMsg("MISSING CIM .ZIP IN /GUNKYstuff/FLASHER");
        return false;
    }
    uint8_t hdr20[20]{};
    bool hadHdr = false;
    std::wstring wErr;
    uint16_t crcs[3]{};
    if (!cim_patches::extractCimApp179kFromGbfOrBin(appGbf, stock179k, hdr20, hadHdr) ||
        !cim_patches::buildPatchedCim12842079(
            stock179k.data(), stock179k.size(),
            true, true, s_v25.cimFlashes, 0U, true,
            true, nullptr, patched179k, crcs, wErr,
            s_v25.cimNoIcm, false,
            s_v25.cimUpBtn, s_v25.cimDnBtn, s_v25.cimMute,
            s_v25.cimTcmBtn, s_v25.cimChime)) {
        toastMsg("CIM 3-STAGE CRC / PATCH BUILD FAILED");
        return false;
    }
    {
        char gErr[160]{};
        if (!boot_guard::verifyNoBootloaderOverlap(
                boot_guard::GUNK_GUARD_ECU_CIM, CIM_MOD749_LOADER_LOAD_ADDR, CIM_MOD749_LOADER_SIZE_BYTES,
                boot_guard::GUNK_GUARD_MODE_RAM_LOADER, gErr, sizeof(gErr)) ||
            !boot_guard::verifyNoBootloaderOverlap(
                boot_guard::GUNK_GUARD_ECU_CIM, CIM_APP_FLASH_BASE_ADDR, static_cast<uint32_t>(patched179k.size()),
                boot_guard::GUNK_GUARD_MODE_APP_PATCH, gErr, sizeof(gErr))) {
            toastMsg(gErr);
            return false;
        }
    }

    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    char livePn[20]{};
    if (!readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xCBU, livePn, sizeof(livePn)) &&
        !readAsciiDid(GD_BUS_PBUS_500K, 0x245U, 0xC1U, livePn, sizeof(livePn))) {
        toastMsg("03_CIM NO RESPONSE ON P-BUS 0x245");
        return false;
    }

    const uint8_t f28[8] = {0x01U, 0x28U, 0, 0, 0, 0, 0, 0};
    const uint8_t fA501[8] = {0x02U, 0xA5U, 0x01U, 0, 0, 0, 0, 0};
    const uint8_t fA503[8] = {0x02U, 0xA5U, 0x03U, 0, 0, 0, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, f28, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(60));
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, fA501, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(80));
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, fA503, 8U, false);
    vTaskDelay(pdMS_TO_TICKS(280));

    if (!unlockModule27Handheld(GD_BUS_PBUS_500K, 0x245U, 0x645U, 0x0345U)) {
        const uint8_t f20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, f20, 8U, false);
        toastMsg("03_CIM $27 UNLOCK FAILED");
        return false;
    }

    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    // Stream MOD867 RAM flash driver then 179,712 B @ 0x0D0000
    if (ldrGbf.size() > 26U) {
        const size_t pay = ldrGbf.size() - 20U;
        const uint8_t r34L[6] = {0x34U, 0x00U,
                                 static_cast<uint8_t>((pay >> 24) & 0xFFU),
                                 static_cast<uint8_t>((pay >> 16) & 0xFFU),
                                 static_cast<uint8_t>((pay >> 8)  & 0xFFU),
                                 static_cast<uint8_t>(pay & 0xFFU)};
        if (g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, r34L, 6U, rx, sizeof(rx), rxLen, 6000U) &&
            rxLen >= 1U && rx[0] == 0x74U) {
            std::vector<uint8_t> pdu(258U);
            size_t off = 0;
            while (off < pay) {
                const size_t n = ((pay - off) > 240U) ? 240U : (pay - off);
                pdu[0] = 0x36U;
                pdu[1] = (off + n >= pay) ? 0x80U : 0x00U;
                memcpy(&pdu[2], &ldrGbf[20U + off], n);
                if (!g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, pdu.data(), static_cast<uint16_t>(2U + n), rx, sizeof(rx), rxLen, 5000U) ||
                    rxLen < 1U || rx[0] != 0x76U) break;
                off += n;
            }
            vTaskDelay(pdMS_TO_TICKS(180));
        }
    }

    const uint32_t appLen = static_cast<uint32_t>(patched179k.size());
    const uint8_t r34A[10] = {0x34U, 0x00U,
                              0x00U, 0x0DU, 0x00U, 0x00U,
                              static_cast<uint8_t>((appLen >> 24) & 0xFFU),
                              static_cast<uint8_t>((appLen >> 16) & 0xFFU),
                              static_cast<uint8_t>((appLen >> 8)  & 0xFFU),
                              static_cast<uint8_t>(appLen & 0xFFU)};
    bool r34Ok = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, r34A, 10U, rx, sizeof(rx), rxLen, 15000U) &&
                 rxLen >= 1U && rx[0] == 0x74U;
    if (!r34Ok) {
        const uint8_t r34S[6] = {0x34U, 0x00U,
                                 static_cast<uint8_t>((appLen >> 24) & 0xFFU),
                                 static_cast<uint8_t>((appLen >> 16) & 0xFFU),
                                 static_cast<uint8_t>((appLen >> 8)  & 0xFFU),
                                 static_cast<uint8_t>(appLen & 0xFFU)};
        r34Ok = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, r34S, 6U, rx, sizeof(rx), rxLen, 15000U) &&
                rxLen >= 1U && rx[0] == 0x74U;
    }
    if (!r34Ok) {
        const uint8_t f20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, f20, 8U, false);
        toastMsg("03_CIM $34 ERASE REJECTED");
        return false;
    }

    uint8_t blkPdu[262]{};
    size_t off = 0;
    while (off < patched179k.size()) {
        const size_t n = ((patched179k.size() - off) > 256U) ? 256U : (patched179k.size() - off);
        const bool last = (off + n >= patched179k.size());
        blkPdu[0] = 0x36U;
        blkPdu[1] = last ? 0x80U : 0x00U;
        memcpy(&blkPdu[2], &patched179k[off], n);
        bool ok = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                             blkPdu, static_cast<uint16_t>(2U + n),
                                             rx, sizeof(rx), rxLen, 6000U) &&
                  rxLen >= 1U && rx[0] == 0x76U;
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(80));
            ok = g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U,
                                            blkPdu, static_cast<uint16_t>(2U + n),
                                            rx, sizeof(rx), rxLen, 6000U) &&
                 rxLen >= 1U && rx[0] == 0x76U;
        }
        if (!ok) {
            toastMsg("03_CIM $36 BLOCK WRITE FAILED");
            return false;
        }
        off += n;
        if ((off & 0x1FFFU) == 0U || last) {
            char pmsg[48];
            snprintf(pmsg, sizeof(pmsg), "03_CIM %u%%", static_cast<unsigned>((off * 100U) / patched179k.size()));
            setStatusMsg(pmsg);
        }
    }
    // Stage C: Verify M16C bootloader GMLAN $A2 (ReportProgrammingState == 0xE2 0x00) BEFORE $20 reboot!
    const uint8_t reqA2[1] = {0xA2U};
    if (!g_dongle.transceiveHwIsotp(GD_BUS_PBUS_500K, 0x245U, 0x645U, reqA2, 1U, rx, sizeof(rx), rxLen, 1200U) ||
        !boot_guard::verifyStageCGmlanA2(rx, rxLen)) {
        toastMsg("STAGE-C $A2 CHECK FAILED BEFORE $20!");
        return false;
    }
    return true;
}

bool flashOnePassModuleByIndex(int modIdx) {
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (!g_dongle.isUsbConnected()) {
        toastMsg("WIRED USB-C CABLE REQUIRED FOR FLASHING - Bluetooth is for Diagnostics, Gauges & <1s Option Toggles only");
        return false;
    }
    if (!s_v25.tenderConfirmed) {
        toastMsg("CONFIRM 12V MAINTAINER & PRE-CAR GATE FIRST");
        return false;
    }
    if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
        toastMsg("ENGINE MUST BE OFF (RPM == 0)");
        return false;
    }
    char verr[64]{};
    if (!g_dongle.checkFlashVoltagePreFlight(verr, sizeof(verr))) {
        toastMsg(verr[0] ? verr : "BATTERY < 11.8V - CONNECT CHARGER");
        return false;
    }

    (void)g_dongle.setDiagLock(true, true);
    bool ok = false;
    if (modIdx == 0) {
        ok = flashOnePassCimHandheld();
    } else if (modIdx == 1) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "02_MOD", drv) &&
            extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_REC_ECU4759_12772126_2004-2011.zip", "01_MOD", rawApp) &&
            gunk_fw::buildPatchedRec12772126Ae(
                rawApp, false,
                gunk_fw::makeRecOptionBlock(s_v25.recStrobe, s_v25.recPulses, 0U, 6U,
                                            s_v25.recBulb, s_v25.recBulb, s_v25.recVreg),
                modApp, wErr)) {
            ok = streamIbusGbfModule(0x249U, 240U, true, drv, modApp);
        } else {
            toastMsg("MISSING REC .ZIP IN /GUNKYstuff/FLASHER");
        }
    } else if (modIdx == 2) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "02_MOD", drv) &&
            extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_UEC_ECU5401_12783250_2006-2011.zip", "01_MOD", rawApp) &&
            gunk_fw::buildPatchedUec12783250Be(
                rawApp, false,
                gunk_fw::makeUecOptionBlock(s_v25.uecCorner, 28U, s_v25.uecAccomp, 25U, true,
                                            s_v25.uecBulb, s_v25.uecBulb, s_v25.uecBulb, s_v25.uecVreg),
                modApp, wErr)) {
            ok = streamIbusGbfModule(0x24FU, 240U, true, drv, modApp);
        } else {
            toastMsg("MISSING UEC .ZIP IN /GUNKYstuff/FLASHER");
        }
    } else if (modIdx == 3) {
        std::vector<uint8_t> drv, rawApp, modApp;
        std::wstring wErr;
        if (extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "02_MOD", drv) &&
            extractZipEntryFromSd("/GUNKYstuff/FLASHER/SAAB_ACC_ECU1526_12758248_2003-2006.zip", "12758248CA", rawApp) &&
            gunk_fw::buildPatchedAcc12758248Ca(
                rawApp, false,
                gunk_fw::makeAccOptionBlock(s_v25.accStart, s_v25.accWinMode, 0x03U, s_v25.accCoolC, true),
                modApp, wErr)) {
            ok = streamIbusGbfModule(0x245U, 512U, false, drv, modApp);
        } else {
            toastMsg("MISSING ACC .ZIP IN /GUNKYstuff/FLASHER");
        }
    }
    (void)g_dongle.setDiagLock(false, false);

    if (ok) {
        s_v25.gunked[modIdx] = true;
        gunkV245SweepPostFlashTransientUCodes(1500U);
        char done[56];
        snprintf(done, sizeof(done), "%s GUNK v2.5 + U-CODES CLEARED", kModShort[modIdx]);
        toastMsg(done);
    }
    return ok;
}

void runAsyncJob(void (*fn)(int), int arg) {
    if (s_v25.busy) {
        toastMsg("BUSY - OPERATION IN PROGRESS");
        return;
    }
    struct JobCtx { void (*fn)(int); int arg; };
    auto* ctx = new JobCtx{fn, arg};
    s_v25.busy = true;
    xTaskCreatePinnedToCore(
        [](void* p) {
            auto* c = static_cast<JobCtx*>(p);
            c->fn(c->arg);
            delete c;
            s_v25.busy = false;
            icm2UiMarkAllDirty();
            vTaskDelete(nullptr);
        },
        "Task_GunkV245", 10240, ctx, 4, nullptr, 0);
}

void jobCheckCarModules(int) {
    if (!g_dongle.isConnected()) {
        toastMsg("CONNECT GUNKDONG FIRST");
        return;
    }
    setStatusMsg("PROBING CIM / REC / UEC / ACC...");
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    const uint8_t buses[4] = {GD_BUS_PBUS_500K, GD_BUS_IBUS_SWCAN, GD_BUS_IBUS_SWCAN, GD_BUS_IBUS_SWCAN};
    const uint16_t txs[4]  = {0x245U, 0x249U, 0x24FU, 0x245U};
    const uint8_t reqF7[2] = {0x1AU, kGunkOptDid};
    uint8_t rx[32]{};
    uint16_t rxLen = 0;
    int gunkCnt = 0;

    for (int i = 0; i < 4; ++i) {
        char pn[18]{};
        const bool gotPn = readAsciiDid(buses[i], txs[i], 0xC1U, pn, sizeof(pn)) ||
                           readAsciiDid(buses[i], txs[i], 0xCBU, pn, sizeof(pn));
        GunkModOptionBlock blk{};
        const bool hasF7 = g_dongle.transceiveHwIsotp(buses[i], txs[i], txs[i] + 0x400U,
                                                      reqF7, 2U, rx, sizeof(rx), rxLen, 700U) &&
                           rxLen >= 18U && rx[0] == 0x5AU && rx[1] == kGunkOptDid &&
                           validateGunkOptionBlock(&rx[2], 16U, &blk);
        s_v25.probed[i] = true;
        s_v25.online[i] = gotPn || hasF7;
        s_v25.gunked[i] = hasF7;
        if (gotPn) strncpy(s_v25.oemSw[i], pn, sizeof(s_v25.oemSw[i]) - 1U);
        if (hasF7) gunkCnt++;
    }
    char msg[56];
    snprintf(msg, sizeof(msg), "SCAN DONE: %d/4 GUNK v2.5", gunkCnt);
    toastMsg(msg);
}

void jobFlashModuleOrAll(int arg) {
    if (arg < 0) {
        int done = 0;
        for (int i = 0; i < 4; ++i) {
            if (!s_v25.gunked[i] && flashOnePassModuleByIndex(i)) done++;
        }
        char msg[56];
        snprintf(msg, sizeof(msg), "BATCH DONE: %d MODULE(S) GUNKED", done);
        toastMsg(msg);
    } else {
        (void)flashOnePassModuleByIndex(arg);
    }
}

void jobBindLiveWheelBtn(int isUp) {
    if (!g_dongle.isConnected()) {
        toastMsg("CONNECT GUNKDONG FIRST");
        return;
    }
    setStatusMsg(isUp ? "PRESS WHEEL BTN FOR UP (+)..." : "PRESS WHEEL BTN FOR DOWN (-)...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    g_dongle.clearSniffer();

    uint8_t gotBtn = CIM_WBTN_OFF;
    GunkSnifferLine lines[24]{};
    for (int t = 0; t < 80 && gotBtn == CIM_WBTN_OFF; ++t) {
        vTaskDelay(pdMS_TO_TICKS(75));
        const size_t n = g_dongle.copySnifferLines(lines, 24U, GD_BUS_IBUS_SWCAN);
        for (size_t i = 0; i < n; ++i) {
            if (lines[i].id == 0x290UL && lines[i].dlc >= 4U) {
                const uint8_t b = decodeCimWheelBtnFrom290(lines[i].data, lines[i].dlc);
                if (b != CIM_WBTN_OFF) { gotBtn = b; break; }
            }
        }
    }
    if (gotBtn == CIM_WBTN_OFF) {
        toastMsg("NO 0x290 WHEEL PRESS DETECTED");
        return;
    }
    const uint8_t other = isUp ? s_v25.cimDnBtn : s_v25.cimUpBtn;
    if (gotBtn == other) {
        toastMsg("REJECTED: UP != DOWN ENFORCED");
        return;
    }
    if (isUp) s_v25.cimUpBtn = gotBtn;
    else      s_v25.cimDnBtn = gotBtn;

    char msg[56];
    snprintf(msg, sizeof(msg), "BOUND %s -> %s", isUp ? "UP(+)" : "DN(-)", cimWheelBtnLabelA(gotBtn));
    toastMsg(msg);
}

void jobReadOrWriteF7(int writeMode) {
    if (!g_dongle.isConnected()) {
        toastMsg("CONNECT GUNKDONG FIRST");
        return;
    }
    const int m = s_v25.selMod;
    const uint8_t bus = (m == 0) ? GD_BUS_PBUS_500K : GD_BUS_IBUS_SWCAN;
    const uint16_t tx = (m == 0) ? 0x245U : ((m == 1) ? 0x249U : ((m == 2) ? 0x24FU : 0x245U));
    const uint16_t rxId = tx + 0x400U;

    if (bus == GD_BUS_PBUS_500K) {
        (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    } else {
        (void)g_dongle.pulseHvwu(160U);
        (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);
    }

    uint8_t rx[32]{};
    uint16_t rxLen = 0;
    if (!writeMode) {
        const uint8_t reqF7[2] = {0x1AU, kGunkOptDid};
        GunkModOptionBlock blk{};
        if (!g_dongle.transceiveHwIsotp(bus, tx, rxId, reqF7, 2U, rx, sizeof(rx), rxLen, 800U) ||
            rxLen < 18U || rx[0] != 0x5AU || !validateGunkOptionBlock(&rx[2], 16U, &blk)) {
            toastMsg("NOT GUNKED - GUNK MODULE FIRST");
            return;
        }
        s_v25.gunked[m] = true;
        if (m == 0) {
            s_v25.cimComfort = (blk.mod_id_en & 0x80U) != 0U;
            if (blk.param0 >= 3U && blk.param0 <= 7U) s_v25.cimFlashes = blk.param0;
            s_v25.cimNoIcm   = (blk.param3 & 0x01U) != 0U;
            s_v25.cimChime   = (blk.param3 & 0x04U) != 0U;
            s_v25.cimUpBtn   = blk.param4;
            if (blk.param5 == 0U || blk.param5 != s_v25.cimUpBtn) s_v25.cimDnBtn = blk.param5;
            s_v25.cimMute    = (blk.param6 != 0U) ? CIM_MAUTO_MUTE_ALWAYS : CIM_MAUTO_MUTE_MGATE_AUTO;
            if (blk.param7 <= 3U) s_v25.cimTcmBtn = blk.param7;
        } else if (m == 1) {
            s_v25.recStrobe  = (blk.flags & 0x01U) != 0U;
            if (blk.param0 >= 2U && blk.param0 <= 5U) s_v25.recPulses = blk.param0;
            if (blk.param4 <= 2U) s_v25.recBulb = blk.param4;
            if (blk.param6 <= 2U) s_v25.recVreg = blk.param6;
        } else if (m == 2) {
            s_v25.uecCorner  = (blk.flags & 0x01U) != 0U;
            s_v25.uecAccomp  = (blk.flags & 0x02U) != 0U;
            if (blk.param4 <= 2U) s_v25.uecBulb = blk.param4;
            if (blk.param6 <= 2U) s_v25.uecVreg = blk.param6;
        } else {
            s_v25.accStart   = (blk.flags & 0x01U) != 0U;
            if (blk.param2 <= 2U) s_v25.accWinMode = blk.param2;
            if (blk.param4 >= 35U && blk.param4 <= 90U) s_v25.accCoolC = blk.param4;
        }
        toastMsg("READ $1A F7 OPTIONS OK");
        return;
    }

    if (m == 0 && s_v25.cimUpBtn != 0U && s_v25.cimUpBtn == s_v25.cimDnBtn) {
        toastMsg("UP & DOWN MUST BE DISTINCT");
        return;
    }
    GunkModOptionBlock blk{};
    if (m == 0) {
        blk = makeDefaultCimOptionBlock(s_v25.cimComfort, s_v25.cimFlashes, 0U, true, true,
                                        s_v25.cimUpBtn, s_v25.cimDnBtn, s_v25.cimMute,
                                        s_v25.cimNoIcm, false, s_v25.cimTcmBtn, s_v25.cimChime);
    } else if (m == 1) {
        blk = gunk_fw::makeRecOptionBlock(s_v25.recStrobe, s_v25.recPulses, 0U, 6U,
                                          s_v25.recBulb, s_v25.recBulb, s_v25.recVreg);
    } else if (m == 2) {
        blk = gunk_fw::makeUecOptionBlock(s_v25.uecCorner, 28U, s_v25.uecAccomp, 25U, true,
                                          s_v25.uecBulb, s_v25.uecBulb, s_v25.uecBulb, s_v25.uecVreg);
    } else {
        blk = gunk_fw::makeAccOptionBlock(s_v25.accStart, s_v25.accWinMode, 0x03U, s_v25.accCoolC, true);
    }

    const uint32_t t0 = millis();
    if (!unlockModule27Handheld(bus, tx, rxId, (m == 0) ? 0x0345U : 0xFF00U)) {
        toastMsg("$27 SECURITY UNLOCK FAILED");
        return;
    }
    uint8_t req3B[18]{};
    req3B[0] = 0x3BU;
    req3B[1] = kGunkOptDid;
    memcpy(&req3B[2], &blk, 16U);
    if (g_dongle.transceiveHwIsotp(bus, tx, rxId, req3B, 18U, rx, sizeof(rx), rxLen, 900U) &&
        rxLen >= 2U && rx[0] == 0x7BU) {
        s_v25.gunked[m] = true;
        char ok[56];
        snprintf(ok, sizeof(ok), "APPLIED $3B F7 IN %lu ms", static_cast<unsigned long>(millis() - t0));
        toastMsg(ok);
    } else {
        toastMsg("$3B F7 REJECTED - GUNK FIRST");
    }
}

void jobSdmAirbagReadOrClear(int doClear) {
    if (!g_dongle.isConnected()) {
        toastMsg("CONNECT GUNKDONG FIRST");
        return;
    }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (doClear) {
        if (s_v25.sdmCrashB0051) {
            toastMsg("BLOCKED: B0051 CRASH LATCHED!");
            return;
        }
        if (ls.liveRpm > 0U) {
            toastMsg("BLOCKED: STOP ENGINE (RPM==0)");
            return;
        }
        if (!ls.ignKeyOn && !g_dongle.isBenchOverrideEnabled()) {
            toastMsg("TURN IGNITION ON (RPM==0)");
            return;
        }
    }

    setStatusMsg(doClear ? "CLEARING NON-CRASH SRS..." : "READING SDM 0x250 OHMS...");
    (void)g_dongle.pulseHvwu(160U);
    (void)g_dongle.configureCanBus(GD_BUS_IBUS_SWCAN, 33333UL, true, false, true);

    const uint16_t kSdmTxs[3] = {0x250U, 0x24CU, 0x257U};
    uint16_t activeTx = 0;
    for (uint16_t cand : kSdmTxs) {
        if (readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xC1U, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn)) ||
            readAsciiDid(GD_BUS_IBUS_SWCAN, cand, 0xCBU, s_v25.sdmSwPn, sizeof(s_v25.sdmSwPn))) {
            activeTx = cand;
            break;
        }
    }
    if (activeTx == 0U) {
        s_v25.sdmScanned = true;
        s_v25.sdmOnline  = false;
        toastMsg("SDM 0x250 OFFLINE - CHECK KEY ON");
        return;
    }
    s_v25.sdmOnline = true;
    s_v25.sdmTxId   = activeTx;

    uint8_t rx[128]{};
    uint16_t rxLen = 0;
    if (doClear) {
        const uint8_t r14[1] = {0x14U};
        (void)g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, r14, 1U, rx, sizeof(rx), rxLen, 900U);
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    // Read $A9 81 10 / $18 00 FF 00 DTCs & inspect for B0051..B0053 crash deployment latch
    s_v25.sdmDtcCount   = 0;
    s_v25.sdmCrashB0051 = false;
    const uint8_t req18[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, req18, 4U, rx, sizeof(rx), rxLen, 800U) &&
        rxLen >= 2U && rx[0] == 0x58U) {
        const uint8_t cnt = rx[1];
        for (uint8_t i = 0; i < cnt && (2U + i * 3U + 2U) < rxLen && s_v25.sdmDtcCount < 8U; ++i) {
            const uint16_t raw = (static_cast<uint16_t>(rx[2U + i * 3U]) << 8) | rx[3U + i * 3U];
            if (raw == 0U) continue;
            s_v25.sdmDtcs[s_v25.sdmDtcCount]   = raw;
            s_v25.sdmDtcSym[s_v25.sdmDtcCount] = rx[4U + i * 3U];
            s_v25.sdmDtcCount++;
            if (raw == 0x8051U || raw == 0x8052U || raw == 0x8053U) {
                s_v25.sdmCrashB0051 = true;
            }
        }
    }

    // Read live squib loop resistances ($21 01 / $22 25 01..0A, 0.1 Ohm / 0.05 Ohm scaling)
    memset(s_v25.sdmOhmValid, 0, sizeof(s_v25.sdmOhmValid));
    const uint8_t req21[2] = {0x21U, 0x01U};
    if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, req21, 2U, rx, sizeof(rx), rxLen, 750U) &&
        rxLen >= 12U && rx[0] == 0x61U) {
        for (int s = 0; s < 10 && (2 + s) < (int)rxLen; ++s) {
            const uint8_t v = rx[2 + s];
            if (v > 0U && v < 0xFEU) {
                s_v25.sdmOhms[s]     = static_cast<float>(v) * 0.10f;
                s_v25.sdmOhmValid[s] = true;
            }
        }
    } else {
        for (int s = 0; s < 10; ++s) {
            const uint8_t r22[3] = {0x22U, 0x25U, static_cast<uint8_t>(0x01U + s)};
            if (g_dongle.transceiveHwIsotp(GD_BUS_IBUS_SWCAN, activeTx, activeTx + 0x400U, r22, 3U, rx, sizeof(rx), rxLen, 350U) &&
                rxLen >= 4U && rx[0] == 0x62U && rx[3] > 0U && rx[3] < 0xFEU) {
                s_v25.sdmOhms[s]     = static_cast<float>(rx[3]) * 0.10f;
                s_v25.sdmOhmValid[s] = true;
            }
        }
    }

    s_v25.sdmScanned = true;
    if (s_v25.sdmCrashB0051) {
        toastMsg("B0051 CRASH LATCHED - NO CLEAR!");
    } else if (doClear && s_v25.sdmDtcCount == 0U) {
        toastMsg("SRS LIGHT CLEARED (0 DTCs)");
    } else {
        char msg[56];
        snprintf(msg, sizeof(msg), "SDM 0x%03X: %u DTC(s) READ", activeTx, s_v25.sdmDtcCount);
        toastMsg(msg);
    }
}

uint8_t stepDistinctWheelBtn(uint8_t cur, uint8_t avoid) {
    size_t curIdx = 0;
    for (size_t i = 0; i < 13U; ++i) {
        if (kGunkWheelBtnChoices[i].id == cur) { curIdx = i; break; }
    }
    for (size_t step = 1; step <= 13U; ++step) {
        const uint8_t cand = kGunkWheelBtnChoices[(curIdx + step) % 13U].id;
        if (cand == CIM_WBTN_OFF || cand != avoid) return cand;
    }
    return CIM_WBTN_OFF;
}

} // namespace

void gunkV245SweepPostFlashTransientUCodes(uint32_t settleMs) {
    if (!g_dongle.isConnected()) return;
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U) return;

    const uint8_t f20[8] = {0x01U, 0x20U, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x101UL, f20, 8U, false);
        (void)g_dongle.sendRawCan(GD_BUS_IBUS_SWCAN, 0x101UL, f20, 8U, false);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    vTaskDelay(pdMS_TO_TICKS(settleMs));

    struct Neighbor { uint8_t bus; uint16_t tx; };
    static constexpr Neighbor kNeighbors[] = {
        {GD_BUS_PBUS_500K,  0x7E0U}, {GD_BUS_PBUS_500K,  0x7E1U},
        {GD_BUS_PBUS_500K,  0x243U}, {GD_BUS_PBUS_500K,  0x244U},
        {GD_BUS_PBUS_500K,  0x245U}, {GD_BUS_IBUS_SWCAN, 0x242U},
        {GD_BUS_IBUS_SWCAN, 0x245U}, {GD_BUS_IBUS_SWCAN, 0x246U},
        {GD_BUS_IBUS_SWCAN, 0x247U}, {GD_BUS_IBUS_SWCAN, 0x249U},
        {GD_BUS_IBUS_SWCAN, 0x24FU},
    };
    uint8_t rx[64]{};
    uint16_t rxLen = 0;
    const uint8_t req18[4] = {0x18U, 0x00U, 0xFFU, 0x00U};
    const uint8_t clr14[1] = {0x14U};

    for (const auto& nb : kNeighbors) {
        const uint16_t rxId = (nb.tx >= 0x7E0U) ? (nb.tx + 8U) : (nb.tx + 0x400U);
        if (!g_dongle.transceiveHwIsotp(nb.bus, nb.tx, rxId, req18, 4U, rx, sizeof(rx), rxLen, 320U) ||
            rxLen < 5U || rx[0] != 0x58U || rx[1] == 0U) {
            continue;
        }
        bool onlyTransientU = true;
        for (uint8_t i = 0; i < rx[1] && (2U + i * 3U + 1U) < rxLen; ++i) {
            const uint16_t code = (static_cast<uint16_t>(rx[2U + i * 3U]) << 8) | rx[3U + i * 3U];
            if (code != 0U && !(code >= 0xC105U && code <= 0xC14FU)) {
                onlyTransientU = false;
                break;
            }
        }
        if (onlyTransientU) {
            (void)g_dongle.transceiveHwIsotp(nb.bus, nb.tx, rxId, clr14, 1U, rx, sizeof(rx), rxLen, 450U);
        }
    }
}

bool gunkV245IsWorkerBusy() { return s_v25.busy; }
const char* gunkV245StatusLine() { return s_v25.status; }

void jobTestMiuSportWinterCluster(int arg) {
    (void)arg;
    if (!g_dongle.isConnected()) {
        toastMsg("CONNECT GUNKDONG FIRST");
        return;
    }
    GunkDongLiveState ls{};
    g_dongle.getLiveState(ls);
    if (ls.liveRpm > 0U || ls.liveSpeedKph10 > 0U) {
        toastMsg("STOP ENGINE (RPM == 0) FOR CLUSTER TEST");
        return;
    }
    (void)g_dongle.configureCanBus(GD_BUS_PBUS_500K, 500000UL, true, false, true);
    // 1. Pulse PyGhidra-verified SPORT mode (0x380 b1=0x04, b5=0x01 + 0x388 b3=0x80; 0x2F0 untouched!)
    setStatusMsg("Testing MIU SPORT indicator...");
    const uint8_t f380Sport[8]  = {0x01U, 0x04U, 0, 0, 0, 0x01U, 0, 0};
    const uint8_t f388Sport[6]  = {0, 0, 0, 0x80U, 0, 0};
    for (int i = 0; i < 8; ++i) {
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x380UL, f380Sport, 8U, false);
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x388UL, f388Sport, 6U, false);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    // 2. Pulse PyGhidra-verified WINTER mode (0x380 b1=0x02, b5=0x01 + 0x388 b5=0x08; 0x2F0 untouched!)
    setStatusMsg("Testing MIU WINTER indicator...");
    const uint8_t f380Wint[8]   = {0x01U, 0x02U, 0, 0, 0, 0x01U, 0, 0};
    const uint8_t f388Wint[6]   = {0, 0, 0, 0, 0, 0x08U};
    for (int i = 0; i < 8; ++i) {
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x380UL, f380Wint, 8U, false);
        (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x388UL, f388Wint, 6U, false);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    const uint8_t f380Clr[8] = {0x01U, 0x00U, 0, 0, 0, 0x01U, 0, 0};
    (void)g_dongle.sendRawCan(GD_BUS_PBUS_500K, 0x380UL, f380Clr, 8U, false);
    toastMsg("SPORT + WINTER CLUSTER PULSE DONE");
}

int gunkV245BuildModulesRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    auto push = [&](const char* lbl, const char* val, bool act, bool info = false) {
        if (n >= maxRows) return;
        if (outRows) {
            strncpy(outRows[n].label, lbl, sizeof(outRows[n].label) - 1U);
            outRows[n].label[sizeof(outRows[n].label) - 1U] = '\0';
            strncpy(outRows[n].value, val, sizeof(outRows[n].value) - 1U);
            outRows[n].value[sizeof(outRows[n].value) - 1U] = '\0';
            outRows[n].isAction   = act;
            outRows[n].isInfoOnly = info;
        }
        n++;
    };

    push("PRE-CAR BUILD: Live Re-Test Req", g_dongle.isUsbConnected() ? "USB OK" : "USB REQ", false, true);
    push("12.5-14.2V Maintainer + Backup", s_v25.tenderConfirmed ? "ARMED" : "TAP ARM", true);
    push("Check Car & Module Status", s_v25.busy ? "BUSY" : "SCAN", true);
    push("Gunk All Un-Gunked Modules", "1-PASS", true);
    for (int i = 0; i < 4; ++i) {
        char lbl[40], val[28];
        snprintf(lbl, sizeof(lbl), "Gunk %s (%s)", kModShort[i], s_v25.oemSw[i]);
        snprintf(val, sizeof(val), "%s", s_v25.gunked[i] ? "GUNK v2.6" : "STOCK");
        push(lbl, val, true);
    }
    push("Status", s_v25.status, false, true);
    return n;
}

void gunkV245ActivateModulesRow(int rowIdx) {
    if (rowIdx == 1)      { s_v25.tenderConfirmed = !s_v25.tenderConfirmed; icm2UiMarkAllDirty(); }
    else if (rowIdx == 2) runAsyncJob(jobCheckCarModules, 0);
    else if (rowIdx == 3) runAsyncJob(jobFlashModuleOrAll, -1);
    else if (rowIdx >= 4 && rowIdx <= 7) runAsyncJob(jobFlashModuleOrAll, rowIdx - 4);
}

int gunkV245BuildExtraOptionsRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    auto push = [&](const char* lbl, const char* val, bool act = false, bool info = false) {
        if (n >= maxRows) return;
        if (outRows) {
            strncpy(outRows[n].label, lbl, sizeof(outRows[n].label) - 1U);
            outRows[n].label[sizeof(outRows[n].label) - 1U] = '\0';
            strncpy(outRows[n].value, val, sizeof(outRows[n].value) - 1U);
            outRows[n].value[sizeof(outRows[n].value) - 1U] = '\0';
            outRows[n].isAction   = act;
            outRows[n].isInfoOnly = info;
        }
        n++;
    };

    const int m = s_v25.selMod;
    const bool unlocked = s_v25.benchMode || s_v25.gunked[m];
    char modVal[28];
    snprintf(modVal, sizeof(modVal), "%s %s", kModShort[m], unlocked ? "[OK]" : "[LOCK]");
    push("Module Selector", modVal);
    push("Bench Mode", s_v25.benchMode ? "ON" : "OFF");
    push("Read Live Options ($1A F7)", "READ", true);

    if (!unlocked) {
        push("LOCKED: Gunk Module First", "TAB 1", false, true);
        return n;
    }

    if (m == 0) {
        push("MAUTO Shift UP (+)", cimWheelBtnLabelA(s_v25.cimUpBtn));
        push("Bind Wheel Btn -> UP (+)", "0x290", true);
        push("MAUTO Shift DOWN (-)", cimWheelBtnLabelA(s_v25.cimDnBtn));
        push("Bind Wheel Btn -> DN (-)", "0x290", true);
        push("0x290 Mute Mode", (s_v25.cimMute == CIM_MAUTO_MUTE_ALWAYS) ? "NO-ICM FULL" : "M-GATE AUTO");
        push("TCM Drive Mode Btn", kTcmBtnNames[s_v25.cimTcmBtn % 4U]);
        push("Sport/Winter Chime", s_v25.cimChime ? "1X/2X ON" : "OFF");
        push("Test MIU SPORT/WINTER", "PULSE", true);
        char flVal[20];
        if (!s_v25.cimComfort) snprintf(flVal, sizeof(flVal), "OFF");
        else                   snprintf(flVal, sizeof(flVal), "%ux FLASH", s_v25.cimFlashes);
        push("Comfort Blinkers", flVal);
        push("No-ICM Clean Delete", s_v25.cimNoIcm ? "ON" : "OFF");
    } else if (m == 1) {
        char stVal[20];
        if (!s_v25.recStrobe) snprintf(stVal, sizeof(stVal), "OFF");
        else                  snprintf(stVal, sizeof(stVal), "%ux PULSE", s_v25.recPulses);
        push("CHMSL Brake Strobe", stVal);
        push("Rear Bulb Mode", kBulbNames[s_v25.recBulb % 3U]);
        push("Voltage Reg", kVregNames[s_v25.recVreg % 3U]);
    } else if (m == 2) {
        push("<28 mph Cornering Fogs", s_v25.uecCorner ? "ON" : "OFF");
        push("Unlock Accompaniment", s_v25.uecAccomp ? "25s ON" : "OFF");
        push("Front Bulb Mode", kBulbNames[s_v25.uecBulb % 3U]);
        push("Voltage Scaling", kVregNames[s_v25.uecVreg % 3U]);
    } else {
        push("Flap-Safe ACC Start", s_v25.accStart ? "ON (>=12V)" : "OFF");
        const char* wNames[3] = {"OFF", "CRACK 10%", "OPEN 25%"};
        push("Warmup Windows (0 mph)", wNames[s_v25.accWinMode % 3U]);
        char cVal[16];
        snprintf(cVal, sizeof(cVal), "%u C", s_v25.accCoolC);
        push("Warmup Coolant", cVal);
    }
    push("Apply Options (<1s $3B F7)", "WRITE", true);
    return n;
}

void gunkV245ActivateExtraOptionsRow(int rowIdx) {
    if (rowIdx == 0) {
        s_v25.selMod = (s_v25.selMod + 1) % 4;
        icm2UiMarkAllDirty();
        return;
    }
    if (rowIdx == 1) {
        s_v25.benchMode = !s_v25.benchMode;
        icm2UiMarkAllDirty();
        return;
    }
    if (rowIdx == 2) {
        runAsyncJob(jobReadOrWriteF7, 0);
        return;
    }
    const int m = s_v25.selMod;
    if (!(s_v25.benchMode || s_v25.gunked[m])) {
        toastMsg("GUNK MODULE OR ENABLE BENCH MODE");
        return;
    }

    if (m == 0) {
        if (rowIdx == 3)      s_v25.cimUpBtn = stepDistinctWheelBtn(s_v25.cimUpBtn, s_v25.cimDnBtn);
        else if (rowIdx == 4) { runAsyncJob(jobBindLiveWheelBtn, 1); return; }
        else if (rowIdx == 5) s_v25.cimDnBtn = stepDistinctWheelBtn(s_v25.cimDnBtn, s_v25.cimUpBtn);
        else if (rowIdx == 6) { runAsyncJob(jobBindLiveWheelBtn, 0); return; }
        else if (rowIdx == 7) s_v25.cimMute = (s_v25.cimMute == 0U) ? 1U : 0U;
        else if (rowIdx == 8) s_v25.cimTcmBtn = (s_v25.cimTcmBtn + 1U) % 4U;
        else if (rowIdx == 9) s_v25.cimChime = !s_v25.cimChime;
        else if (rowIdx == 10) { runAsyncJob(jobTestMiuSportWinterCluster, 0); return; }
        else if (rowIdx == 11) {
            if (!s_v25.cimComfort) { s_v25.cimComfort = true; s_v25.cimFlashes = 3U; }
            else if (s_v25.cimFlashes < 7U) s_v25.cimFlashes++;
            else s_v25.cimComfort = false;
        } else if (rowIdx == 12) s_v25.cimNoIcm = !s_v25.cimNoIcm;
        else if (rowIdx == 13) { runAsyncJob(jobReadOrWriteF7, 1); return; }
    } else if (m == 1) {
        if (rowIdx == 3) {
            if (!s_v25.recStrobe) { s_v25.recStrobe = true; s_v25.recPulses = 2U; }
            else if (s_v25.recPulses < 5U) s_v25.recPulses++;
            else s_v25.recStrobe = false;
        } else if (rowIdx == 4) s_v25.recBulb = (s_v25.recBulb + 1U) % 3U;
        else if (rowIdx == 5)   s_v25.recVreg = (s_v25.recVreg + 1U) % 3U;
        else if (rowIdx == 6)   { runAsyncJob(jobReadOrWriteF7, 1); return; }
    } else if (m == 2) {
        if (rowIdx == 3)      s_v25.uecCorner = !s_v25.uecCorner;
        else if (rowIdx == 4) s_v25.uecAccomp = !s_v25.uecAccomp;
        else if (rowIdx == 5) s_v25.uecBulb   = (s_v25.uecBulb + 1U) % 3U;
        else if (rowIdx == 6) s_v25.uecVreg   = (s_v25.uecVreg + 1U) % 3U;
        else if (rowIdx == 7) { runAsyncJob(jobReadOrWriteF7, 1); return; }
    } else {
        if (rowIdx == 3)      s_v25.accStart   = !s_v25.accStart;
        else if (rowIdx == 4) s_v25.accWinMode = (s_v25.accWinMode + 1U) % 3U;
        else if (rowIdx == 5) s_v25.accCoolC   = (s_v25.accCoolC >= 65U) ? 45U : (s_v25.accCoolC + 10U);
        else if (rowIdx == 6) { runAsyncJob(jobReadOrWriteF7, 1); return; }
    }
    icm2UiMarkAllDirty();
}

int gunkV245BuildSdmAirbagRows(GunkV245MenuRowOut* outRows, int maxRows) {
    int n = 0;
    auto push = [&](const char* lbl, const char* val, bool act = false, bool info = false) {
        if (n >= maxRows) return;
        if (outRows) {
            strncpy(outRows[n].label, lbl, sizeof(outRows[n].label) - 1U);
            outRows[n].label[sizeof(outRows[n].label) - 1U] = '\0';
            strncpy(outRows[n].value, val, sizeof(outRows[n].value) - 1U);
            outRows[n].value[sizeof(outRows[n].value) - 1U] = '\0';
            outRows[n].isAction   = act;
            outRows[n].isInfoOnly = info;
        }
        n++;
    };

    push("Read SDM Squib Ohms & DTCs", "0x250", true);
    push("Clear Non-Crash SRS Light", s_v25.sdmCrashB0051 ? "LOCKED B0051" : "$14 CLEAR", true);

    if (!s_v25.sdmScanned) {
        push("SDM Status", "TAP READ (IGN ON, RPM 0)", false, true);
        return n;
    }
    if (!s_v25.sdmOnline) {
        push("SDM Status", "OFFLINE ON 33.3k I-BUS", false, true);
        return n;
    }

    char idVal[28];
    snprintf(idVal, sizeof(idVal), "0x%03X (%s)", s_v25.sdmTxId, s_v25.sdmSwPn);
    push("SDM Module ID", idVal, false, true);

    if (s_v25.sdmCrashB0051) {
        push("CRASH LATCHED (B0051)", "REPLACE SDM!", false, true);
    } else {
        char dtcVal[28];
        snprintf(dtcVal, sizeof(dtcVal), "%u DTC(s)", s_v25.sdmDtcCount);
        push("Active SRS Faults", dtcVal, false, true);
    }

    for (uint8_t d = 0; d < s_v25.sdmDtcCount; ++d) {
        char cLbl[32], cVal[20];
        const uint16_t raw = s_v25.sdmDtcs[d];
        const char pfx = "PCBU"[(raw >> 14) & 3U];
        snprintf(cLbl, sizeof(cLbl), "DTC %c%04X-%02X", pfx, raw & 0x3FFFU, s_v25.sdmDtcSym[d]);
        snprintf(cVal, sizeof(cVal), (raw == 0x8051U) ? "CRASH!" : "LATCHED");
        push(cLbl, cVal, false, true);
    }

    for (int s = 0; s < 10; ++s) {
        char oVal[28];
        if (!s_v25.sdmOhmValid[s]) {
            snprintf(oVal, sizeof(oVal), "--");
        } else {
            const float r = s_v25.sdmOhms[s];
            const char* tag = (r > 4.5f) ? "OPEN!" : ((r < 1.3f) ? "SHORT!" : ((r >= 1.8f && r <= 3.6f) ? "OK" : "WARN"));
            snprintf(oVal, sizeof(oVal), "%.2f Ohm %s", static_cast<double>(r), tag);
        }
        push(kSquibLabels[s], oVal, false, true);
    }
    return n;
}

void gunkV245ActivateSdmAirbagRow(int rowIdx) {
    if (rowIdx == 0)      runAsyncJob(jobSdmAirbagReadOrClear, 0);
    else if (rowIdx == 1) runAsyncJob(jobSdmAirbagReadOrClear, 1);
}
