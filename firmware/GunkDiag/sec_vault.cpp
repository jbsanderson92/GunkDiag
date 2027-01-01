// =============================================================================
// sec_vault.cpp - Internal NVS + SD GMLAN $27 Security Cipher Vault (OPI PSRAM)
// =============================================================================
#include "sec_vault.h"
#include "sec_nvs_provision.h"

#include "board_hal.h"
#include "sd_compat.h"
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdio.h>
#include <string.h>

#include "ssa_record_types.h"
#include "sas_card_helper.h"
#include "shared_state.h"


extern bool sdEnsureMounted();

namespace {

struct __attribute__((packed)) SecVaultPayloadBase {
    uint8_t            ssaBlock[SsaRecordFmt::SSA_LEN];
    uint8_t            solver68k[SEC_TECH2_68K_LEN];
    SecVaultChannelRec channels[SEC_TECH2_CH_COUNT];
};

struct SecVaultRuntime {
    bool                loaded;
    bool                fromNvs;
    SecVaultHeader      hdr;
    SecVaultPayloadBase base;
    bool                hasExtTables;
    uint8_t             extTables[SEC_EXT_TABLES_BYTES];
};

portMUX_TYPE     s_vaultSpin  = portMUX_INITIALIZER_UNLOCKED;
SecVaultRuntime* s_vaultPsram = nullptr;

inline bool isStepTableOpcode(uint8_t op) {
    switch (op) {
        case 0x05U: case 0x14U: case 0x2AU: case 0x37U:
        case 0x4CU: case 0x52U: case 0x6BU: case 0x75U:
        case 0x7EU: case 0x98U: case 0xF8U:
            return true;
        default:
            return false;
    }
}

uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= data[i];
        for (uint8_t b = 0U; b < 8U; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1U));
            crc = (crc >> 1U) ^ (0xEDB88320UL & mask);
        }
    }
    return ~crc;
}

uint32_t computeDeviceVaultSalt() {
    uint8_t mac[6] = {0};
    (void)esp_efuse_mac_get_default(mac);
    uint32_t h = 0x811C9DC5UL;
    for (size_t i = 0U; i < sizeof(mac); ++i) {
        h ^= mac[i];
        h *= 0x01000193UL;
    }
    h ^= 0x53414142UL;
    return (h != 0U) ? h : 0x53414142UL;
}

void xorObfuscateVaultPayload(uint8_t* buf, size_t len, uint32_t hwSalt) {
    uint32_t state = hwSalt ^ 0xA5C35A3CUL;
    if (state == 0U) state = 0x6D2B79F5UL;
    for (size_t i = 0U; i < len; ++i) {
        if ((i & 3U) == 0U) {
            state += 0x9E3779B9UL;
            uint32_t z = state;
            z = (z ^ (z >> 16U)) * 0x85EBCA6BUL;
            z = (z ^ (z >> 13U)) * 0xC2B2AE35UL;
            z = z ^ (z >> 16U);
            buf[i] ^= static_cast<uint8_t>(z & 0xFFU);
            if (i + 1U < len) buf[i + 1U] ^= static_cast<uint8_t>((z >> 8U) & 0xFFU);
            if (i + 2U < len) buf[i + 2U] ^= static_cast<uint8_t>((z >> 16U) & 0xFFU);
            if (i + 3U < len) buf[i + 3U] ^= static_cast<uint8_t>((z >> 24U) & 0xFFU);
            i += 3U;
        }
    }
}

// Built-in default GMLAN ECU channel -> $27 algorithm directory when no tech2.bin is present
struct BuiltinChanDef {
    uint16_t reqId;
    uint16_t respId;
    uint16_t algoId;
    uint8_t  reqLvl;
    uint8_t  keyLvl;
};

constexpr BuiltinChanDef kFallbackChannels[] = {
    { 0x0245U, 0x0645U, 0x0365U, 0x01U, 0x02U }, // CIM P-Bus
    { 0x0241U, 0x0641U, 0x0365U, 0x01U, 0x02U }, // CIM I-Bus
    { 0x07E0U, 0x07E8U, 0xFF01U, 0x01U, 0x02U }, // Trionic 8 ECM
    { 0x07E1U, 0x07E9U, 0xFF02U, 0x01U, 0x02U }, // TCM AW55 / AF40
    { 0x0246U, 0x0646U, 0x0341U, 0x01U, 0x02U }, // MIU Cluster
    { 0x0247U, 0x0647U, 0x0347U, 0x01U, 0x02U }, // ICM1/2/3
    { 0x0258U, 0x0658U, 0x0358U, 0x01U, 0x02U }, // EHU
    { 0x024FU, 0x064FU, 0x034FU, 0x01U, 0x02U }, // UEC
    { 0x0249U, 0x0649U, 0x0349U, 0x01U, 0x02U }, // REC
    { 0x0242U, 0x0642U, 0x0342U, 0x01U, 0x02U }, // BCM
    { 0x0243U, 0x0643U, 0x0343U, 0x01U, 0x02U }, // DDM
    { 0x0248U, 0x0648U, 0x0348U, 0x01U, 0x02U }, // PDM
};

SecVaultRuntime* ensurePsramRuntimeSlot() {
    portENTER_CRITICAL(&s_vaultSpin);
    SecVaultRuntime* ptr = s_vaultPsram;
    portEXIT_CRITICAL(&s_vaultSpin);
    if (ptr) return ptr;

    void* mem = heap_caps_calloc(1U, sizeof(SecVaultRuntime), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) mem = heap_caps_calloc(1U, sizeof(SecVaultRuntime), MALLOC_CAP_8BIT);
    if (!mem) return nullptr;

    portENTER_CRITICAL(&s_vaultSpin);
    if (!s_vaultPsram) {
        s_vaultPsram = static_cast<SecVaultRuntime*>(mem);
        ptr          = s_vaultPsram;
        mem          = nullptr;
    } else {
        ptr = s_vaultPsram;
    }
    portEXIT_CRITICAL(&s_vaultSpin);
    if (mem) heap_caps_free(mem);
    return ptr;
}

void ensureSecurityDirsNoLock() {
    if (!SD.exists(SEC_VAULT_DIR))         SD.mkdir(SEC_VAULT_DIR);
    if (!SD.exists(SEC_VAULT_BACKUPS_DIR)) SD.mkdir(SEC_VAULT_BACKUPS_DIR);
}

bool parse68kSolverBlock(const uint8_t blk[SEC_TECH2_68K_LEN], uint16_t& outXorFF01) {
    const bool sigOk = (blk[0x0C] == 0x0CU && blk[0x0D] == 0x40U && blk[0x0E] == 0xFFU && blk[0x0F] == 0x00U) &&
                       (blk[0x12] == 0x0CU && blk[0x13] == 0x40U && blk[0x14] == 0xFFU && blk[0x15] == 0x01U) &&
                       (blk[0x18] == 0x0CU && blk[0x19] == 0x40U && blk[0x1A] == 0xFFU && blk[0x1B] == 0x02U) &&
                       (blk[0x26] == 0x30U && blk[0x27] == 0x3CU);
    if (!sigOk) {
        outXorFF01 = 0x0000U;
        return false;
    }
    outXorFF01 = static_cast<uint16_t>((static_cast<uint16_t>(blk[0x28]) << 8U) | blk[0x29]);
    return true;
}

