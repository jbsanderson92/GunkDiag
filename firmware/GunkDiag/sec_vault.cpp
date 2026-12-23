// =============================================================================
// sec_vault.cpp - tech2.bin-Derived GMLAN $27 Security Cipher Vault (OPI PSRAM)
// =============================================================================
#include "sec_vault.h"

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
    bool               loaded;
    SecVaultHeader     hdr;
    SecVaultPayloadBase base;
    bool               hasExtTables;
    uint8_t            extTables[SEC_EXT_TABLES_BYTES];
};

portMUX_TYPE     s_vaultSpin = portMUX_INITIALIZER_UNLOCKED;
SecVaultRuntime* s_vaultPsram = nullptr;   // Allocated dynamically in OPI PSRAM (zero static DRAM table bloat)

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
    h ^= 0x53414142UL; // 'SAAB'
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
    // Verify 68020 t3apps.dwn $27 dispatcher signature @ 0x0050AD66:
    //   +0x0C: 0C 40 FF 00 (CMPI.W #$FF00, D0)
    //   +0x12: 0C 40 FF 01 (CMPI.W #$FF01, D0)
    //   +0x18: 0C 40 FF 02 (CMPI.W #$FF02, D0)
    //   +0x26: 30 3C XX XX (MOVE.W #imm16, D0)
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

bool loadVaultFromSdNoLock(char* errOut, size_t errCap) {
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT PSRAM ALLOC FAILED");
        return false;
    }
    if (!SD.exists(SEC_VAULT_PATH)) {
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN");
        return false;
    }
    File f = SD.open(SEC_VAULT_PATH, FILE_READ);
    if (!f) {
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN");
        return false;
    }
    const size_t fsz = f.size();
    const size_t minSz = sizeof(SecVaultHeader) + sizeof(SecVaultPayloadBase) + sizeof(uint32_t);
    const size_t maxSz = minSz + SEC_EXT_TABLES_BYTES;
    if (fsz < minSz || fsz > maxSz) {
        f.close();
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "INVALID SEC_VAULT.BIN SIZE - RE-OPEN SECURITY ACCESS");
        return false;
    }

    uint8_t* raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!raw) raw = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_8BIT));
    if (!raw) {
        f.close();
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "SEC VAULT BUFFER OOM");
        return false;
    }
    const size_t got = f.read(raw, fsz);
    f.close();
    if (got != fsz) {
        heap_caps_free(raw);
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "SEC_VAULT.BIN READ ERROR");
        return false;
    }

    SecVaultHeader hdr{};
    memcpy(&hdr, raw, sizeof(hdr));
    uint32_t storedCrc = 0U;
    memcpy(&storedCrc, raw + fsz - sizeof(uint32_t), sizeof(uint32_t));
    const uint32_t calcCrc = crc32Update(0U, raw, fsz - sizeof(uint32_t));

    const size_t expectedPayLen = sizeof(SecVaultPayloadBase) +
                                  (((hdr.flags & SEC_VAULT_FLG_EXT_TABLES) != 0U) ? SEC_EXT_TABLES_BYTES : 0U);
    if (hdr.magic != SEC_VAULT_MAGIC ||
        hdr.version != SEC_VAULT_VERSION ||
        (hdr.flags & SEC_VAULT_FLG_AUTHORIZED) == 0U ||
        hdr.payloadLen != expectedPayLen ||
        (sizeof(SecVaultHeader) + hdr.payloadLen + sizeof(uint32_t)) != fsz ||
        storedCrc != calcCrc ||
        hdr.hwSalt != computeDeviceVaultSalt()) {
        heap_caps_free(raw);
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN");
        return false;
    }

    uint8_t* pay = raw + sizeof(SecVaultHeader);
    xorObfuscateVaultPayload(pay, hdr.payloadLen, hdr.hwSalt);

    SecVaultPayloadBase decodedBase{};
    memcpy(&decodedBase, pay, sizeof(decodedBase));
    if (!secVaultIsSsaAuthorized(decodedBase.ssaBlock)) {
        heap_caps_free(raw);
        rt->loaded = false;
        if (errOut && errCap) snprintf(errOut, errCap, "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN");
        return false;
    }

    rt->hdr          = hdr;
    rt->base         = decodedBase;
    rt->hasExtTables = (hdr.flags & SEC_VAULT_FLG_EXT_TABLES) != 0U;
    if (rt->hasExtTables) {
        memcpy(rt->extTables, pay + sizeof(SecVaultPayloadBase), SEC_EXT_TABLES_BYTES);
    } else {
        memset(rt->extTables, 0, sizeof(rt->extTables));
    }
    rt->loaded = true;
    heap_caps_free(raw);
    return true;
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
    const uint32_t shotsRaw = (static_cast<uint32_t>(rt.base.ssaBlock[0x0E]) << 24U) |
                              (static_cast<uint32_t>(rt.base.ssaBlock[0x0F]) << 16U) |
                              (static_cast<uint32_t>(rt.base.ssaBlock[0x10]) << 8U)  |
                              static_cast<uint32_t>(rt.base.ssaBlock[0x11]);
    out.freeShotsLeft = static_cast<uint8_t>(__builtin_popcount(shotsRaw & 0x0000FFFFUL));
    snprintf(out.bannerTitle, sizeof(out.bannerTitle), "VAULT READY");
    if (out.modelYear > 0U) {
        snprintf(out.bannerSub, sizeof(out.bannerSub), "MY%u %s · %u KEYS · TIS %s",
                 static_cast<unsigned>(out.modelYear), out.activeVin,
                 static_cast<unsigned>(out.solvedCount), out.tisSerial);
    } else {
        snprintf(out.bannerSub, sizeof(out.bannerSub), "%s · %u KEYS · TIS %s",
                 out.activeVin, static_cast<unsigned>(out.solvedCount), out.tisSerial);
    }
}

} // namespace

