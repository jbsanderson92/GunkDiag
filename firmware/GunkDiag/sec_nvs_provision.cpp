/*
 * GunkDiag(TM) - Internal NVS Security Store & On-Device PSRAM USB File Collector
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "sec_nvs_provision.h"

#include "board_hal.h"
#include "boot_handoff.h"
#include "display_hw.h"
#include "games/game_boot.h"
#include "sec_vault.h"
#include "ssa_record_types.h"
#include "ui_theme.h"

#include <LovyanGFX.hpp>
#include <Preferences.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <nvs_flash.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/soc_caps.h"
#include "sdkconfig.h"

#if defined(SOC_USB_OTG_SUPPORTED) && SOC_USB_OTG_SUPPORTED && \
    defined(CONFIG_TINYUSB_ENABLED) && CONFIG_TINYUSB_ENABLED && \
    defined(CONFIG_TINYUSB_MSC_ENABLED) && CONFIG_TINYUSB_MSC_ENABLED
  #define GD_SEC_USB_MSC_OK 1
  #include <USB.h>
  #include <USBMSC.h>
#else
  #define GD_SEC_USB_MSC_OK 0
#endif

#ifndef GD_USB_GUARDS_GLOBAL
  #define GD_USB_GUARDS_GLOBAL 0
#endif

namespace {

static constexpr const char* kSecPartName = "sec_nvs";
static constexpr const char* kSecNsName   = "gd_secv";
static constexpr uint32_t    kSecNvsMagic = 0x31564E53UL;
static constexpr size_t      kChunkMax    = 3600U;
static constexpr size_t      kMaxVaultLen = 18000U;

int8_t s_secPartState = -1;
int8_t s_cachedHasNvs = -1;

bool openSecPrefs(Preferences& prefs, bool readOnly) {
    if (s_secPartState < 0) {
        esp_err_t err = nvs_flash_init_partition(kSecPartName);
        if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            (void)nvs_flash_erase_partition(kSecPartName);
            err = nvs_flash_init_partition(kSecPartName);
        }
        s_secPartState = (err == ESP_OK) ? 1 : 0;
    }
    if (s_secPartState == 1) {
        if (prefs.begin(kSecNsName, readOnly, kSecPartName)) {
            return true;
        }
    }
    return prefs.begin(kSecNsName, readOnly);
}

} // namespace

bool secNvsHasStoredVault() {
    if (s_cachedHasNvs >= 0) {
        return s_cachedHasNvs == 1;
    }
    Preferences prefs;
    if (!openSecPrefs(prefs, true)) {
        s_cachedHasNvs = 0;
        return false;
    }
    const uint32_t mg  = prefs.getULong("magic", 0U);
    const uint32_t len = prefs.getULong("len", 0U);
    prefs.end();
    const bool ok = (mg == kSecNvsMagic) && (len >= sizeof(SecVaultHeader)) && (len <= kMaxVaultLen);
    s_cachedHasNvs = ok ? 1 : 0;
    return ok;
}

bool secNvsReadVaultBlob(uint8_t*& outBuf, size_t& outLen) {
    outBuf = nullptr;
    outLen = 0U;

    Preferences prefs;
    if (!openSecPrefs(prefs, true)) {
        s_cachedHasNvs = 0;
        return false;
    }
    const uint32_t mg  = prefs.getULong("magic", 0U);
    const uint32_t len = prefs.getULong("len", 0U);
    const uint8_t  cnt = prefs.getUChar("chunks", 0U);
    if (mg != kSecNvsMagic || len < sizeof(SecVaultHeader) || len > kMaxVaultLen || cnt == 0U || cnt > 6U) {
        prefs.end();
        s_cachedHasNvs = 0;
        return false;
    }

    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) buf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_8BIT));
    if (!buf) {
        prefs.end();
        return false;
    }

    size_t gotTotal = 0U;
    for (uint8_t i = 0U; i < cnt && gotTotal < len; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "c%u", static_cast<unsigned>(i));
        const size_t want = ((len - gotTotal) < kChunkMax) ? (len - gotTotal) : kChunkMax;
        const size_t got  = prefs.getBytes(key, buf + gotTotal, want);
        if (got != want) {
            heap_caps_free(buf);
            prefs.end();
            return false;
        }
        gotTotal += got;
    }
    prefs.end();

    if (gotTotal != len) {
        heap_caps_free(buf);
        return false;
    }
    s_cachedHasNvs = 1;
    outBuf = buf;
    outLen = len;
    return true;
}

bool secNvsWriteVaultBlob(const uint8_t* buf, size_t len) {
    if (!buf || len < sizeof(SecVaultHeader) || len > kMaxVaultLen) return false;

    Preferences prefs;
    if (!openSecPrefs(prefs, false)) return false;
    prefs.clear();

    size_t  off = 0U;
    uint8_t idx = 0U;
    while (off < len) {
        char key[8];
        snprintf(key, sizeof(key), "c%u", static_cast<unsigned>(idx));
        const size_t chunk = ((len - off) < kChunkMax) ? (len - off) : kChunkMax;
        if (prefs.putBytes(key, buf + off, chunk) != chunk) {
            prefs.clear();
            prefs.end();
            s_cachedHasNvs = 0;
            return false;
        }
        off += chunk;
        idx++;
    }

    prefs.putUChar("chunks", idx);
    prefs.putULong("len", static_cast<uint32_t>(len));
    prefs.putULong("magic", kSecNvsMagic);
    prefs.end();

    s_cachedHasNvs = 1;
    return true;
}

bool secNvsClearVaultBlob() {
    Preferences prefs;
    if (s_secPartState != 0) {
        (void)nvs_flash_init_partition(kSecPartName);
        if (prefs.begin(kSecNsName, false, kSecPartName)) {
            prefs.clear();
            prefs.end();
        }
    }
    if (prefs.begin(kSecNsName, false)) {
        prefs.clear();
        prefs.end();
    }
    s_cachedHasNvs = 0;
    return true;
}

namespace {

static constexpr uint32_t kRamSecSize  = 512U;
static constexpr uint32_t kRamRsvdSecs = 1U;
static constexpr uint32_t kRamNumFats  = 2U;
static constexpr uint32_t kRamRootEnts = 512U;
static constexpr uint32_t kRamRootSecs = (kRamRootEnts * 32U) / kRamSecSize;

// 8 MB primary FAT16 layout (16,384 sectors, 64 FAT sectors -> 16,223 clusters)
static constexpr uint32_t kRam8MbTotalSecs = 16384U;
static constexpr uint32_t kRam8MbFatSecs   = 64U;

// 2 MB fallback FAT16 layout (4,352 sectors, 18 FAT sectors -> 4,283 clusters >= 4085 FAT16 floor)
static constexpr uint32_t kRam2MbTotalSecs = 4352U;
static constexpr uint32_t kRam2MbFatSecs   = 18U;

// Optional 10,820-byte Tech2Win card slice magic ('T2SL') written by COLLECT_FILES.BAT
static constexpr uint32_t kT2SliceMagic = 0x4C533254UL;
static constexpr size_t   kT2SliceBytes = 4U + SEC_TECH2_68K_LEN + (SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE) + SsaRecordFmt::SSA_LEN;

uint8_t*              s_ramDisk      = nullptr;
uint32_t              s_ramTotalSecs = kRam8MbTotalSecs;
uint32_t              s_ramFatSecs   = kRam8MbFatSecs;
uint32_t              s_ramDataLba0  = kRamRsvdSecs + (kRamNumFats * kRam8MbFatSecs) + kRamRootSecs;
size_t                s_ramDiskBytes = static_cast<size_t>(kRam8MbTotalSecs) * kRamSecSize;

SemaphoreHandle_t     s_ramMutex     = nullptr;
std::atomic<bool>     s_ramMounted{false};
std::atomic<uint32_t> s_ramWriteCnt{0U};
std::atomic<uint32_t> s_ramLastWrMs{0U};
uint32_t              s_checkedWrCnt = 0U;

static const char kReadmeTxt[] =
    "GunkDiag(TM) - Offline NVS Setup & USB File Collector\r\n"
    "=====================================================\r\n\r\n"
    "OPTION A - AUTOMATIC COLLECTION (WINDOWS):\r\n"
    "  1. Double-click COLLECT_FILES.BAT on this GUNK_SETUP drive.\r\n"
    "  2. Plain standard Windows copy / tar / Expand-Archive commands\r\n"
    "     copy your local TIS/SPS dllsecurity.dll (or sec_tables.bin /\r\n"
    "     sec_vault.bin) and optional Tech2Win channel slice here, then\r\n"
    "     write READY.TXT.\r\n"
    "  3. The GunkDiag ESP32-P4 parses the collected files ON-DEVICE in\r\n"
    "     C++, generates your hardware-salted SCV1 record, and saves it\r\n"
    "     directly into internal sec_nvs flash.\r\n\r\n"
    "OPTION B - MANUAL DRAG & DROP:\r\n"
    "  1. Drag dllsecurity.dll, sec_tables.bin, sec_vault.bin, or .ssa\r\n"
    "     onto this GUNK_SETUP USB drive.\r\n"
    "  2. Tap [ GENERATE NVS FROM COLLECTED FILES ] on the GunkDiag\r\n"
    "     touchscreen.\r\n";

static const char kCollectBat[] = R"BAT(@echo off
setlocal EnableExtensions EnableDelayedExpansion
title GunkDiag - Offline Security File Collector
echo ================================================================
echo   GunkDiag(TM) - Transparent TIS / SPS USB File Collector
echo   (Copies local files to GUNK_SETUP for On-Device ESP32 Build)
echo ================================================================
echo.

set "GD_USB=%~dp0"
set "GD_TMP=%TEMP%\gunk_collect_%RANDOM%"
set "FOUND_SEC=0"

mkdir "%GD_TMP%" 2>nul

REM 1. Check standard GlobalTIS / TIS2000 / SPS JAR archives via System32\tar.exe
for %%J in (
  "C:\Program Files (x86)\GlobalTIS\tomcat\webapps\tis2web\sas\client\sas-nativelibs.jar"
  "C:\Program Files (x86)\GlobalTIS\tomcat\webapps\tis2web\sps\download\sps-nativelibs.jar"
  "C:\Program Files (x86)\GlobalTIS\tomcat\webapps\tis2web\swdl\download\swdl-nativelibs.jar"
  "C:\Program Files\GlobalTIS\tomcat\webapps\tis2web\sas\client\sas-nativelibs.jar"
  "C:\GlobalTIS\tomcat\webapps\tis2web\sas\client\sas-nativelibs.jar"
) do (
  if "!FOUND_SEC!"=="0" if exist "%%~J" (
    echo Inspecting archive: %%~J
    mkdir "%GD_TMP%\jar" 2>nul
    if exist "%SystemRoot%\System32\tar.exe" (
      "%SystemRoot%\System32\tar.exe" -xf "%%~J" -C "%GD_TMP%\jar" 2>nul
    ) else (
      copy /y "%%~J" "%GD_TMP%\pkg.zip" >nul
      powershell.exe -NoProfile -Command "Expand-Archive -LiteralPath '%GD_TMP%\pkg.zip' -DestinationPath '%GD_TMP%\jar' -Force" 2>nul
    )
    for /r "%GD_TMP%\jar" %%D in (*security*.dll dllsecurity.dll sec_tables.bin) do (
      if exist "%%~fD" (
        copy /y "%%~fD" "%GD_USB%dllsecurity.dll" >nul
        echo   [OK] Copied %%~nxD to GUNK_SETUP\dllsecurity.dll
        set "FOUND_SEC=1"
      )
    )
  )
)

REM 2. Check loose dllsecurity.dll / sec_tables.bin / sec_vault.bin in TIS / SPS folders
if "!FOUND_SEC!"=="0" (
  for %%R in (
    "C:\TIS2000"
    "C:\GlobalTIS"
    "C:\Program Files (x86)\GlobalTIS"
    "C:\Program Files (x86)\COSIDS"
    "%USERPROFILE%\spsCache"
  ) do (
    if "!FOUND_SEC!"=="0" if exist "%%~R" (
      for /r "%%~R" %%F in (dllsecurity.dll sec_tables.bin sec_vault.bin) do (
        if "!FOUND_SEC!"=="0" if exist "%%~fF" (
          copy /y "%%~fF" "%GD_USB%%%~nxF" >nul
          echo   [OK] Copied %%~fF to GUNK_SETUP
          set "FOUND_SEC=1"
        )
      )
    )
  )
)

REM 3. Prompt user for custom folder or file path if not in default paths
if "!FOUND_SEC!"=="0" (
  echo Standard TIS/SPS directory not found automatically.
  set /p "USER_SRC=Enter folder or path to dllsecurity.dll / sec_tables.bin: "
  if defined USER_SRC (
    set "USER_SRC=!USER_SRC:"=!"
    if exist "!USER_SRC!\*" (
      for /r "!USER_SRC!" %%F in (*.jar *security*.dll sec_tables.bin sec_vault.bin *.ssa) do (
        if "!FOUND_SEC!"=="0" (
          if /i "%%~xF"==".jar" (
            mkdir "%GD_TMP%\ujar" 2>nul
            "%SystemRoot%\System32\tar.exe" -xf "%%~fF" -C "%GD_TMP%\ujar" 2>nul
            for /r "%GD_TMP%\ujar" %%D in (*security*.dll) do (
              copy /y "%%~fD" "%GD_USB%dllsecurity.dll" >nul
              echo   [OK] Copied %%~nxD from %%~nxF
              set "FOUND_SEC=1"
            )
          ) else (
            copy /y "%%~fF" "%GD_USB%%%~nxF" >nul
            echo   [OK] Copied %%~nxF to GUNK_SETUP
            set "FOUND_SEC=1"
          )
        )
      )
    ) else if exist "!USER_SRC!" (
      copy /y "!USER_SRC!" "%GD_USB%" >nul
      echo   [OK] Copied !USER_SRC! to GUNK_SETUP
      set "FOUND_SEC=1"
    )
  )
)

REM 4. Optional Tech2Win card channel map + SSA slice (10.8 KB slice -> T2SLICE.BIN)
for %%C in (
  "C:\Tech2Win"
  "C:\Program Files (x86)\Tech2Win"
  "%USERPROFILE%\Desktop"
  "%USERPROFILE%\Documents"
) do (
  if not exist "%GD_USB%T2SLICE.BIN" if exist "%%~C" (
    powershell.exe -NoProfile -Command "$b = Get-ChildItem -LiteralPath '%%~C' -Filter '*.bin' -File -Recurse -Depth 2 -ErrorAction SilentlyContinue | Where-Object { $_.Length -ge 16777216 -and $_.Length -le 35000000 } | Select-Object -First 1; if ($b) { $fs = [IO.File]::OpenRead($b.FullName); $out = New-Object byte[] 10820; [BitConverter]::GetBytes([uint32]0x4C533254).CopyTo($out, 0); $fs.Seek(0x50AD66, 0) > $null; [void]$fs.Read($out, 4, 66); $fs.Seek(0x5D28FE, 0) > $null; [void]$fs.Read($out, 70, 10036); $fs.Seek(0xFE0000, 0) > $null; [void]$fs.Read($out, 10106, 714); $fs.Close(); [IO.File]::WriteAllBytes('%GD_USB%T2SLICE.BIN', $out); Write-Host ('  [OK] Collected 10.8 KB channel slice from ' + $b.Name) }" 2>nul
  )
)

rmdir /s /q "%GD_TMP%" 2>nul

if "!FOUND_SEC!"=="0" if not exist "%GD_USB%T2SLICE.BIN" (
  echo.
  echo [WARN] No security files found yet. You can manually drag
  echo        dllsecurity.dll, sec_tables.bin, or sec_vault.bin onto
  echo        GUNK_SETUP and tap GENERATE NVS on the device screen.
  pause
  exit /b 1
)

echo READY> "%GD_USB%READY.TXT"
echo.
echo ================================================================
echo   FILES COLLECTED! Watch your GunkDiag screen:
echo   The ESP32-P4 is generating and saving sec_nvs on-device now.
echo ================================================================
timeout /t 4 >nul
exit /b 0
)BAT";

void putLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
}

void putLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

uint16_t getLe16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U));
}

uint32_t getLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8U) |
           (static_cast<uint32_t>(p[2]) << 16U) |
           (static_cast<uint32_t>(p[3]) << 24U);
}

void setFat16Entry(uint16_t cluster, uint16_t val) {
    const size_t off = static_cast<size_t>(cluster) * 2U;
    uint8_t* fat1 = s_ramDisk + (kRamRsvdSecs * kRamSecSize);
    uint8_t* fat2 = fat1 + (s_ramFatSecs * kRamSecSize);
    putLe16(fat1 + off, val);
    putLe16(fat2 + off, val);
}

uint16_t getFat16Entry(uint16_t cluster) {
    const size_t off = static_cast<size_t>(cluster) * 2U;
    if ((off + 2U) > (s_ramFatSecs * kRamSecSize)) return 0xFFFFU;
    const uint8_t* fat1 = s_ramDisk + (kRamRsvdSecs * kRamSecSize);
    return getLe16(fat1 + off);
}

uint8_t vfatChecksum11(const char name11[11]) {
    uint8_t sum = 0U;
    for (int i = 0; i < 11; ++i) {
        sum = static_cast<uint8_t>(((sum & 1U) ? 0x80U : 0x00U) + (sum >> 1U) + static_cast<uint8_t>(name11[i]));
    }
    return sum;
}

void writeDirEntry83(uint8_t* ent, const char name11[11], uint8_t attr, uint16_t firstCluster, uint32_t sizeBytes) {
    memset(ent, 0, 32U);
    memcpy(ent, name11, 11U);
    ent[11] = attr;
    putLe16(ent + 22, 0x6000U);
    putLe16(ent + 24, 0x5998U);
    putLe16(ent + 26, firstCluster);
    putLe32(ent + 28, sizeBytes);
}

void writeLfnAnd83Entry(uint8_t*& cursor, const char* longName, const char short11[11],
                        uint8_t attr, uint16_t firstCluster, uint32_t sizeBytes) {
    if (longName && longName[0]) {
        const size_t nChars = strlen(longName);
        const size_t nEnts  = (nChars + 12U) / 13U;
        const uint8_t csum  = vfatChecksum11(short11);
        static constexpr uint8_t kLfnBytePos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

        for (int e = static_cast<int>(nEnts) - 1; e >= 0; --e) {
            memset(cursor, 0, 32U);
            cursor[0]  = static_cast<uint8_t>((e + 1) | ((e == static_cast<int>(nEnts) - 1) ? 0x40 : 0x00));
            cursor[11] = 0x0FU;
            cursor[13] = csum;
            for (size_t k = 0U; k < 13U; ++k) {
                const size_t chIdx = static_cast<size_t>(e) * 13U + k;
                const uint16_t u16 = (chIdx < nChars)  ? static_cast<uint8_t>(longName[chIdx])
                                   : (chIdx == nChars) ? 0x0000U
                                                       : 0xFFFFU;
                putLe16(cursor + kLfnBytePos[k], u16);
            }
            cursor += 32U;
        }
    }
    writeDirEntry83(cursor, short11, attr, firstCluster, sizeBytes);
    cursor += 32U;
}

uint16_t allocAndWriteRamFile(uint16_t& nextCluster, const uint8_t* data, uint32_t len) {
    const uint32_t clustersNeeded = (len == 0U) ? 1U : ((len + kRamSecSize - 1U) / kRamSecSize);
    const uint16_t startClus = nextCluster;
    for (uint32_t i = 0U; i < clustersNeeded; ++i) {
        const uint16_t c = static_cast<uint16_t>(startClus + i);
        const uint16_t link = (i + 1U < clustersNeeded) ? static_cast<uint16_t>(c + 1U) : 0xFFFFU;
        setFat16Entry(c, link);

        uint8_t* dst = s_ramDisk + ((s_ramDataLba0 + (c - 2U)) * kRamSecSize);
        memset(dst, 0, kRamSecSize);
        if (data && (i * kRamSecSize) < len) {
            const uint32_t rem = len - (i * kRamSecSize);
            const uint32_t cpy = (rem < kRamSecSize) ? rem : kRamSecSize;
            memcpy(dst, data + (i * kRamSecSize), cpy);
        }
    }
    nextCluster = static_cast<uint16_t>(startClus + clustersNeeded);
    return startClus;
}

char* buildCrlfBatchText(uint32_t& outLen) {
    const size_t tplLen = strlen(kCollectBat);
    char* out = static_cast<char*>(heap_caps_malloc(tplLen * 2U + 32U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!out) out = static_cast<char*>(heap_caps_malloc(tplLen * 2U + 32U, MALLOC_CAP_8BIT));
    if (!out) return nullptr;

    size_t w = 0U;
    for (size_t i = 0U; i < tplLen; ++i) {
        const char ch = kCollectBat[i];
        if (ch == '\r') continue;
        if (ch == '\n') {
            out[w++] = '\r';
            out[w++] = '\n';
        } else {
            out[w++] = ch;
        }
    }
    out[w] = '\0';
    outLen = static_cast<uint32_t>(w);
    return out;
}

bool formatPsramSetupDisk(uint32_t hwSalt) {
    if (s_ramDisk) {
        heap_caps_free(s_ramDisk);
        s_ramDisk = nullptr;
    }

    // Primary: 8 MB FAT16 in ESP32-P4 OPI PSRAM (fallback 2 MB FAT16 if smaller heap)
    s_ramTotalSecs = kRam8MbTotalSecs;
    s_ramFatSecs   = kRam8MbFatSecs;
    s_ramDiskBytes = static_cast<size_t>(s_ramTotalSecs) * kRamSecSize;
    s_ramDisk      = static_cast<uint8_t*>(heap_caps_calloc(1U, s_ramDiskBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_ramDisk) {
        s_ramTotalSecs = kRam2MbTotalSecs;
        s_ramFatSecs   = kRam2MbFatSecs;
        s_ramDiskBytes = static_cast<size_t>(s_ramTotalSecs) * kRamSecSize;
        s_ramDisk      = static_cast<uint8_t*>(heap_caps_calloc(1U, s_ramDiskBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!s_ramDisk) return false;

    s_ramDataLba0 = kRamRsvdSecs + (kRamNumFats * s_ramFatSecs) + kRamRootSecs;

    uint8_t* bs = s_ramDisk;
    bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90;
    memcpy(bs + 3, "MSDOS5.0", 8U);
    putLe16(bs + 11, static_cast<uint16_t>(kRamSecSize));
    bs[13] = 1U; // 1 sector per cluster
    putLe16(bs + 14, static_cast<uint16_t>(kRamRsvdSecs));
    bs[16] = static_cast<uint8_t>(kRamNumFats);
    putLe16(bs + 17, static_cast<uint16_t>(kRamRootEnts));
    putLe16(bs + 19, static_cast<uint16_t>(s_ramTotalSecs));
    bs[21] = 0xF8U;
    putLe16(bs + 22, static_cast<uint16_t>(s_ramFatSecs));
    putLe16(bs + 24, 63U);
    putLe16(bs + 26, 255U);
    bs[36] = 0x80U;
    bs[38] = 0x29U;
    putLe32(bs + 39, hwSalt);
    memcpy(bs + 43, "GUNK_SETUP ", 11U);
    memcpy(bs + 54, "FAT16   ", 8U);
    bs[510] = 0x55U; bs[511] = 0xAAU;

    setFat16Entry(0U, 0xFFF8U);
    setFat16Entry(1U, 0xFFFFU);

    uint8_t* rootCursor  = s_ramDisk + ((kRamRsvdSecs + kRamNumFats * s_ramFatSecs) * kRamSecSize);
    uint16_t nextCluster = 2U;

    writeDirEntry83(rootCursor, "GUNK_SETUP ", 0x08U, 0U, 0U);
    rootCursor += 32U;

    uint32_t batLen = 0U;
    char* batText = buildCrlfBatchText(batLen);
    if (!batText) return false;
    const uint16_t batClus = allocAndWriteRamFile(nextCluster, reinterpret_cast<const uint8_t*>(batText), batLen);
    heap_caps_free(batText);
    writeLfnAnd83Entry(rootCursor, "COLLECT_FILES.BAT", "COLLECT1BAT", 0x20U, batClus, batLen);

    const uint32_t rdmLen  = static_cast<uint32_t>(strlen(kReadmeTxt));
    const uint16_t rdmClus = allocAndWriteRamFile(nextCluster, reinterpret_cast<const uint8_t*>(kReadmeTxt), rdmLen);
    writeDirEntry83(rootCursor, "README  TXT", 0x20U, rdmClus, rdmLen);

    return true;
}

#if GD_SEC_USB_MSC_OK
int32_t ramMscOnRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize) {
    if (!buffer || !s_ramDisk || !s_ramMounted.load(std::memory_order_acquire)) return -1;
    const uint64_t byteOff = static_cast<uint64_t>(lba) * kRamSecSize + offset;
    if (byteOff + bufsize > s_ramDiskBytes) return -1;
    if (xSemaphoreTake(s_ramMutex, portMAX_DELAY) != pdTRUE) return -1;
    memcpy(buffer, s_ramDisk + byteOff, bufsize);
    xSemaphoreGive(s_ramMutex);
    return static_cast<int32_t>(bufsize);
}

int32_t ramMscOnWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize) {
    if (!buffer || !s_ramDisk || !s_ramMounted.load(std::memory_order_acquire)) return -1;
    const uint64_t byteOff = static_cast<uint64_t>(lba) * kRamSecSize + offset;
    if (byteOff + bufsize > s_ramDiskBytes) return -1;
    if (xSemaphoreTake(s_ramMutex, portMAX_DELAY) != pdTRUE) return -1;
    memcpy(s_ramDisk + byteOff, buffer, bufsize);
    s_ramWriteCnt.fetch_add(1U, std::memory_order_relaxed);
    s_ramLastWrMs.store(millis(), std::memory_order_relaxed);
    xSemaphoreGive(s_ramMutex);
    return static_cast<int32_t>(bufsize);
}

bool ramMscOnStartStop(uint8_t, bool, bool) {
    return true;
}
#endif

// =============================================================================
// On-Device C++ FAT16 Directory & Cluster-Chain Parser
// =============================================================================
struct CollectedNvsParts {
    bool               directVaultImported = false;
    bool               haveExtTables       = false;
    bool               haveSsa             = false;
    bool               have68k             = false;
    uint16_t           channelCount        = 0U;
    uint8_t            extTables[SEC_EXT_TABLES_BYTES];
    uint8_t            ssaBlock[SsaRecordFmt::SSA_LEN];
    uint8_t            solver68k[SEC_TECH2_68K_LEN];
    SecVaultChannelRec channels[SEC_TECH2_CH_COUNT];
    uint8_t            userFilesSeen       = 0U;
    bool               readyMarkerSeen     = false;
    char               note[72]            = "";
};

bool isIgnoredSetup83(const char n11[11]) {
    return (memcmp(n11, "COLLECT1BAT", 11U) == 0) ||
           (memcmp(n11, "README  TXT", 11U) == 0);
}

uint8_t* readFat16ClusterChain(uint16_t firstClus, uint32_t fileSize) {
    if (firstClus < 2U || fileSize == 0U || fileSize > s_ramDiskBytes) return nullptr;
    const uint32_t maxClus = static_cast<uint32_t>(s_ramTotalSecs - s_ramDataLba0 + 2U);
    if (firstClus >= maxClus) return nullptr;

    uint8_t* out = static_cast<uint8_t*>(heap_caps_malloc(fileSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!out) out = static_cast<uint8_t*>(heap_caps_malloc(fileSize, MALLOC_CAP_8BIT));
    if (!out) return nullptr;

    uint32_t copied = 0U;
    uint16_t clus   = firstClus;
    uint32_t guard  = 0U;
    while (copied < fileSize && clus >= 2U && clus < maxClus && guard < s_ramTotalSecs) {
        const size_t diskOff = static_cast<size_t>(s_ramDataLba0 + (clus - 2U)) * kRamSecSize;
        if (diskOff + kRamSecSize > s_ramDiskBytes) break;
        const uint32_t chunk = ((fileSize - copied) < kRamSecSize) ? (fileSize - copied) : kRamSecSize;
        memcpy(out + copied, s_ramDisk + diskOff, chunk);
        copied += chunk;
        const uint16_t next = getFat16Entry(clus);
        if (next >= 0xFFF8U || next < 2U) break;
        clus = next;
        guard++;
    }
    if (copied < fileSize) {
        heap_caps_free(out);
        return nullptr;
    }
    return out;
}

void inspectCollectedFileBuffer(const char short11[11], const uint8_t* buf, uint32_t len, CollectedNvsParts& acc) {
    if (!buf || len == 0U) return;
    acc.userFilesSeen++;

    // 1. Pre-built SCV1 sec_vault.bin (from any device or backup -> re-salts for this ESP32-P4)
    if (len >= sizeof(SecVaultHeader) && len <= kMaxVaultLen) {
        uint32_t mg = 0U;
        memcpy(&mg, buf, sizeof(mg));
        if (mg == SEC_VAULT_MAGIC) {
            if (secVaultImportBufferToNvs(buf, len, acc.note, sizeof(acc.note))) {
                acc.directVaultImported = true;
                return;
            }
        }
    }

    // 2. Tech2Win 10,820-byte slice ('T2SL' + 66B 68k + 193*52B channels + 714B SSA)
    if (len == kT2SliceBytes && getLe32(buf) == kT2SliceMagic) {
        const uint8_t* p68k = buf + 4U;
        const uint8_t* pCh  = p68k + SEC_TECH2_68K_LEN;
        const uint8_t* pSsa = pCh + (SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE);

        memcpy(acc.solver68k, p68k, SEC_TECH2_68K_LEN);
        acc.have68k = true;

        for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
            const uint8_t* rawCh = pCh + (i * SEC_TECH2_CH_STRIDE);
            acc.channels[i].reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
            acc.channels[i].respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
            acc.channels[i].reqLevel  = rawCh[0x1D];
            acc.channels[i].keyLevel  = rawCh[0x1E];
            acc.channels[i].secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
        }
        acc.channelCount = static_cast<uint16_t>(SEC_TECH2_CH_COUNT);

        if (secVaultIsSsaAuthorized(pSsa)) {
            memcpy(acc.ssaBlock, pSsa, SsaRecordFmt::SSA_LEN);
            acc.haveSsa = true;
        }
        return;
    }

    // 3. Standalone 714-byte .ssa authorization record
    if (len == SsaRecordFmt::SSA_LEN) {
        if (secVaultIsSsaAuthorized(buf) || buf[0] == 0xB1U) {
            memcpy(acc.ssaBlock, buf, SsaRecordFmt::SSA_LEN);
            acc.haveSsa = true;
            return;
        }
    }

    // 4. Raw 193 x 52 (10,036 B) or 193 x 8 (1,544 B) 68K channel map file
    if (len == (SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE)) {
        for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
            const uint8_t* rawCh = buf + (i * SEC_TECH2_CH_STRIDE);
            acc.channels[i].reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
            acc.channels[i].respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
            acc.channels[i].reqLevel  = rawCh[0x1D];
            acc.channels[i].keyLevel  = rawCh[0x1E];
            acc.channels[i].secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
        }
        acc.channelCount = static_cast<uint16_t>(SEC_TECH2_CH_COUNT);
        return;
    }

    // 5. Structural 11-opcode search for 3 x 256 x 13 (9,984 B) step tables inside dllsecurity.dll / sec_tables.bin
    if (!acc.haveExtTables && len >= SEC_EXT_TABLES_BYTES) {
        size_t tblOff = 0U;
        if (secFindContiguousStepTables9984(buf, len, tblOff)) {
            memcpy(acc.extTables, buf + tblOff, SEC_EXT_TABLES_BYTES);
            acc.haveExtTables = true;
        }
    }

    // 6. If user dropped a partial Tech 2 ROM slice (>= 0x005E0000), extract 68k + 193 channels too
    if (len >= (SEC_TECH2_CH_OFFSET + SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE)) {
        memcpy(acc.solver68k, buf + SEC_TECH2_68K_OFFSET, SEC_TECH2_68K_LEN);
        acc.have68k = true;
        for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
            const uint8_t* rawCh = buf + SEC_TECH2_CH_OFFSET + (i * SEC_TECH2_CH_STRIDE);
            acc.channels[i].reqId     = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x12]) << 8U) | rawCh[0x13]);
            acc.channels[i].respId    = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x1A]) << 8U) | rawCh[0x1B]);
            acc.channels[i].reqLevel  = rawCh[0x1D];
            acc.channels[i].keyLevel  = rawCh[0x1E];
            acc.channels[i].secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(rawCh[0x24]) << 8U) | rawCh[0x25]);
        }
        acc.channelCount = static_cast<uint16_t>(SEC_TECH2_CH_COUNT);
    }
    (void)short11;
}

void walkFat16DirEntries(const uint8_t* entries, size_t maxEntries, uint8_t depth, CollectedNvsParts& acc) {
    if (!entries || depth > 3U) return;
    for (size_t i = 0U; i < maxEntries && !acc.directVaultImported; ++i) {
        const uint8_t* ent = entries + (i * 32U);
        const uint8_t first = ent[0];
        if (first == 0x00U) break;         // End of directory
        if (first == 0xE5U) continue;      // Deleted entry
        const uint8_t attr = ent[11];
        if (attr == 0x0FU) continue;       // VFAT LFN entry
        if ((attr & 0x08U) != 0U) continue;// Volume label

        char short11[11];
        memcpy(short11, ent, 11U);
        if (short11[0] == '.') continue;   // '.' or '..'

        const uint16_t firstClus = getLe16(ent + 26);
        const uint32_t fileSize  = getLe32(ent + 28);

        if ((attr & 0x10U) != 0U) {
            // Subdirectory: walk its cluster chain
            const uint32_t maxClus = static_cast<uint32_t>(s_ramTotalSecs - s_ramDataLba0 + 2U);
            uint16_t clus  = firstClus;
            uint32_t guard = 0U;
            while (clus >= 2U && clus < maxClus && guard < 128U) {
                const size_t diskOff = static_cast<size_t>(s_ramDataLba0 + (clus - 2U)) * kRamSecSize;
                if (diskOff + kRamSecSize <= s_ramDiskBytes) {
                    walkFat16DirEntries(s_ramDisk + diskOff, kRamSecSize / 32U, static_cast<uint8_t>(depth + 1U), acc);
                }
                const uint16_t next = getFat16Entry(clus);
                if (next >= 0xFFF8U || next < 2U) break;
                clus = next;
                guard++;
            }
            continue;
        }

        if (memcmp(short11, "READY   TXT", 11U) == 0) {
            acc.readyMarkerSeen = true;
            continue;
        }
        if (isIgnoredSetup83(short11)) continue;
        if (fileSize == 0U || firstClus < 2U) continue;

        uint8_t* fileBuf = readFat16ClusterChain(firstClus, fileSize);
        if (fileBuf) {
            inspectCollectedFileBuffer(short11, fileBuf, fileSize, acc);
            heap_caps_free(fileBuf);
        }
    }
}

bool hasReadyMarkerOnDisk() {
    if (!s_ramDisk || !s_ramMutex) return false;
    if (xSemaphoreTake(s_ramMutex, pdMS_TO_TICKS(30)) != pdTRUE) return false;
    bool found = false;
    const uint8_t* rootDir = s_ramDisk + ((kRamRsvdSecs + kRamNumFats * s_ramFatSecs) * kRamSecSize);
    for (uint32_t i = 0U; i < kRamRootEnts; ++i) {
        const uint8_t* ent = rootDir + (i * 32U);
        if (ent[0] == 0x00U) break;
        if (ent[0] == 0xE5U || ent[11] == 0x0FU || (ent[11] & 0x18U) != 0U) continue;
        if (memcmp(ent, "READY   TXT", 11U) == 0) {
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_ramMutex);
    return found;
}

bool buildNvsFromRamDiskOnDevice(bool manualTap, char* msgOut, size_t msgCap) {
    if (!s_ramDisk || !s_ramMutex) return false;
    if (xSemaphoreTake(s_ramMutex, pdMS_TO_TICKS(150)) != pdTRUE) return false;

    CollectedNvsParts* parts = static_cast<CollectedNvsParts*>(
        heap_caps_calloc(1U, sizeof(CollectedNvsParts), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!parts) parts = static_cast<CollectedNvsParts*>(heap_caps_calloc(1U, sizeof(CollectedNvsParts), MALLOC_CAP_8BIT));
    if (!parts) {
        xSemaphoreGive(s_ramMutex);
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "PSRAM PARSER OOM");
        return false;
    }

    const uint8_t* rootDir = s_ramDisk + ((kRamRsvdSecs + kRamNumFats * s_ramFatSecs) * kRamSecSize);
    walkFat16DirEntries(rootDir, kRamRootEnts, 0U, *parts);
    xSemaphoreGive(s_ramMutex);

    if (!manualTap && !parts->readyMarkerSeen && !parts->directVaultImported) {
        heap_caps_free(parts);
        return false;
    }

    bool ok = false;
    if (parts->directVaultImported) {
        ok = true;
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "%s", parts->note);
    } else if (parts->haveExtTables || parts->haveSsa) {
        ok = secVaultAssembleAndSaveToNvs(
            parts->haveExtTables ? parts->extTables : nullptr,
            parts->haveSsa       ? parts->ssaBlock  : nullptr,
            parts->have68k       ? parts->solver68k : nullptr,
            (parts->channelCount > 0U) ? parts->channels : nullptr,
            parts->channelCount,
            msgOut, msgCap);
    } else {
        if (msgOut && msgCap) {
            if (parts->userFilesSeen == 0U) {
                snprintf(msgOut, msgCap, "No collected files yet - run COLLECT_FILES.BAT or drag files");
            } else {
                snprintf(msgOut, msgCap, "No 3x256 step tables or authorized SSA found in %u file(s)",
                         static_cast<unsigned>(parts->userFilesSeen));
            }
        }
    }

    heap_caps_free(parts);
    return ok;
}

bool pollTapRelease(int16_t& outX, int16_t& outY) {
    static bool down = false;
    static int16_t lx = 0, ly = 0;
    int16_t x = 0, y = 0;
    if (boardHalReadTouch(x, y)) {
        down = true; lx = x; ly = y;
        return false;
    }
    if (down) {
        down = false; outX = lx; outY = ly;
        return true;
    }
    return false;
}

} // namespace

void secUsbProvisionStandaloneRun() {
    sa::initHardware(true);
    LGFX_Sprite canvas(&sa::tft());
    canvas.setPsram(true);
    canvas.setColorDepth(16);
    canvas.createSprite(480, 320);

    UiThemeConfig tcfg = makeStockSaabTheme();
    loadThemeNvs(tcfg);
    UiThemePalette pal{};
    computeThemePalette(tcfg, pal);

    const uint32_t hwSalt = secVaultDeviceSalt();
    if (!s_ramMutex) s_ramMutex = xSemaphoreCreateMutex();
    const bool diskOk = formatPsramSetupDisk(hwSalt);
    const unsigned diskMb = static_cast<unsigned>((s_ramDiskBytes + 524288U) / (1024U * 1024U));

    bool usbStarted = false;
#if GD_SEC_USB_MSC_OK
    static USBMSC msc;
    s_ramWriteCnt.store(0U);
    s_ramLastWrMs.store(0U);
    s_checkedWrCnt = 0U;

    if (diskOk) {
        msc.vendorID("GunkDiag");
        msc.productID("GUNK_SETUP");
        msc.productRevision("1.0");
        msc.onRead(ramMscOnRead);
        msc.onWrite(ramMscOnWrite);
        msc.onStartStop(ramMscOnStartStop);
        msc.isWritable(true);
        msc.mediaPresent(true);
        if (msc.begin(s_ramTotalSecs, kRamSecSize)) {
            s_ramMounted.store(true, std::memory_order_release);
#if defined(ARDUINO_USB_MODE) && (ARDUINO_USB_MODE != 0) && GD_USB_GUARDS_GLOBAL
            static ESPUSB s_usbDev;
            s_usbDev.manufacturerName("GunkDiag");
            s_usbDev.productName("GUNK_SETUP Collector");
            s_usbDev.begin();
#else
            USB.manufacturerName("GunkDiag");
            USB.productName("GUNK_SETUP Collector");
            USB.begin();
#endif
            usbStarted = true;
        }
    }
#endif

    const uint8_t rawBrt    = icmHandoffTargetPwm(210U);
    const uint8_t targetBrt = (rawBrt > 75U) ? rawBrt : 75U;
    bool     revealed       = false;
    bool     importDone     = false;
    uint32_t doneSinceMs    = 0U;
    uint32_t lastDrawMs     = 0U;
    char     statusNote[76] = "Run COLLECT_FILES.BAT on PC or drag files & tap Generate.";

    for (;;) {
        const uint32_t now = millis();

        if (!importDone) {
            const uint32_t wrCnt  = s_ramWriteCnt.load(std::memory_order_relaxed);
            const uint32_t lastWr = s_ramLastWrMs.load(std::memory_order_relaxed);
            if (wrCnt != s_checkedWrCnt && (now - lastWr) >= 450UL) {
                s_checkedWrCnt = wrCnt;
                if (hasReadyMarkerOnDisk() || wrCnt > 4U) {
                    if (buildNvsFromRamDiskOnDevice(false, statusNote, sizeof(statusNote))) {
                        importDone  = true;
                        doneSinceMs = now;
                    }
                }
            }
        } else if ((now - doneSinceMs) >= 2500UL) {
#if GD_SEC_USB_MSC_OK
            s_ramMounted.store(false, std::memory_order_release);
            if (usbStarted) { msc.mediaPresent(false); msc.end(); }
#endif
            delay(80);
            sa::exitToIcm67();
        }

        int16_t tx = 0, ty = 0;
        if (pollTapRelease(tx, ty)) {
            if (importDone) {
#if GD_SEC_USB_MSC_OK
                s_ramMounted.store(false, std::memory_order_release);
                if (usbStarted) { msc.mediaPresent(false); msc.end(); }
#endif
                delay(80);
                sa::exitToIcm67();
            } else if (ty >= 216 && ty <= 260 && tx >= 12 && tx <= 468) {
                // [ GENERATE NVS FROM COLLECTED FILES ]
                snprintf(statusNote, sizeof(statusNote), "Scanning GUNK_SETUP FAT16 & building SCV1 in PSRAM...");
                if (buildNvsFromRamDiskOnDevice(true, statusNote, sizeof(statusNote))) {
                    importDone  = true;
                    doneSinceMs = millis();
                }
                lastDrawMs = 0U;
            } else if (ty >= 268 && ty <= 312 && tx >= 100 && tx <= 380) {
                // [ CANCEL & EXIT ]
#if GD_SEC_USB_MSC_OK
                s_ramMounted.store(false, std::memory_order_release);
                if (usbStarted) { msc.mediaPresent(false); msc.end(); }
#endif
                delay(80);
                sa::exitToIcm67();
            }
        }

        if ((now - lastDrawMs) >= 100UL) {
            lastDrawMs = now;
            canvas.fillSprite(pal.bg);

            canvas.fillRect(0, 0, 480, 34, pal.panel);
            canvas.drawFastHLine(0, 33, 480, pal.dim);
            canvas.setFont(&fonts::DejaVu18);
            canvas.setTextDatum(lgfx::textdatum_t::middle_left);
            canvas.setTextColor(pal.primary);
            canvas.drawString("OFFLINE NVS SETUP > USB COLLECTOR", 12, 17);

            if (importDone) {
                canvas.fillRoundRect(12, 48, 456, 214, 10, 0x0A2616UL);
                canvas.drawRoundRect(12, 48, 456, 214, 10, 0x30FF60UL);
                canvas.setTextDatum(lgfx::textdatum_t::middle_center);
                canvas.setFont(&fonts::DejaVu24);
                canvas.setTextColor(0x30FF60UL);
                canvas.drawString("NVS GENERATED & SAVED", 240, 96);

                canvas.setFont(&fonts::DejaVu18);
                canvas.setTextColor(0xFFFFFFUL);
                canvas.drawString("Hardware-Salted SCV1 Written to sec_nvs", 240, 138);

                canvas.setFont(&fonts::DejaVu12);
                canvas.setTextColor(pal.bright);
                canvas.drawString(statusNote, 240, 176);

                char saltInfo[64];
                snprintf(saltInfo, sizeof(saltInfo), "MAC Salt: 0x%08lX  |  Works Without MicroSD",
                         static_cast<unsigned long>(hwSalt));
                canvas.setTextColor(0x30FF60UL);
                canvas.drawString(saltInfo, 240, 206);

                canvas.setTextColor(pal.dim);
                canvas.drawString("Returning to Offline NVS Setup...", 240, 236);
            } else {
                canvas.fillRoundRect(12, 40, 456, 108, 8, pal.panel);
                canvas.drawRoundRect(12, 40, 456, 108, 8, pal.primary);

                canvas.setFont(&fonts::DejaVu18);
                canvas.setTextDatum(lgfx::textdatum_t::middle_left);
                canvas.setTextColor(usbStarted ? 0x30FF60UL : 0xFF4444UL);
                canvas.drawString(usbStarted ? "1. Connect USB-OTG Port to Windows PC" : "USB MSC Unavailable (Check USBMode)", 22, 60);

                canvas.setTextColor(pal.bright);
                canvas.drawString("2. Open USB Drive: GUNK_SETUP", 22, 92);
                canvas.setTextColor(0xFFB000UL);
                canvas.drawString("3. Run COLLECT_FILES.BAT (or Drag Files)", 22, 124);

                canvas.fillRoundRect(12, 154, 456, 54, 7, pal.panel);
                canvas.drawRoundRect(12, 154, 456, 54, 7, pal.dim);
                canvas.setFont(&fonts::DejaVu12);
                canvas.setTextColor(pal.bright);
                canvas.drawString(statusNote, 20, 171);

                char diskLine[80];
                snprintf(diskLine, sizeof(diskLine), "Device Salt: 0x%08lX  |  %u MB PSRAM FAT16  |  Writes: %lu",
                         static_cast<unsigned long>(hwSalt), diskMb,
                         static_cast<unsigned long>(s_ramWriteCnt.load(std::memory_order_relaxed)));
                canvas.setTextColor(pal.dim);
                canvas.drawString(diskLine, 20, 194);

                // [ GENERATE NVS FROM COLLECTED FILES ] button
                canvas.fillRoundRect(12, 216, 456, 44, 7, 0x0D2818UL);
                canvas.drawRoundRect(12, 216, 456, 44, 7, 0x30FF60UL);
                canvas.setFont(&fonts::DejaVu18);
                canvas.setTextDatum(lgfx::textdatum_t::middle_center);
                canvas.setTextColor(0x30FF60UL);
                canvas.drawString("GENERATE NVS FROM COLLECTED FILES", 240, 238);

                // [ CANCEL & EXIT ] button
                canvas.fillRoundRect(100, 268, 280, 42, 7, 0x261014UL);
                canvas.drawRoundRect(100, 268, 280, 42, 7, 0xD83A3EUL);
                canvas.setTextColor(0xFFFFFFUL);
                canvas.drawString("CANCEL & EXIT", 240, 289);
            }

            canvas.pushSprite(0, 0);
            if (!revealed) {
                revealed = true;
                boardHalSetBacklight255(targetBrt);
            }
        }
        delay(10);
    }
}