bool serializeRuntimeToObfuscatedBlob(const SecVaultRuntime& rt, uint8_t*& outBuf, size_t& outLen) {
    outBuf = nullptr;
    outLen = 0U;

    SecVaultHeader hdr = rt.hdr;
    hdr.magic      = SEC_VAULT_MAGIC;
    hdr.version    = SEC_VAULT_VERSION;
    hdr.flags     &= static_cast<uint16_t>(~SEC_VAULT_FLG_RAW_USB_PIPE);
    hdr.flags     |= SEC_VAULT_FLG_AUTHORIZED;
    if (rt.hasExtTables) hdr.flags |= SEC_VAULT_FLG_EXT_TABLES;
    hdr.hwSalt     = computeDeviceVaultSalt();
    hdr.payloadLen = static_cast<uint32_t>(sizeof(SecVaultPayloadBase) + (rt.hasExtTables ? SEC_EXT_TABLES_BYTES : 0U));

    const size_t totalBytes = sizeof(SecVaultHeader) + hdr.payloadLen + sizeof(uint32_t);
    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(totalBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) buf = static_cast<uint8_t*>(heap_caps_malloc(totalBytes, MALLOC_CAP_8BIT));
    if (!buf) return false;

    memcpy(buf, &hdr, sizeof(hdr));
    uint8_t* pay = buf + sizeof(SecVaultHeader);
    memcpy(pay, &rt.base, sizeof(rt.base));
    if (rt.hasExtTables) {
        memcpy(pay + sizeof(rt.base), rt.extTables, SEC_EXT_TABLES_BYTES);
    }
    xorObfuscateVaultPayload(pay, hdr.payloadLen, hdr.hwSalt);
    const uint32_t crc = crc32Update(0U, buf, sizeof(SecVaultHeader) + hdr.payloadLen);
    memcpy(buf + sizeof(SecVaultHeader) + hdr.payloadLen, &crc, sizeof(crc));

    outBuf = buf;
    outLen = totalBytes;
    return true;
}

bool enrichRuntimeChannelsFromSdIfMounted(SecVaultRuntime& rt) {
    if (((rt.hdr.flags & SEC_VAULT_FLG_68K_OK) != 0U) && rt.hdr.channelCount >= SEC_TECH2_CH_COUNT) {
        return false;
    }
    if (!boardHalSdMounted()) return false;

    char cardPath[64] = "";
    if (!sasFindTech2CardPathNoLock(cardPath, sizeof(cardPath))) return false;
    File cf = SD.open(cardPath, FILE_READ);
    if (!cf || cf.size() < (SEC_TECH2_CH_OFFSET + SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE)) {
        if (cf) cf.close();
        return false;
    }

    bool changed = false;
    uint8_t blk66[SEC_TECH2_68K_LEN];
    uint16_t xorFF01 = 0U;
    cf.seek(SEC_TECH2_68K_OFFSET);
    if (cf.read(blk66, sizeof(blk66)) == sizeof(blk66) && parse68kSolverBlock(blk66, xorFF01)) {
        memcpy(rt.base.solver68k, blk66, sizeof(blk66));
        rt.hdr.xorConstFF01 = xorFF01;
        rt.hdr.flags |= SEC_VAULT_FLG_68K_OK;
        changed = true;

        cf.seek(SEC_TECH2_CH_OFFSET);
        uint8_t rawCh[SEC_TECH2_CH_STRIDE];
        uint16_t chCnt = 0U;
        for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
            if (cf.read(rawCh, sizeof(rawCh)) != sizeof(rawCh)) break;
            SecVaultChannelRec& rec = rt.base.channels[i];
            rec.reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
            rec.respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
            rec.reqLevel  = rawCh[0x1D];
            rec.keyLevel  = rawCh[0x1E];
            rec.secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
            chCnt++;
        }
        if (chCnt > 0U) {
            rt.hdr.channelCount = chCnt;
            if (chCnt == SEC_TECH2_CH_COUNT) rt.hdr.flags |= SEC_VAULT_FLG_CH_OK;
        }
    }
    cf.close();
    return changed;
}

bool decodeVaultBlobIntoRuntime(const uint8_t* srcBuf, size_t fsz, bool allowAnyDeviceSalt,
                                bool fromNvs, SecVaultRuntime* rt, char* errOut, size_t errCap) {
    if (!rt || !srcBuf) return false;
    const size_t minSz = sizeof(SecVaultHeader) + sizeof(SecVaultPayloadBase) + sizeof(uint32_t);
    const size_t maxSz = minSz + SEC_EXT_TABLES_BYTES;
    if (fsz < minSz || fsz > maxSz) {
        if (errOut && errCap) snprintf(errOut, errCap, "INVALID VAULT BLOB SIZE (%u B)", static_cast<unsigned>(fsz));
        return false;
    }

    uint8_t* raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!raw) raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_8BIT));
    if (!raw) {
        if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT BUFFER OOM");
        return false;
    }
    memcpy(raw, srcBuf, fsz);

    SecVaultHeader hdr{};
    memcpy(&hdr, raw, sizeof(hdr));
    uint32_t storedCrc = 0U;
    memcpy(&storedCrc, raw + fsz - sizeof(uint32_t), sizeof(uint32_t));
    const uint32_t calcCrc = crc32Update(0U, raw, fsz - sizeof(uint32_t));

    const bool hasExt    = ((hdr.flags & SEC_VAULT_FLG_EXT_TABLES) != 0U);
    const bool isRawPipe = ((hdr.flags & SEC_VAULT_FLG_RAW_USB_PIPE) != 0U);
    const size_t expectedPayLen = sizeof(SecVaultPayloadBase) + (hasExt ? SEC_EXT_TABLES_BYTES : 0U);

    if (hdr.magic != SEC_VAULT_MAGIC || hdr.version != SEC_VAULT_VERSION) {
        heap_caps_free(raw);
        if (errOut && errCap) snprintf(errOut, errCap, "BAD SCV1 MAGIC OR VERSION");
        return false;
    }
    if ((hdr.flags & SEC_VAULT_FLG_AUTHORIZED) == 0U ||
        hdr.payloadLen != expectedPayLen ||
        (sizeof(SecVaultHeader) + hdr.payloadLen + sizeof(uint32_t)) != fsz) {
        heap_caps_free(raw);
        if (errOut && errCap) snprintf(errOut, errCap, "BAD VAULT HEADER LENGTH/FLAGS");
        return false;
    }
    if (storedCrc != calcCrc) {
        heap_caps_free(raw);
        if (errOut && errCap) snprintf(errOut, errCap, "CRC-32 CHECKSUM MISMATCH");
        return false;
    }
    if (!allowAnyDeviceSalt) {
        if (isRawPipe || hdr.hwSalt != computeDeviceVaultSalt()) {
            heap_caps_free(raw);
            if (errOut && errCap) snprintf(errOut, errCap, "HARDWARE MAC SALT MISMATCH");
            return false;
        }
    }

    uint8_t* pay = raw + sizeof(SecVaultHeader);
    if (!isRawPipe) {
        xorObfuscateVaultPayload(pay, hdr.payloadLen, hdr.hwSalt);
    }

    SecVaultPayloadBase decodedBase{};
    memcpy(&decodedBase, pay, sizeof(decodedBase));

    const bool ssaAuthOk  = secVaultIsSsaAuthorized(decodedBase.ssaBlock);
    const bool nvsMultiOk = ((hdr.flags & SEC_VAULT_FLG_NVS_OFFLINE) != 0U) && hasExt;
    if (!ssaAuthOk && !nvsMultiOk && !(allowAnyDeviceSalt && hasExt)) {
        heap_caps_free(raw);
        if (errOut && errCap) snprintf(errOut, errCap, "VAULT RECORD NOT AUTHORIZED");
        return false;
    }

    if (hasExt) {
        size_t tblOff = 0U;
        if (!secFindContiguousStepTables9984(pay + sizeof(SecVaultPayloadBase), SEC_EXT_TABLES_BYTES, tblOff) || tblOff != 0U) {
            heap_caps_free(raw);
            if (errOut && errCap) snprintf(errOut, errCap, "CORRUPT 3X256 STEP TABLES");
            return false;
        }
    }

    hdr.flags &= static_cast<uint16_t>(~SEC_VAULT_FLG_RAW_USB_PIPE);
    hdr.hwSalt = computeDeviceVaultSalt();
    rt->hdr          = hdr;
    rt->base         = decodedBase;
    rt->hasExtTables = hasExt;
    rt->fromNvs      = fromNvs;
    if (hasExt) {
        memcpy(rt->extTables, pay + sizeof(SecVaultPayloadBase), SEC_EXT_TABLES_BYTES);
    } else {
        memset(rt->extTables, 0, sizeof(rt->extTables));
    }
    rt->loaded = true;
    heap_caps_free(raw);
    return true;
}