bool secVaultIsSsaAuthorized(const uint8_t* ssa, uint8_t* outSolved, uint8_t* outVinCount) {
    if (outSolved)   *outSolved   = 0U;
    if (outVinCount) *outVinCount = 0U;
    if (!ssa) return false;

    // Must carry POST_AUTH header 0xB1 0x00 + valid non-zero TIS serial ('S' + 9 digits, e.g. "S000310723")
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

    char cardPath[64] = "";
    if (explicitCardPath && explicitCardPath[0]) {
        strncpy(cardPath, explicitCardPath, sizeof(cardPath) - 1U);
    } else if (!sasFindTech2CardPathNoLock(cardPath, sizeof(cardPath))) {
        secVaultInvalidateCache();
        if (SD.exists(SEC_VAULT_PATH)) SD.remove(SEC_VAULT_PATH);
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO SECURITY ACCESS ON TECH2.BIN");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Place authorized tech2.bin in /tech2/ or load a vehicle from Backups.");
        return false;
    }

    outStatus.cardFound = true;
    const char* slash = strrchr(cardPath, '/');
    strncpy(outStatus.cardName, slash ? (slash + 1) : cardPath, sizeof(outStatus.cardName) - 1U);

    File cf = SD.open(cardPath, FILE_READ);
    if (!cf || cf.size() < (SsaRecordFmt::SSA_OFFSET + SsaRecordFmt::SSA_LEN)) {
        if (cf) cf.close();
        secVaultInvalidateCache();
        if (SD.exists(SEC_VAULT_PATH)) SD.remove(SEC_VAULT_PATH);
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO SECURITY ACCESS ON TECH2.BIN");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Authorize tech2.bin via TIS/GlobalTIS first, or load a saved vehicle from Backups.");
        return false;
    }

    uint8_t ssa[SsaRecordFmt::SSA_LEN];
    cf.seek(SsaRecordFmt::SSA_OFFSET);
    if (cf.read(ssa, sizeof(ssa)) != sizeof(ssa)) {
        cf.close();
        secVaultInvalidateCache();
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO SECURITY ACCESS ON TECH2.BIN");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Failed reading SAS block @ 0x00FE0000 from tech2.bin.");
        return false;
    }

    uint8_t solvedCnt = 0U;
    uint8_t vinCnt    = 0U;
    if (!secVaultIsSsaAuthorized(ssa, &solvedCnt, &vinCnt)) {
        cf.close();
        // Unauthorized tech2.bin: NEVER generate /SECURITY/sec_vault.bin, and remove stale vault if present
        secVaultInvalidateCache();
        if (SD.exists(SEC_VAULT_PATH)) {
            SD.remove(SEC_VAULT_PATH);
        }
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO SECURITY ACCESS ON TECH2.BIN");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Authorize tech2.bin via TIS/GlobalTIS first, or load a saved vehicle from Backups.");
        return false;
    }

    // Valid Security Access found on tech2.bin! Extract SAS block + 68k $27 solver + 193 channel records.
    SecVaultRuntime* rt = ensurePsramRuntimeSlot();
    if (!rt) {
        cf.close();
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "VAULT PSRAM ERROR");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub), "Out of PSRAM allocating Security Vault.");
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

    bool hasExtTbl = false;
    if (SD.exists(SEC_VAULT_EXT_TABLES_PATH)) {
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
                  (hasExtTbl ? SEC_VAULT_FLG_EXT_TABLES : 0U);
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

    const size_t totalBytes = sizeof(SecVaultHeader) + hdr.payloadLen + sizeof(uint32_t);
    uint8_t* outBuf = static_cast<uint8_t*>(heap_caps_malloc(totalBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!outBuf) outBuf = static_cast<uint8_t*>(heap_caps_malloc(totalBytes, MALLOC_CAP_8BIT));
    if (!outBuf) {
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "VAULT WRITE OOM");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub), "Unable to allocate vault staging buffer.");
        return false;
    }

    memcpy(outBuf, &hdr, sizeof(hdr));
    uint8_t* payDst = outBuf + sizeof(SecVaultHeader);
    memcpy(payDst, &payBase, sizeof(payBase));
    if (hasExtTbl) {
        memcpy(payDst + sizeof(payBase), rt->extTables, SEC_EXT_TABLES_BYTES);
    }
    xorObfuscateVaultPayload(payDst, hdr.payloadLen, hdr.hwSalt);
    const uint32_t crc = crc32Update(0U, outBuf, sizeof(SecVaultHeader) + hdr.payloadLen);
    memcpy(outBuf + sizeof(SecVaultHeader) + hdr.payloadLen, &crc, sizeof(crc));

    ensureSecurityDirsNoLock();
    File wf = SD.open(SEC_VAULT_PATH, FILE_WRITE);
    size_t wr = 0U;
    if (wf) {
        wr = wf.write(outBuf, totalBytes);
        wf.flush();
        wf.close();
    }
    heap_caps_free(outBuf);

    if (wr != totalBytes) {
        rt->loaded = false;
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "VAULT SD WRITE FAILED");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub), "Could not write /SECURITY/sec_vault.bin.");
        return false;
    }

    rt->hdr          = hdr;
    rt->base         = payBase;
    rt->hasExtTables = hasExtTbl;
    rt->loaded       = true;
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
    if (!sdEnsureMounted()) {
        if (errOut && errCap) snprintf(errOut, errCap, "SD CARD NOT MOUNTED FOR SEC VAULT");
        return false;
    }
    Spi2Guard guard(true);
    return loadVaultFromSdNoLock(errOut, errCap);
}

