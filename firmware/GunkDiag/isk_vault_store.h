/*
 * GunkDiag(TM) - /GUNKYstuff/ISK_VAULT/known_isks.json Multi-Car Hitag2 ISK Vault
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Automatically records (VIN + 6-byte Hitag2 ISK + programmed 32-bit key IDEs)
 * whenever any 512 B / 544 B CIM 93LC66A backup is saved on GunkDiag, enabling
 * instant lookup when pairing a key from another Saab into Gunk 5-ISK Slots #2..#5
 * without modifying stock 512 B 93LC66A or Key #1.
 */
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SD_MMC.h>
#include <ctype.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

#include "board_hal.h"
#include "cim_12842079_gunk_patches.h"

struct IskVaultEntry {
    char    vin[18];
    uint8_t isk6[6];
    uint8_t keyCount;
    uint8_t keyIds[5][4];
    char    source[32];
};

static constexpr const char* kGunkIskVaultDir  = "/GUNKYstuff/ISK_VAULT";
static constexpr const char* kGunkIskVaultPath = "/GUNKYstuff/ISK_VAULT/known_isks.json";
static constexpr size_t      kGunkIskVaultMax  = 48U;

inline bool iskVaultParseHexBytes(const char* hexStr, uint8_t* outBytes, size_t wantBytes) {
    if (!hexStr || !outBytes) return false;
    size_t gotNibbles = 0U;
    uint8_t cur = 0U;
    for (const char* p = hexStr; *p != '\0' && (gotNibbles / 2U) < wantBytes; ++p) {
        const char c = *p;
        if (c == ' ' || c == ':' || c == '-') continue;
        uint8_t nib = 0U;
        if (c >= '0' && c <= '9')      nib = static_cast<uint8_t>(c - '0');
        else if (c >= 'A' && c <= 'F') nib = static_cast<uint8_t>(10 + (c - 'A'));
        else if (c >= 'a' && c <= 'f') nib = static_cast<uint8_t>(10 + (c - 'a'));
        else return false;
        if ((gotNibbles & 1U) == 0U) {
            cur = static_cast<uint8_t>(nib << 4U);
        } else {
            outBytes[gotNibbles / 2U] = static_cast<uint8_t>(cur | nib);
        }
        gotNibbles++;
    }
    return (gotNibbles == wantBytes * 2U);
}

inline void iskVaultFormatHex(const uint8_t* bytes, size_t n, char* outHex, size_t cap) {
    if (!outHex || cap == 0U) return;
    size_t w = 0U;
    for (size_t i = 0U; i < n && (w + 2U) < cap; ++i) {
        snprintf(&outHex[w], cap - w, "%02X", static_cast<unsigned>(bytes[i]));
        w += 2U;
    }
    outHex[w] = '\0';
}

inline bool iskVaultIsIskNonBlank(const uint8_t isk6[6]) {
    if (!isk6) return false;
    bool allZero = true, allFf = true;
    for (int i = 0; i < 6; ++i) {
        if (isk6[i] != 0x00U) allZero = false;
        if (isk6[i] != 0xFFU) allFf   = false;
    }
    return !allZero && !allFf;
}

inline bool iskVaultIsIdeNonBlank(const uint8_t ide4[4]) {
    if (!ide4) return false;
    const bool z = (ide4[0] == 0U && ide4[1] == 0U && ide4[2] == 0U && ide4[3] == 0U);
    const bool f = (ide4[0] == 0xFFU && ide4[1] == 0xFFU && ide4[2] == 0xFFU && ide4[3] == 0xFFU);
    return !z && !f;
}