bool loadVaultFromNvsInternal(char* errOut, size_t errCap) {
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) return false;

    uint8_t* nvsBuf = nullptr;
    size_t   nvsLen = 0U;
    if (!secNvsReadVaultBlob(nvsBuf, nvsLen)) {
        if (errOut && errCap) snprintf(errOut, errCap, "INTERNAL NVS CACHE EMPTY");
        return false;
    }
    const bool ok = decodeVaultBlobIntoRuntime(nvsBuf, nvsLen, false, true, rt, errOut, errCap);
    heap_caps_free(nvsBuf);

    if (ok && enrichRuntimeChannelsFromSdIfMounted(*rt)) {
        uint8_t* upBuf = nullptr;
        size_t   upLen = 0U;
        if (serializeRuntimeToObfuscatedBlob(*rt, upBuf, upLen)) {
            (void)secNvsWriteVaultBlob(upBuf, upLen);
            heap_caps_free(upBuf);
        }
    }
    return ok;
}

bool loadVaultFromSdNoLock(char* errOut, size_t errCap) {
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT PSRAM ALLOC FAILED");
        return false;
    }
    if (!SD.exists(SEC_VAULT_PATH)) {
        if (errOut && errCap) snprintf(errOut, errCap, "CONFIGURE OFFLINE NVS SETUP OR TECH2.BIN");
        return false;
    }
    File f = SD.open(SEC_VAULT_PATH, FILE_READ);
    if (!f) {
        if (errOut && errCap) snprintf(errOut, errCap, "CONFIGURE OFFLINE NVS SETUP OR TECH2.BIN");
        return false;
    }
    const size_t fsz = f.size();
    uint8_t* raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!raw) raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_8BIT));
    if (!raw) {
        f.close();
        if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT BUFFER OOM");
        return false;
    }
    const size_t got = f.read(raw, fsz);
    f.close();
    if (got != fsz) {
        heap_caps_free(raw);
        if (errOut && errCap) snprintf(errOut, errCap, "SEC_VAULT.BIN READ ERROR");
        return false;
    }

    const bool ok = decodeVaultBlobIntoRuntime(raw, fsz, false, false, rt, errOut, errCap);
    if (ok && !secNvsHasStoredVault()) {
        (void)secNvsWriteVaultBlob(raw, fsz);
    }
    heap_caps_free(raw);
    return ok;
}

void fillStatusFromRuntime(const SecVaultRuntime& rt, SecVaultStatus& out) {
    out.vaultReady     = rt.loaded;
    out.cardAuthorized = rt.loaded;
    out.hasExtTables   = rt.hasExtTables;
    memcpy(out.activeVin, rt.hdr.activeVin, sizeof(out.activeVin));
    out.modelYear = rt.hdr.modelYear;
    memcpy(out.tisSerial, rt.hdr.tisSerial, sizeof(out.tisSerial));
    memcpy(out.immoPin, rt.hdr.immoPin, sizeof(out.immoPin));
    memcpy(out.infoPin, rt.hdr.infoPin, sizeof(out.infoPin));
    out.solvedCount  = rt.hdr.solvedCount;
    out.vinSlotCount = rt.hdr.vinSlotCount;

    if ((rt.hdr.flags & SEC_VAULT_FLG_NVS_OFFLINE) != 0U && rt.hasExtTables) {
        out.freeShotsLeft = 16U;
        snprintf(out.bannerTitle, sizeof(out.bannerTitle), "OFFLINE NVS VAULT READY");
        snprintf(out.bannerSub, sizeof(out.bannerSub),
                 "Multi-Car $27 in Internal NVS (%u ECU ch) - No SD Needed",
                 static_cast<unsigned>(rt.hdr.channelCount));
        return;
    }

    const uint32_t shotsRaw = (static_cast<uint32_t>(rt.base.ssaBlock[0x0E]) << 24U) |
                              (static_cast<uint32_t>(rt.base.ssaBlock[0x0F]) << 16U) |
                              (static_cast<uint32_t>(rt.base.ssaBlock[0x10]) << 8U)  |
                              static_cast<uint32_t>(rt.base.ssaBlock[0x11]);
    out.freeShotsLeft = static_cast<uint8_t>(__builtin_popcount(shotsRaw & 0x0000FFFFUL));
    snprintf(out.bannerTitle, sizeof(out.bannerTitle), rt.fromNvs ? "NVS VAULT READY" : "VAULT READY");
    if (out.modelYear > 0U) {
        snprintf(out.bannerSub, sizeof(out.bannerSub), "MY%u %s - %u KEYS - TIS %s",
                 static_cast<unsigned>(out.modelYear), out.activeVin,
                 static_cast<unsigned>(out.solvedCount), out.tisSerial);
    } else {
        snprintf(out.bannerSub, sizeof(out.bannerSub), "%s - %u KEYS - TIS %s",
                 out.activeVin, static_cast<unsigned>(out.solvedCount), out.tisSerial);
    }
}

} // namespace

uint32_t secVaultDeviceSalt() {
    return computeDeviceVaultSalt();
}

bool secFindContiguousStepTables9984(const uint8_t* buf, size_t len, size_t& outOffset) {
    outOffset = 0U;
    if (!buf || len < SEC_EXT_TABLES_BYTES) return false;
    const size_t limit = len - SEC_EXT_TABLES_BYTES;
    for (size_t off = 0U; off <= limit; ++off) {
        uint8_t pre = 0U;
        for (uint8_t r = 0U; r < 6U; ++r) {
            const size_t b = off + static_cast<size_t>(r) * 13U;
            if (isStepTableOpcode(buf[b + 1U]))  pre++;
            if (isStepTableOpcode(buf[b + 4U]))  pre++;
            if (isStepTableOpcode(buf[b + 7U]))  pre++;
            if (isStepTableOpcode(buf[b + 10U])) pre++;
        }
        if (pre < 18U) continue;

        bool allThree = true;
        for (uint8_t tbl = 0U; tbl < 3U; ++tbl) {
            const size_t tOff = off + static_cast<size_t>(tbl) * 3328U;
            uint16_t hits = 0U;
            for (uint16_t r = 0U; r < 256U; ++r) {
                const size_t b = tOff + static_cast<size_t>(r) * 13U;
                if (isStepTableOpcode(buf[b + 1U]))  hits++;
                if (isStepTableOpcode(buf[b + 4U]))  hits++;
                if (isStepTableOpcode(buf[b + 7U]))  hits++;
                if (isStepTableOpcode(buf[b + 10U])) hits++;
            }
            if (hits < 700U) {
                allThree = false;
                break;
            }
        }
        if (allThree) {
            outOffset = off;
            return true;
        }
    }
    return false;
}