bool secVaultGetCachedStatus(SecVaultStatus& outStatus) {
    memset(&outStatus, 0, sizeof(outStatus));
    if (!secVaultEnsureLoaded(nullptr, 0U) || !s_vaultPsram || !s_vaultPsram->loaded) {
        snprintf(outStatus.bannerTitle, sizeof(outStatus.bannerTitle), "NO SECURITY ACCESS ON TECH2.BIN");
        snprintf(outStatus.bannerSub, sizeof(outStatus.bannerSub),
                 "Authorize tech2.bin via TIS/GlobalTIS first, or load a saved vehicle from Backups.");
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
    if (!secVaultEnsureLoaded(nullptr, 0U) || !s_vaultPsram || !s_vaultPsram->loaded) return 0U;
    uint16_t fallbackAlgo = 0U;
    for (uint16_t i = 0U; i < s_vaultPsram->hdr.channelCount && i < SEC_TECH2_CH_COUNT; ++i) {
        const SecVaultChannelRec& ch = s_vaultPsram->base.channels[i];
        if (ch.reqId == reqId && ch.respId == respId && ch.secAlgoId != 0U) {
            if (ch.reqLevel == reqLevel) return ch.secAlgoId;
            if (fallbackAlgo == 0U) fallbackAlgo = ch.secAlgoId;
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
            snprintf(errOut, errCap, "OPEN SECURITY ACCESS WITH AUTHORIZED TECH2.BIN");
        }
        return false;
    }

    const SecVaultRuntime& rt = *s_vaultPsram;
    // 1. 68k t3apps.dwn @ 0x0050AD66 built-in GMLAN $27 algorithms (extracted xorConstFF01)
    if (SsaRecordFmt::isBuiltin68kAlgo(algoId)) {
        keyOut = SsaRecordFmt::calcBuiltin68kSeedKey(seed, algoId, rt.hdr.xorConstFF01);
        return true;
    }

    // 2. Exact (algoId, seed16) -> key16 match from tech2.bin's authorized SAS block @ 0x00FE0132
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

    // 3. Optional external SD table pack (/SECURITY/sec_tables.bin packed into vault)
    if (rt.hasExtTables) {
        const uint8_t* t0 = rt.extTables;
        const uint8_t* t1 = rt.extTables + 3328U;
        const uint8_t* t2 = rt.extTables + 6656U;
        keyOut = SsaRecordFmt::calcFourRoundFromTable(seed, algoId, t0, t1, t2);
        return true;
    }

    if (errOut && errCap) {
        snprintf(errOut, errCap, "SEED 0x%04X NOT IN TECH2.BIN SAS (ALGO 0x%04X)",
                 static_cast<unsigned>(seed), static_cast<unsigned>(algoId));
    }
    return false;
}