inline size_t iskVaultReadJsonOnly(IskVaultEntry* outEntries, size_t maxEntries) {
    if (!outEntries || maxEntries == 0U) return 0U;
    if (!(boardHalSdMounted() || boardHalReprobeSdNow())) return 0U;
    if (!SD_MMC.exists(kGunkIskVaultPath)) return 0U;

    fs::File f = SD_MMC.open(kGunkIskVaultPath, FILE_READ);
    if (!f) return 0U;
    const size_t fsz = f.size();
    if (fsz == 0U || fsz > 65536U) {
        f.close();
        return 0U;
    }
    char* jbuf = static_cast<char*>(heap_caps_malloc(fsz + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!jbuf) jbuf = static_cast<char*>(malloc(fsz + 1U));
    if (!jbuf) {
        f.close();
        return 0U;
    }
    const size_t rd = boardHalSdReadChunked(f, reinterpret_cast<uint8_t*>(jbuf), fsz);
    f.close();
    jbuf[rd] = '\0';

    JsonDocument doc;
    const DeserializationError derr = deserializeJson(doc, jbuf);
    free(jbuf);
    if (derr) return 0U;

    JsonArray arr = doc["known_isks"].is<JsonArray>() ? doc["known_isks"].as<JsonArray>()
                                                      : doc.as<JsonArray>();
    if (arr.isNull()) return 0U;

    size_t count = 0U;
    for (JsonObject obj : arr) {
        if (count >= maxEntries) break;
        const char* vStr = obj["vin"] | "";
        const char* iStr = obj["isk"] | "";
        uint8_t parsedIsk[6]{};
        if (!iskVaultParseHexBytes(iStr, parsedIsk, 6U) || !iskVaultIsIskNonBlank(parsedIsk)) {
            continue;
        }
        IskVaultEntry& dst = outEntries[count];
        memset(&dst, 0, sizeof(dst));
        strncpy(dst.vin, (vStr && vStr[0]) ? vStr : "DONOR_CIM", sizeof(dst.vin) - 1U);
        memcpy(dst.isk6, parsedIsk, 6U);
        const char* srcStr = obj["source"] | "known_isks.json";
        strncpy(dst.source, srcStr, sizeof(dst.source) - 1U);

        if (obj["keys"].is<JsonArray>()) {
            for (JsonVariant kv : obj["keys"].as<JsonArray>()) {
                if (dst.keyCount >= 5U) break;
                const char* kHex = kv.as<const char*>();
                uint8_t kid[4]{};
                if (iskVaultParseHexBytes(kHex, kid, 4U) && iskVaultIsIdeNonBlank(kid)) {
                    memcpy(dst.keyIds[dst.keyCount++], kid, 4U);
                }
            }
        }
        count++;
    }
    return count;
}

inline bool iskVaultWriteJson(const IskVaultEntry* entries, size_t count) {
    if (!(boardHalSdMounted() || boardHalReprobeSdNow())) return false;
    if (!SD_MMC.exists("/GUNKYstuff"))     (void)SD_MMC.mkdir("/GUNKYstuff");
    if (!SD_MMC.exists(kGunkIskVaultDir))  (void)SD_MMC.mkdir(kGunkIskVaultDir);

    JsonDocument doc;
    doc["schema"] = 1;
    JsonArray arr = doc["known_isks"].to<JsonArray>();
    for (size_t i = 0U; i < count; ++i) {
        const IskVaultEntry& e = entries[i];
        if (!iskVaultIsIskNonBlank(e.isk6)) continue;
        JsonObject o = arr.add<JsonObject>();
        o["vin"] = e.vin[0] ? e.vin : "DONOR_CIM";
        char iskHex[16]{};
        iskVaultFormatHex(e.isk6, 6U, iskHex, sizeof(iskHex));
        o["isk"] = iskHex;
        if (e.source[0]) o["source"] = e.source;
        JsonArray ka = o["keys"].to<JsonArray>();
        for (uint8_t k = 0U; k < e.keyCount && k < 5U; ++k) {
            if (!iskVaultIsIdeNonBlank(e.keyIds[k])) continue;
            char kHex[12]{};
            iskVaultFormatHex(e.keyIds[k], 4U, kHex, sizeof(kHex));
            ka.add(kHex);
        }
    }

    String jsonOut;
    serializeJsonPretty(doc, jsonOut);
    const char* tmpPath = "/GUNKYstuff/ISK_VAULT/known_isks.tmp";
    if (SD_MMC.exists(tmpPath)) (void)SD_MMC.remove(tmpPath);
    fs::File wf = SD_MMC.open(tmpPath, FILE_WRITE);
    if (!wf) return false;
    const size_t nBytes = jsonOut.length();
    const size_t wr = boardHalSdWriteChunked(wf, reinterpret_cast<const uint8_t*>(jsonOut.c_str()), nBytes);
    wf.flush();
    wf.close();
    if (wr != nBytes) {
        (void)SD_MMC.remove(tmpPath);
        return false;
    }
    if (SD_MMC.exists(kGunkIskVaultPath)) (void)SD_MMC.remove(kGunkIskVaultPath);
    return SD_MMC.rename(tmpPath, kGunkIskVaultPath);
}

inline bool iskVaultUpsertEntry(const IskVaultEntry& inEntry) {
    if (!iskVaultIsIskNonBlank(inEntry.isk6)) return false;
    if (!(boardHalSdMounted() || boardHalReprobeSdNow())) return false;

    IskVaultEntry* list = static_cast<IskVaultEntry*>(
        heap_caps_calloc(kGunkIskVaultMax, sizeof(IskVaultEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!list) list = static_cast<IskVaultEntry*>(calloc(kGunkIskVaultMax, sizeof(IskVaultEntry)));
    if (!list) return false;

    size_t cnt = iskVaultReadJsonOnly(list, kGunkIskVaultMax);
    bool updated = false;
    for (size_t i = 0U; i < cnt; ++i) {
        const bool sameVin = (inEntry.vin[0] && strcmp(inEntry.vin, "BENCH") != 0 &&
                              strcmp(inEntry.vin, "DONOR_CIM") != 0 &&
                              strcasecmp(list[i].vin, inEntry.vin) == 0);
        const bool sameIsk = (memcmp(list[i].isk6, inEntry.isk6, 6U) == 0);
        if (sameVin || sameIsk) {
            if (inEntry.vin[0] && strcmp(inEntry.vin, "BENCH") != 0) {
                strncpy(list[i].vin, inEntry.vin, sizeof(list[i].vin) - 1U);
            }
            memcpy(list[i].isk6, inEntry.isk6, 6U);
            if (inEntry.source[0]) {
                strncpy(list[i].source, inEntry.source, sizeof(list[i].source) - 1U);
            }
            for (uint8_t k = 0U; k < inEntry.keyCount && k < 5U; ++k) {
                if (!iskVaultIsIdeNonBlank(inEntry.keyIds[k])) continue;
                bool existsKey = false;
                for (uint8_t ek = 0U; ek < list[i].keyCount && ek < 5U; ++ek) {
                    if (memcmp(list[i].keyIds[ek], inEntry.keyIds[k], 4U) == 0) {
                        existsKey = true;
                        break;
                    }
                }
                if (!existsKey && list[i].keyCount < 5U) {
                    memcpy(list[i].keyIds[list[i].keyCount++], inEntry.keyIds[k], 4U);
                }
            }
            updated = true;
            break;
        }
    }
    if (!updated) {
        if (cnt < kGunkIskVaultMax) {
            list[cnt++] = inEntry;
        } else {
            memmove(&list[0], &list[1], (kGunkIskVaultMax - 1U) * sizeof(IskVaultEntry));
            list[kGunkIskVaultMax - 1U] = inEntry;
        }
    }
    const bool ok = iskVaultWriteJson(list, cnt);
    memset(list, 0, kGunkIskVaultMax * sizeof(IskVaultEntry));
    free(list);
    return ok;
}

inline bool iskVaultUpsertFrom512(const char* hintVin,
                                  const uint8_t* rawOrPlain,
                                  size_t len,
                                  const char* sourceTag = "CIM_BACKUP") {
    if (!rawOrPlain || (len != 512U && len != 544U)) return false;
    uint8_t isk6[6]{};
    char decodedVin[18]{};
    uint8_t keys[5][4]{};
    uint8_t keyCnt = 0U;
    std::wstring wErr;
    if (!gd_studio::cim_patches::extractNativeIsk6From512Backup(
            rawOrPlain, len, isk6, decodedVin, keys, keyCnt, wErr)) {
        memset(isk6, 0, sizeof(isk6));
        return false;
    }
    IskVaultEntry ent{};
    if (decodedVin[0] && strlen(decodedVin) == 17U) {
        strncpy(ent.vin, decodedVin, sizeof(ent.vin) - 1U);
    } else if (hintVin && hintVin[0]) {
        strncpy(ent.vin, hintVin, sizeof(ent.vin) - 1U);
    } else {
        strcpy(ent.vin, "DONOR_CIM");
    }
    memcpy(ent.isk6, isk6, 6U);
    memset(isk6, 0, sizeof(isk6));
    for (uint8_t k = 0U; k < 5U; ++k) {
        if (iskVaultIsIdeNonBlank(keys[k]) && ent.keyCount < 5U) {
            memcpy(ent.keyIds[ent.keyCount++], keys[k], 4U);
        }
    }
    strncpy(ent.source, sourceTag ? sourceTag : "CIM_BACKUP", sizeof(ent.source) - 1U);
    const bool ok = iskVaultUpsertEntry(ent);
    memset(&ent, 0, sizeof(ent));
    return ok;
}

// Loads /GUNKYstuff/ISK_VAULT/known_isks.json AND auto-indexes any 512B/544B CIM backups on SD
inline size_t iskVaultLoadAll(IskVaultEntry* outEntries, size_t maxEntries) {
    if (!outEntries || maxEntries == 0U) return 0U;
    if (!(boardHalSdMounted() || boardHalReprobeSdNow())) return 0U;

    auto scanFlatBackupDir = [&](const char* dirPath) {
        if (!SD_MMC.exists(dirPath)) return;
        fs::File dir = SD_MMC.open(dirPath);
        if (!dir || !dir.isDirectory()) {
            if (dir) dir.close();
            return;
        }
        uint8_t buf[544]{};
        for (;;) {
            fs::File ent = dir.openNextFile();
            if (!ent) break;
            if (!ent.isDirectory()) {
                const size_t sz = ent.size();
                if (sz == 512U || sz == 544U) {
                    const char* nm = ent.name();
                    const char* leaf = nm ? strrchr(nm, '/') : nullptr;
                    leaf = leaf ? (leaf + 1) : (nm ? nm : "backup.bin");
                    if (leaf[0] != '.' && boardHalSdReadChunked(ent, buf, sz) == sz) {
                        (void)iskVaultUpsertFrom512(nullptr, buf, sz, leaf);
                    }
                }
            }
            ent.close();
        }
        memset(buf, 0, sizeof(buf));
        dir.close();
    };

    scanFlatBackupDir("/GUNKYstuff/BACKUPS");
    scanFlatBackupDir("/CIM_BACKUPS");
    scanFlatBackupDir("/CIM_EEPROM/BACKUPS");

    if (SD_MMC.exists("/BACKUPS/CIM")) {
        fs::File root = SD_MMC.open("/BACKUPS/CIM");
        if (root && root.isDirectory()) {
            uint8_t buf[544]{};
            for (;;) {
                fs::File sub = root.openNextFile();
                if (!sub) break;
                if (sub.isDirectory()) {
                    const char* nm = sub.name();
                    const char* leaf = nm ? strrchr(nm, '/') : nullptr;
                    leaf = leaf ? (leaf + 1) : nm;
                    if (leaf && leaf[0] != '.') {
                        char pUnm[128]{};
                        snprintf(pUnm, sizeof(pUnm), "/BACKUPS/CIM/%s/eeprom_unmasked512.bin", leaf);
                        if (SD_MMC.exists(pUnm)) {
                            fs::File uf = SD_MMC.open(pUnm, FILE_READ);
                            if (uf && uf.size() == 512U && boardHalSdReadChunked(uf, buf, 512U) == 512U) {
                                (void)iskVaultUpsertFrom512(nullptr, buf, 512U, leaf);
                            }
                            if (uf) uf.close();
                        }
                    }
                }
                sub.close();
            }
            memset(buf, 0, sizeof(buf));
            root.close();
        }
    }

    return iskVaultReadJsonOnly(outEntries, maxEntries);
}

inline int iskVaultMatchByIde(const IskVaultEntry* entries, size_t count, const uint8_t ide4[4]) {
    if (!entries || !iskVaultIsIdeNonBlank(ide4)) return -1;
    for (size_t i = 0U; i < count; ++i) {
        for (uint8_t k = 0U; k < entries[i].keyCount && k < 5U; ++k) {
            if (memcmp(entries[i].keyIds[k], ide4, 4U) == 0) {
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}