bool secVaultAssembleAndSaveToNvs(const uint8_t* extTables9984,
                                  const uint8_t* ssa714,
                                  const uint8_t* solver68k66,
                                  const SecVaultChannelRec* channels,
                                  uint16_t channelCount,
                                  char* msgOut,
                                  size_t msgCap) {
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "PSRAM ALLOC FAILED");
        return false;
    }

    uint8_t solvedCnt = 0U;
    uint8_t vinCnt    = 0U;
    const bool ssaOk  = (ssa714 != nullptr) && secVaultIsSsaAuthorized(ssa714, &solvedCnt, &vinCnt);
    const bool extOk  = (extTables9984 != nullptr);
    if (!extOk && !ssaOk) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO VALID TABLES OR AUTHORIZED SSA");
        return false;
    }

    if (extOk) {
        size_t off = 0U;
        if (!secFindContiguousStepTables9984(extTables9984, SEC_EXT_TABLES_BYTES, off) || off != 0U) {
            if (msgOut && msgCap) snprintf(msgOut, msgCap, "STEP TABLES FAILED 11-OPCODE CHECK");
            return false;
        }
    }

    SecVaultPayloadBase payBase{};
    if (ssa714) {
        memcpy(payBase.ssaBlock, ssa714, SsaRecordFmt::SSA_LEN);
    } else {
        memset(payBase.ssaBlock, 0xFF, SsaRecordFmt::SSA_LEN);
    }

    uint16_t xorFF01 = 0x5429U; // Clean fallback if 68k slice absent; overwritten when solver68k66 valid
    bool ok68k = false;
    if (solver68k66) {
        memcpy(payBase.solver68k, solver68k66, SEC_TECH2_68K_LEN);
        uint16_t parsedXor = 0U;
        if (parse68kSolverBlock(payBase.solver68k, parsedXor)) {
            xorFF01 = parsedXor;
            ok68k   = true;
        }
    }

    uint16_t chCnt = 0U;
    if (channels && channelCount > 0U) {
        chCnt = (channelCount > SEC_TECH2_CH_COUNT) ? static_cast<uint16_t>(SEC_TECH2_CH_COUNT) : channelCount;
        memcpy(payBase.channels, channels, static_cast<size_t>(chCnt) * sizeof(SecVaultChannelRec));
    } else {
        constexpr uint16_t kDefCnt = static_cast<uint16_t>(sizeof(kFallbackChannels) / sizeof(kFallbackChannels[0]));
        for (uint16_t i = 0U; i < kDefCnt; ++i) {
            payBase.channels[i].reqId     = kFallbackChannels[i].reqId;
            payBase.channels[i].respId    = kFallbackChannels[i].respId;
            payBase.channels[i].secAlgoId = kFallbackChannels[i].algoId;
            payBase.channels[i].reqLevel  = kFallbackChannels[i].reqLvl;
            payBase.channels[i].keyLevel  = kFallbackChannels[i].keyLvl;
        }
        chCnt = kDefCnt;
    }

    SecVaultHeader hdr{};
    hdr.magic   = SEC_VAULT_MAGIC;
    hdr.version = SEC_VAULT_VERSION;
    hdr.flags   = SEC_VAULT_FLG_AUTHORIZED |
                  (ok68k ? SEC_VAULT_FLG_68K_OK : 0U) |
                  ((chCnt >= SEC_TECH2_CH_COUNT) ? SEC_VAULT_FLG_CH_OK : 0U) |
                  (extOk ? (SEC_VAULT_FLG_EXT_TABLES | SEC_VAULT_FLG_NVS_OFFLINE) : 0U);
    hdr.hwSalt     = computeDeviceVaultSalt();
    hdr.payloadLen = static_cast<uint32_t>(sizeof(SecVaultPayloadBase) + (extOk ? SEC_EXT_TABLES_BYTES : 0U));

    if (ssaOk) {
        SasCardInfo parsed{};
        sasParseSsaBuffer(payBase.ssaBlock, parsed);
        strncpy(hdr.activeVin, parsed.vin, sizeof(hdr.activeVin) - 1U);
        hdr.modelYear = sasIsValidVin17(parsed.vin) ? secDecodeSaabVinYear(parsed.vin[9]) : 0U;
        strncpy(hdr.tisSerial, parsed.tisSerial, sizeof(hdr.tisSerial) - 1U);
        strncpy(hdr.immoPin, parsed.code1, sizeof(hdr.immoPin) - 1U);
        strncpy(hdr.infoPin, parsed.code2, sizeof(hdr.infoPin) - 1U);
        hdr.solvedCount  = solvedCnt;
        hdr.vinSlotCount = vinCnt;
    } else {
        strncpy(hdr.activeVin, "MULTI-VIN (NVS)", sizeof(hdr.activeVin) - 1U);
        hdr.modelYear = 0U;
        strncpy(hdr.tisSerial, "ON-DEVICE", sizeof(hdr.tisSerial) - 1U);
        strcpy(hdr.immoPin, "----");
        strcpy(hdr.infoPin, "----");
        hdr.solvedCount  = 255U;
        hdr.vinSlotCount = 0U;
    }
    hdr.channelCount = chCnt;
    hdr.xorConstFF01 = xorFF01;

    rt->hdr          = hdr;
    rt->base         = payBase;
    rt->hasExtTables = extOk;
    if (extOk) {
        memcpy(rt->extTables, extTables9984, SEC_EXT_TABLES_BYTES);
    } else {
        memset(rt->extTables, 0, sizeof(rt->extTables));
    }
    rt->fromNvs = true;
    rt->loaded  = true;

    (void)enrichRuntimeChannelsFromSdIfMounted(*rt);

    uint8_t* saveBuf = nullptr;
    size_t   saveLen = 0U;
    if (!serializeRuntimeToObfuscatedBlob(*rt, saveBuf, saveLen)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SCV1 SERIALIZE OOM");
        return false;
    }
    const bool nvsOk = secNvsWriteVaultBlob(saveBuf, saveLen);
    heap_caps_free(saveBuf);
    if (!nvsOk) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SEC_NVS FLASH WRITE FAILED");
        return false;
    }
    if (msgOut && msgCap) {
        snprintf(msgOut, msgCap, "NVS SAVED (%u B, %u CH%s)",
                 static_cast<unsigned>(saveLen),
                 static_cast<unsigned>(rt->hdr.channelCount),
                 rt->hasExtTables ? ", 3x256 TBL" : "");
    }
    return true;
}

bool secVaultImportBufferToNvs(const uint8_t* rawBuf, size_t rawLen, char* msgOut, size_t msgCap) {
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "PSRAM ALLOC FAILED");
        return false;
    }
    if (!decodeVaultBlobIntoRuntime(rawBuf, rawLen, true, true, rt, msgOut, msgCap)) {
        return false;
    }
    if (rt->hasExtTables) {
        rt->hdr.flags |= SEC_VAULT_FLG_NVS_OFFLINE;
    }
    (void)enrichRuntimeChannelsFromSdIfMounted(*rt);

    uint8_t* saveBuf = nullptr;
    size_t   saveLen = 0U;
    if (!serializeRuntimeToObfuscatedBlob(*rt, saveBuf, saveLen)) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SERIALIZE OOM");
        return false;
    }
    const bool nvsOk = secNvsWriteVaultBlob(saveBuf, saveLen);
    heap_caps_free(saveBuf);
    if (!nvsOk) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NVS FLASH WRITE FAILED");
        return false;
    }
    if (msgOut && msgCap) {
        snprintf(msgOut, msgCap, "SCV1 (%u B, %u CH) Saved to Internal NVS",
                 static_cast<unsigned>(saveLen),
                 static_cast<unsigned>(rt->hdr.channelCount));
    }
    return true;
}

bool secVaultClearNvs() {
    (void)secNvsClearVaultBlob();
    secVaultInvalidateCache();
    return true;
}

void secVaultQueryNvsDiag(SecNvsDiagInfo& out) {
    memset(&out, 0, sizeof(out));
    out.hwSalt = computeDeviceVaultSalt();

    uint8_t* nvsBuf = nullptr;
    size_t   nvsLen = 0U;
    if (secNvsReadVaultBlob(nvsBuf, nvsLen) && nvsBuf && nvsLen >= sizeof(SecVaultHeader)) {
        SecVaultHeader hdr{};
        memcpy(&hdr, nvsBuf, sizeof(hdr));
        if (hdr.magic == SEC_VAULT_MAGIC && hdr.version == SEC_VAULT_VERSION && hdr.hwSalt == out.hwSalt) {
            out.nvsConfigured = true;
            out.storedBytes   = static_cast<uint32_t>(nvsLen);
            out.channelCount  = hdr.channelCount;
            out.solvedSeeds   = hdr.solvedCount;
            out.hasExtTables  = ((hdr.flags & SEC_VAULT_FLG_EXT_TABLES) != 0U);
            out.activeSource  = SEC_SRC_INTERNAL_NVS;
        }
        heap_caps_free(nvsBuf);
    }

    if (!out.nvsConfigured) {
        if (secVaultEnsureLoaded(nullptr, 0U) && s_vaultPsram && s_vaultPsram->loaded) {
            out.activeSource = s_vaultPsram->fromNvs ? SEC_SRC_INTERNAL_NVS : SEC_SRC_SD_FALLBACK;
            out.channelCount = s_vaultPsram->hdr.channelCount;
            out.solvedSeeds  = s_vaultPsram->hdr.solvedCount;
            out.hasExtTables = s_vaultPsram->hasExtTables;
        } else {
            out.activeSource = SEC_SRC_NONE;
        }
    }
}

bool secVaultVerifyNvsCache(char* msgOut, size_t msgCap) {
    uint8_t* nvsBuf = nullptr;
    size_t   nvsLen = 0U;
    if (!secNvsReadVaultBlob(nvsBuf, nvsLen) || !nvsBuf) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NVS NOT CONFIGURED (0 CHUNKS)");
        return false;
    }

    SecVaultRuntime* tmp = static_cast<SecVaultRuntime*>(
        heap_caps_calloc(1U, sizeof(SecVaultRuntime), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!tmp) tmp = static_cast<SecVaultRuntime*>(heap_caps_calloc(1U, sizeof(SecVaultRuntime), MALLOC_CAP_8BIT));
    if (!tmp) {
        heap_caps_free(nvsBuf);
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "VERIFY BUFFER OOM");
        return false;
    }

    char err[64] = "";
    const bool ok = decodeVaultBlobIntoRuntime(nvsBuf, nvsLen, false, true, tmp, err, sizeof(err));
    if (ok) {
        // Sync verified runtime into active PSRAM slot as well
        SecVaultRuntime* rt = ensurePsramRuntimeSlot();
        if (rt) *rt = *tmp;
        if (msgOut && msgCap) {
            snprintf(msgOut, msgCap, "NVS CACHE VERIFIED OK (%u B, %u CH)",
                     static_cast<unsigned>(nvsLen),
                     static_cast<unsigned>(tmp->hdr.channelCount));
        }
    } else if (msgOut && msgCap) {
        snprintf(msgOut, msgCap, "%s", err[0] ? err : "NVS VERIFY FAILED");
    }

    heap_caps_free(tmp);
    heap_caps_free(nvsBuf);
    return ok;
}

bool secVaultBuildNvsFromSd(char* msgOut, size_t msgCap) {
    if (!sdEnsureMounted()) {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO MICROSD INSERTED");
        return false;
    }

    Spi2Guard guard(true);

    // 1. Check for existing /SECURITY/sec_vault.bin first if no raw tables/tech2 exist, or extract its tables
    uint8_t* extTables = static_cast<uint8_t*>(heap_caps_malloc(SEC_EXT_TABLES_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!extTables) extTables = static_cast<uint8_t*>(heap_caps_malloc(SEC_EXT_TABLES_BYTES, MALLOC_CAP_8BIT));
    bool haveExt = false;

    static const char* const kTableCandidates[] = {
        "/GUNKYstuff/SECURITY/sec_tables.bin",
        "/GUNKYstuff/SECURITY/dllsecurity.dll",
        "/GUNKYstuff/SECURITY/DLLSECURITY.DLL",
        "/SECURITY/sec_tables.bin",
        "/SECURITY/dllsecurity.dll",
        "/SECURITY/DLLSECURITY.DLL",
        "/DLLSEC.DLL",
        "/dllsecurity.dll",
        "/sec_tables.bin"
    };
    for (size_t i = 0U; !haveExt && extTables && i < (sizeof(kTableCandidates) / sizeof(kTableCandidates[0])); ++i) {
        if (!SD.exists(kTableCandidates[i])) continue;
        File tf = SD.open(kTableCandidates[i], FILE_READ);
        if (!tf) continue;
        const size_t fsz = tf.size();
        if (fsz >= SEC_EXT_TABLES_BYTES && fsz <= (4UL * 1024UL * 1024UL)) {
            uint8_t* fbuf = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (fbuf) {
                if (tf.read(fbuf, fsz) == fsz) {
                    size_t off = 0U;
                    if (secFindContiguousStepTables9984(fbuf, fsz, off)) {
                        memcpy(extTables, fbuf + off, SEC_EXT_TABLES_BYTES);
                        haveExt = true;
                    }
                }
                heap_caps_free(fbuf);
            }
        }
        tf.close();
    }

    // 2. Also inspect /SECURITY/sec_vault.bin if present
    uint8_t            ssaBlock[SsaRecordFmt::SSA_LEN];
    uint8_t            solver68k[SEC_TECH2_68K_LEN];
    SecVaultChannelRec channels[SEC_TECH2_CH_COUNT]{};
    bool               haveSsa  = false;
    bool               have68k  = false;
    uint16_t           chCnt    = 0U;

    const char* vaultCand = SD.exists(SEC_VAULT_PATH)             ? SEC_VAULT_PATH
                          : (SD.exists("/SECURITY/sec_vault.bin") ? "/SECURITY/sec_vault.bin"
                          : (SD.exists("/VAULT.BIN")              ? "/VAULT.BIN" : nullptr));
    if (vaultCand) {
        File vf = SD.open(vaultCand, FILE_READ);
        if (vf) {
            const size_t fsz = vf.size();
            if (fsz >= sizeof(SecVaultHeader) && fsz <= 20000U) {
                uint8_t* vbuf = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                SecVaultRuntime* tmpRt = static_cast<SecVaultRuntime*>(
                    heap_caps_calloc(1U, sizeof(SecVaultRuntime), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (vbuf && tmpRt && vf.read(vbuf, fsz) == fsz) {
                    if (decodeVaultBlobIntoRuntime(vbuf, fsz, true, false, tmpRt, nullptr, 0U)) {
                        if (!haveExt && tmpRt->hasExtTables && extTables) {
                            memcpy(extTables, tmpRt->extTables, SEC_EXT_TABLES_BYTES);
                            haveExt = true;
                        }
                        if (secVaultIsSsaAuthorized(tmpRt->base.ssaBlock)) {
                            memcpy(ssaBlock, tmpRt->base.ssaBlock, sizeof(ssaBlock));
                            haveSsa = true;
                        }
                        uint16_t dummyXor = 0U;
                        if (parse68kSolverBlock(tmpRt->base.solver68k, dummyXor)) {
                            memcpy(solver68k, tmpRt->base.solver68k, sizeof(solver68k));
                            have68k = true;
                        }
                        if (tmpRt->hdr.channelCount > 0U) {
                            chCnt = (tmpRt->hdr.channelCount > SEC_TECH2_CH_COUNT)
                                        ? static_cast<uint16_t>(SEC_TECH2_CH_COUNT)
                                        : tmpRt->hdr.channelCount;
                            memcpy(channels, tmpRt->base.channels, static_cast<size_t>(chCnt) * sizeof(SecVaultChannelRec));
                        }
                    }
                }
                if (tmpRt) heap_caps_free(tmpRt);
                if (vbuf)  heap_caps_free(vbuf);
            }
            vf.close();
        }
    }

    // 3. Also inspect /tech2/*.bin if present on SD
    char cardPath[64] = "";
    if (sasFindTech2CardPathNoLock(cardPath, sizeof(cardPath))) {
        File cf = SD.open(cardPath, FILE_READ);
        if (cf) {
            if (!haveSsa && cf.size() >= (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
                uint8_t candSsa[SsaRecordFmt::SSA_LEN];
                cf.seek(SsaRecordFmt::SSA_OFFSET);
                if (cf.read(candSsa, sizeof(candSsa)) == sizeof(candSsa) && secVaultIsSsaAuthorized(candSsa)) {
                    memcpy(ssaBlock, candSsa, sizeof(ssaBlock));
                    haveSsa = true;
                }
            }
            if (!have68k && cf.size() >= (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN)) {
                uint8_t cand68k[SEC_TECH2_68K_LEN];
                uint16_t dummyXor = 0U;
                cf.seek(SEC_TECH2_68K_OFFSET);
                if (cf.read(cand68k, sizeof(cand68k)) == sizeof(cand68k) && parse68kSolverBlock(cand68k, dummyXor)) {
                    memcpy(solver68k, cand68k, sizeof(solver68k));
                    have68k = true;
                }
            }
            if (chCnt < SEC_TECH2_CH_COUNT && cf.size() >= (SEC_TECH2_CH_OFFSET + SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE)) {
                cf.seek(SEC_TECH2_CH_OFFSET);
                uint8_t rawCh[SEC_TECH2_CH_STRIDE];
                uint16_t extracted = 0U;
                for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
                    if (cf.read(rawCh, sizeof(rawCh)) != sizeof(rawCh)) break;
                    channels[i].reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
                    channels[i].respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
                    channels[i].reqLevel  = rawCh[0x1D];
                    channels[i].keyLevel  = rawCh[0x1E];
                    channels[i].secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
                    extracted++;
                }
                if (extracted > 0U) chCnt = extracted;
            }
            cf.close();
        }
    }

    if (!haveExt && !haveSsa) {
        if (extTables) heap_caps_free(extTables);
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "NO SEC_TABLES, SEC_VAULT, OR AUTH TECH2.BIN ON SD");
        return false;
    }

    const bool ok = secVaultAssembleAndSaveToNvs(
        haveExt ? extTables : nullptr,
        haveSsa ? ssaBlock  : nullptr,
        have68k ? solver68k : nullptr,
        (chCnt > 0U) ? channels : nullptr,
        chCnt,
        msgOut, msgCap);

    if (extTables) heap_caps_free(extTables);
    return ok;
}

bool secVaultIsSsaAuthorized(const uint8_t* ssa, uint8_t* outSolved, uint8_t* outVinCount) {
    if (outSolved)   *outSolved   = 0U;
    if (outVinCount) *outVinCount = 0U;
    if (!ssa) return false;

    if (ssa[0x00] != 0xB1U || ssa[0x01] != 0x00U) return false;
    if (!SsaRecordFmt::isValidTisSerial(ssa + 0x02U)) return false;

    uint8_t vinCnt = 0U;
    for (uint8_t i = 0U; i < 11U; ++i) {
        if (SsaRecordFmt::isValidVinSlot(ssa + 0x14U + (i * 26U))) {
            vinCnt++;
        }
    }
    if (vinCnt == 0U) return false;

    uint8_t solved = 0U;
    uint8_t pending = 0U;
    for (uint8_t i = 0U; i < 51U; ++i) {
        const uint8_t* st = ssa + 0x132U + (i * 8U);
        if (!SsaRecordFmt::isValidSeedSlot(st)) continue;
        const uint16_t algo16 = static_cast<uint16_t>((static_cast<uint16_t>(st[2]) << 8U) | st[3]);
        const uint16_t seed16 = static_cast<uint16_t>((static_cast<uint16_t>(st[4]) << 8U) | st[5]);
        const uint16_t key16  = static_cast<uint16_t>((static_cast<uint16_t>(st[6]) << 8U) | st[7]);
        if (seed16 == 0x0000U || seed16 == 0xFFFFU || key16 == 0x0000U || key16 == 0xFFFFU) {
            pending++;
            continue;
        }
        if (SsaRecordFmt::isBuiltin68kAlgo(algo16) &&
            !SsaRecordFmt::isBuiltin68kSolved(seed16, algo16, key16)) {
            pending++;
            continue;
        }
        solved++;
    }

    if (outSolved)   *outSolved   = solved;
    if (outVinCount) *outVinCount = vinCnt;
    return (solved > 0U) && (pending == 0U);
}

void secVaultInvalidateCache() {
    if (s_vaultPsram) {
        s_vaultPsram->loaded = false;
    }
}

bool secVaultSyncFromTech2NoLock(SecVaultStatus& outStatus, const char* explicitCardPath) {
    memset(&outStatus, 0, sizeof(outStatus));
    strcpy(outStatus.cardName, "NO CARD");
    strcpy(outStatus.activeVin, "NONE");
    strcpy(outStatus.tisSerial, "----------");
    strcpy(outStatus.immoPin, "----");
    strcpy(outStatus.infoPin, "----");

    uint8_t preservedExt[SEC_EXT_TABLES_BYTES];
    bool    hadNvsExt = false;
    if (loadVaultFromNvsInternal(nullptr, 0U) && s_vaultPsram && s_vaultPsram->loaded && s_vaultPsram->hasExtTables) {
        memcpy(preservedExt, s_vaultPsram->extTables, SEC_EXT_TABLES_BYTES);
        hadNvsExt = true;
    }

    auto fallbackToNvsOrFail = [&](const char* title, const char* sub) -> bool {
        if (loadVaultFromNvsInternal(nullptr, 0U) && s_vaultPsram && s_vaultPsram->loaded) {
            fillStatusFromRuntime(*s_vaultPsram, outStatus);
            return true;
        }
        secVaultInvalidateCache();
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "%s", title);
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub), "%s", sub);
        return false;
    };

    char cardPath[64] = "";
    if (explicitCardPath && explicitCardPath[0]) {
        strncpy(cardPath, explicitCardPath, sizeof(cardPath) - 1U);
    } else if (!boardHalSdMounted() || !sasFindTech2CardPathNoLock(cardPath, sizeof(cardPath))) {
        return fallbackToNvsOrFail("NO OFFLINE SECURITY CONFIGURED",
                                   "Open Offline NVS Setup or place authorized tech2.bin in /tech2/.");
    }

    outStatus.cardFound = true;
    const char* slash = strrchr(cardPath, '/');
    strncpy(outStatus.cardName, slash ? (slash + 1) : cardPath, sizeof(outStatus.cardName) - 1U);

    File cf = SD.open(cardPath, FILE_READ);
    if (!cf || cf.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (cf) cf.close();
        return fallbackToNvsOrFail("NO OFFLINE SECURITY CONFIGURED",
                                   "Open Offline NVS Setup or authorize tech2.bin first.");
    }

    uint8_t ssa[SsaRecordFmt::SSA_LEN];
    cf.seek(SsaRecordFmt::SSA_OFFSET);
    if (cf.read(ssa, sizeof(ssa)) != sizeof(ssa)) {
        cf.close();
        return fallbackToNvsOrFail("NO OFFLINE SECURITY CONFIGURED",
                                   "Failed reading SAS block from card image.");
    }

    uint8_t solvedCnt = 0U;
    uint8_t vinCnt    = 0U;
    if (!secVaultIsSsaAuthorized(ssa, &solvedCnt, &vinCnt)) {
        cf.close();
        return fallbackToNvsOrFail("NO OFFLINE SECURITY CONFIGURED",
                                   "Open Offline NVS Setup or authorize tech2.bin first.");
    }

    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        cf.close();
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "VAULT PSRAM ERROR");
        return false;
    }

    SecVaultPayloadBase payBase{};
    memcpy(payBase.ssaBlock, ssa, sizeof(ssa));

    uint16_t xorFF01 = 0x0000U;
    bool ok68k = false;
    if (cf.size() >= (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN)) {
        cf.seek(SEC_TECH2_68K_OFFSET);
        if (cf.read(payBase.solver68k, SEC_TECH2_68K_LEN) == SEC_TECH2_68K_LEN) {
            ok68k = parse68kSolverBlock(payBase.solver68k, xorFF01);
        }
    }

    uint16_t chExtracted = 0U;
    if (cf.size() >= (SEC_TECH2_CH_OFFSET + (SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE))) {
        cf.seek(SEC_TECH2_CH_OFFSET);
        uint8_t rawCh[SEC_TECH2_CH_STRIDE];
        for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
            if (cf.read(rawCh, sizeof(rawCh)) != sizeof(rawCh)) break;
            SecVaultChannelRec& rec = payBase.channels[i];
            rec.reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
            rec.respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
            rec.reqLevel  = rawCh[0x1D];
            rec.keyLevel  = rawCh[0x1E];
            rec.secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
            chExtracted++;
        }
    }
    cf.close();

    bool hasExtTbl = hadNvsExt;
    if (hasExtTbl) {
        memcpy(rt->extTables, preservedExt, SEC_EXT_TABLES_BYTES);
    } else if (SD.exists(SEC_VAULT_EXT_TABLES_PATH)) {
        File tf = SD.open(SEC_VAULT_EXT_TABLES_PATH, FILE_READ);
        if (tf && tf.size() == SEC_EXT_TABLES_BYTES) {
            if (tf.read(rt->extTables, SEC_EXT_TABLES_BYTES) == SEC_EXT_TABLES_BYTES) {
                hasExtTbl = true;
            }
        }
        if (tf) tf.close();
    }

    SasCardInfo parsed{};
    sasParseSsaBuffer(ssa, parsed);

    SecVaultHeader hdr{};
    hdr.magic   = SEC_VAULT_MAGIC;
    hdr.version = SEC_VAULT_VERSION;
    hdr.flags   = SEC_VAULT_FLG_AUTHORIZED |
                  (ok68k ? SEC_VAULT_FLG_68K_OK : 0U) |
                  ((chExtracted == SEC_TECH2_CH_COUNT) ? SEC_VAULT_FLG_CH_OK : 0U) |
                  (hasExtTbl ? SEC_VAULT_FLG_EXT_TABLES : 0U) |
                  (hadNvsExt ? SEC_VAULT_FLG_NVS_OFFLINE : 0U);
    hdr.hwSalt     = computeDeviceVaultSalt();
    hdr.payloadLen = static_cast<uint32_t>(sizeof(SecVaultPayloadBase) + (hasExtTbl ? SEC_EXT_TABLES_BYTES : 0U));
    strncpy(hdr.activeVin, parsed.vin, sizeof(hdr.activeVin) - 1U);
    hdr.modelYear = sasIsValidVin17(parsed.vin) ? secDecodeSaabVinYear(parsed.vin[9]) : 0U;
    strncpy(hdr.tisSerial, parsed.tisSerial, sizeof(hdr.tisSerial) - 1U);
    strncpy(hdr.immoPin, parsed.code1, sizeof(hdr.immoPin) - 1U);
    strncpy(hdr.infoPin, parsed.code2, sizeof(hdr.infoPin) - 1U);
    hdr.solvedCount  = solvedCnt;
    hdr.vinSlotCount = vinCnt;
    hdr.channelCount = chExtracted;
    hdr.xorConstFF01 = xorFF01;

    rt->hdr          = hdr;
    rt->base         = payBase;
    rt->hasExtTables = hasExtTbl;
    rt->fromNvs      = true;
    rt->loaded       = true;

    uint8_t* outBuf = nullptr;
    size_t   totalBytes = 0U;
    if (serializeRuntimeToObfuscatedBlob(*rt, outBuf, totalBytes)) {
        (void)secNvsWriteVaultBlob(outBuf, totalBytes);
        if (boardHalSdMounted()) {
            ensureSecurityDirsNoLock();
            File wf = SD.open(SEC_VAULT_PATH, FILE_WRITE);
            if (wf) { wf.write(outBuf, totalBytes); wf.flush(); wf.close(); }
        }
        heap_caps_free(outBuf);
    }

    fillStatusFromRuntime(*rt, outStatus);
    return true;
}

bool secVaultSyncFromTech2(SecVaultStatus& outStatus, const char* explicitCardPath) {
    (void)sdEnsureMounted();
    Spi2Guard guard(true);
    return secVaultSyncFromTech2NoLock(outStatus, explicitCardPath);
}

bool secVaultEnsureLoaded(char* errOut, size_t errCap) {
    if (s_vaultPsram && s_vaultPsram->loaded) {
        return true;
    }
    if (loadVaultFromNvsInternal(errOut, errCap)) {
        return true;
    }
    if (!(boardHalSdMounted() || sdEnsureMounted())) {
        if (errOut && errCap) snprintf(errOut, errCap, "CONFIGURE OFFLINE NVS SETUP (NO SD MOUNTED)");
        return false;
    }
    {
        Spi2Guard guard(true);
        if (loadVaultFromSdNoLock(errOut, errCap)) {
            return true;
        }
    }
    // Lazy cold-boot SD -> sec_nvs auto-import if user booted directly into Gunk Modules
    // without opening Security Access first (handles sec_tables.bin / dllsecurity.dll / tech2.bin).
    static bool s_triedLazySdBuild = false;
    if (!s_triedLazySdBuild) {
        s_triedLazySdBuild = true;
        if (secVaultBuildNvsFromSd(errOut, errCap) && s_vaultPsram && s_vaultPsram->loaded) {
            return true;
        }
    }
    return false;
}

bool secVaultGetCachedStatus(SecVaultStatus& outStatus) {
    memset(&outStatus, 0, sizeof(outStatus));
    if (!secVaultEnsureLoaded(nullptr, 0U) || !s_vaultPsram || !s_vaultPsram->loaded) {
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO OFFLINE SECURITY CONFIGURED");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Open Offline NVS Setup or authorize tech2.bin first.");
        return false;
    }
    fillStatusFromRuntime(*s_vaultPsram, outStatus);
    return true;
}

bool secVaultLookupVinPins(const char* vin17, char immoOut[4], char infoOut[4]) {
    if (!vin17 || strlen(vin17) < 17U) return false;
    if (!secVaultEnsureLoaded(nullptr, 0U) || !s_vaultPsram || !s_vaultPsram->loaded) return false;

    const uint8_t* ssa = s_vaultPsram->base.ssaBlock;
    for (uint8_t i = 0U; i < 11U; ++i) {
        const uint8_t* slot = ssa + 0x14U + (i * 26U);
        if (!SsaRecordFmt::isValidVinSlot(slot)) continue;
        if (memcmp(slot, vin17, 17U) != 0) continue;
        bool okCodes = true;
        for (uint8_t k = 0U; k < 8U; ++k) {
            const uint8_t c = slot[18U + k];
            if (c < 0x20U || c >= 0x7FU || c == 0xFFU) { okCodes = false; break; }
        }
        if (!okCodes) continue;
        if (immoOut) memcpy(immoOut, slot + 18U, 4U);
        if (infoOut) memcpy(infoOut, slot + 22U, 4U);
        return true;
    }
    return false;
}

uint16_t secVaultLookupChannelAlgo(uint16_t reqId, uint16_t respId, uint8_t reqLevel) {
    if (!secVaultEnsureLoaded(nullptr, 0U) || !s_vaultPsram || !s_vaultPsram->loaded) {
        for (size_t i = 0U; i < sizeof(kFallbackChannels) / sizeof(kFallbackChannels[0]); ++i) {
            if (kFallbackChannels[i].reqId == reqId && kFallbackChannels[i].respId == respId) {
                return kFallbackChannels[i].algoId;
            }
        }
        return 0U;
    }
    uint16_t fallbackAlgo = 0U;
    for (uint16_t i = 0U; i < s_vaultPsram->hdr.channelCount && i < SEC_TECH2_CH_COUNT; ++i) {
        const SecVaultChannelRec& ch = s_vaultPsram->base.channels[i];
        if (ch.reqId == reqId && ch.respId == respId && ch.secAlgoId != 0U) {
            if (ch.reqLevel == reqLevel) return ch.secAlgoId;
            if (fallbackAlgo == 0U) fallbackAlgo = ch.secAlgoId;
        }
    }
    if (fallbackAlgo == 0U) {
        for (size_t i = 0U; i < sizeof(kFallbackChannels) / sizeof(kFallbackChannels[0]); ++i) {
            if (kFallbackChannels[i].reqId == reqId && kFallbackChannels[i].respId == respId) {
                return kFallbackChannels[i].algoId;
            }
        }
    }
    return fallbackAlgo;
}

bool secVaultCalcSeedKey(uint16_t seed, uint16_t algoId, uint16_t& keyOut,
                         char* errOut, size_t errCap) {
    keyOut = 0U;
    if (seed == 0x0000U) {
        keyOut = 0x0000U;
        return true;
    }

    if (!secVaultEnsureLoaded(errOut, errCap) || !s_vaultPsram || !s_vaultPsram->loaded) {
        if (errOut && errCap && errOut[0] == '\0') {
            snprintf(errOut, errCap, "OPEN OFFLINE NVS SETUP OR SECURITY ACCESS");
        }
        return false;
    }

    const SecVaultRuntime& rt = *s_vaultPsram;
    if (SsaRecordFmt::isBuiltin68kAlgo(algoId)) {
        keyOut = SsaRecordFmt::calcBuiltin68kSeedKey(seed, algoId, rt.hdr.xorConstFF01);
        return true;
    }

    const uint8_t* ssa = rt.base.ssaBlock;
    for (uint8_t i = 0U; i < 51U; ++i) {
        const uint8_t* st = ssa + 0x132U + (i * 8U);
        if (!SsaRecordFmt::isValidSeedSlot(st)) continue;
        const uint16_t slotAlgo = static_cast<uint16_t>((static_cast<uint16_t>(st[2]) << 8U) | st[3]);
        const uint16_t slotSeed = static_cast<uint16_t>((static_cast<uint16_t>(st[4]) << 8U) | st[5]);
        const uint16_t slotKey  = static_cast<uint16_t>((static_cast<uint16_t>(st[6]) << 8U) | st[7]);
        if (slotAlgo == algoId && slotSeed == seed && slotKey != 0x0000U && slotKey != 0xFFFFU) {
            keyOut = slotKey;
            return true;
        }
    }

    if (rt.hasExtTables) {
        const uint8_t* t0 = rt.extTables;
        const uint8_t* t1 = rt.extTables + 3328U;
        const uint8_t* t2 = rt.extTables + 6656U;
        keyOut = SsaRecordFmt::calcFourRoundFromTable(seed, algoId, t0, t1, t2);
        if (keyOut == 0x0000U) {
            if (errOut && errCap) snprintf(errOut, errCap, "ZERO KEY COMPUTED FOR ALGO 0x%04X", static_cast<unsigned>(algoId));
            return false;
        }
        return true;
    }

    if (errOut && errCap) {
        snprintf(errOut, errCap, "SEED 0x%04X NOT IN TECH2.BIN SAS (ALGO 0x%04X)",
                 static_cast<unsigned>(seed), static_cast<unsigned>(algoId));
    }
    return false;
}

bool secVaultSelfTest0365(char* errOut, size_t errCap) {
    if (!secVaultEnsureLoaded(errOut, errCap) || !s_vaultPsram || !s_vaultPsram->loaded) {
        if (errOut && errCap && errOut[0] == '\0') {
            snprintf(errOut, errCap, "SEC VAULT NOT LOADED - CHECK SECURITY ACCESS");
        }
        return false;
    }
    const SecVaultRuntime& rt = *s_vaultPsram;
    if (rt.hasExtTables) {
        // Ground-truth CIM 12842079AA ROM vector @ 0x0DAD2A / 0x0DADB4: seed 0x1234 -> key 0xDB24 (algo 0x0365)
        uint16_t k = 0U;
        if (!secVaultCalcSeedKey(0x1234U, 0x0365U, k, errOut, errCap) ||
            k == 0x0000U || k == 0xFFFFU || k == static_cast<uint16_t>(0x1234U + 0x4444U) || k != 0xDB24U) {
            if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT 0x0365 SELF-TEST FAILED (0x%04X)", static_cast<unsigned>(k));
            return false;
        }
        return true;
    }
    // Single-car tech2.bin SSA card fallback: verify at least one valid pre-solved 0x0365 slot exists (never +0x4444)
    const uint8_t* ssa = rt.base.ssaBlock;
    for (uint8_t i = 0U; i < 51U; ++i) {
        const uint8_t* st = ssa + 0x132U + (i * 8U);
        if (!SsaRecordFmt::isValidSeedSlot(st)) continue;
        const uint16_t slotAlgo = static_cast<uint16_t>((static_cast<uint16_t>(st[2]) << 8U) | st[3]);
        const uint16_t slotSeed = static_cast<uint16_t>((static_cast<uint16_t>(st[4]) << 8U) | st[5]);
        if (slotAlgo == 0x0365U && slotSeed != 0x0000U && slotSeed != 0xFFFFU) {
            uint16_t k = 0U;
            if (secVaultCalcSeedKey(slotSeed, 0x0365U, k, errOut, errCap) &&
                k != 0x0000U && k != 0xFFFFU && k != static_cast<uint16_t>(slotSeed + 0x4444U)) {
                return true;
            }
        }
    }
    if (errOut && errCap) snprintf(errOut, errCap, "NO 0x0365 CIM TABLES IN SEC VAULT");
    return false;
}
