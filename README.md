# GunkDiag™ — Gunk Diagnostics

**Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC. All Commercial Rights Reserved.**  
**License:** [`PolyForm Noncommercial License 1.0.0`](LICENSE.md) (`ota_0` Firmware) · [`GPL-2.0-or-later`](THIRD_PARTY_NOTICES.md) (`ota_1` Standalone `GunkArcade_GPL`) · [`CC BY-NC-SA 4.0`](LICENSE.md) (Hardware Documentation)

---

## Overview

**GunkDiag™ (`Gunk Diagnostics™`)** is a pixel-accurate `480×320` capacitive-touch Saab Matte (`ICM67`) diagnostic, live-telemetry, variant-coding, module-flashing, and retro-arcade handheld suite engineered for Saab (`9440` / `9600` / `9400`) and GMLAN platforms.

Unlike an in-dash ICM2 replacement, **GunkDiag™** operates strictly as a plug-in OBD-II diagnostic client (with zero SID-HPD stream and zero ICM2/head-unit CAN spoofing). Both supported display targets run **100% batteryless over 5 V USB-C** and pair directly over USB OTG Host with **[`GunkDong™`](https://github.com/jbsanderson92/GunkDong)** (`VID 0x303A`, `PID 0x1001`) using the `COBS_NATIVE` binary wire protocol (`gunkdong_cobs_proto.h`) for simultaneous `500 kbps` P-Bus (`TWAI0`) + `33.333 / 83.333 kbps` SW-CAN I-Bus (`TWAI1` with `12 V` High-Voltage Wake-Up), hardware-timed ISO-TP (`$36` blocks up to `4,095 B`), and OBD Pin 7 / Pin 8 ISO 14230 K-Line diagnostics.

---

## Supported Batteryless USB-Powered Handheld Targets

### 1. `Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5` (`ESP32-P4` RISC-V Dual-Core)
- **Display & Touch:** `3.5"` Sitronix `ST7796` `80 MHz` SPI2 DMA in un-mirrored `480×320` landscape (`0xB6 = {0x80, 0x22, 0x3B}`, `MADCTL = 0xE8` USB-C left / `0x28` 180° flip) + `FT6336` (`0x38`) 5-point capacitive touch (`SDA=GPIO7, SCL=GPIO8`).
- **Batteryless 5 V USB-C Power & OTG Setup:**
  - Leave the `3.7 V` Li-Ion battery connector unplugged for pure USB operation.
  - At boot, `GunkDiag` configures the onboard `AXP2101` PMIC (`0x34`) + `TCA9554` (`0x20`) for batteryless `5 V` USB power (`2000 mA` input limit, battery/TS halts disabled, `3.3 V` rails active immediately) and holds `GPIO54` (`ESP32-C6` wireless reset) `LOW`.
  - Power/flash through the **`UART-C`** port and plug **`GunkDong™`** into the **`USB-OTG`** High-Speed Type-C port.
- **MicroSD:** 4-bit SDIO 3.0 (`CLK=43, CMD=44, D0..D3=39,40,41,42`, internal `LDO_VO4` + `GPIO45` power gate).
- **FQBN:** `esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default`
- **Prebuilt 16 MB Merged Release (`0x0`, `ota_0` + `ota_1`):** `releases/gunkdiag_p4_ws35_public.merged.bin`
  ```bash
  esptool --chip esp32p4 --port COMx --baud 921600 write_flash 0x0 releases/gunkdiag_p4_ws35_public.merged.bin
  ```

### 2. `ES3C35P` (`ESP32-S3` `3.5"` QSPI Capacitive Touch Handheld)
- **Display & Touch:** `3.5"` `ST77922` `40 MHz` Quad-SPI (`SCK=12, D0..D3=11,13,14,9, CS=10, BL=41`) in `480×320` landscape + `ST7123` (`0x55`) 5-point I2C touch (`SDA=38, SCL=39, INT=47, RST=48`).
- **MicroSD:** 4-bit SDMMC (`CLK=5, CMD=4, D0..D3=6,7,2,3`).
- **FQBN:** `esp32:esp32:esp32s3:FlashSize=16M,PartitionScheme=custom,PSRAM=opi,CDCOnBoot=cdc,USBMode=default`
- **Prebuilt 16 MB Merged Release (`0x0`, `ota_0` + `ota_1`):** `releases/gunkdiag_s3_es3c35p_public.merged.bin`
  ```bash
  esptool --chip esp32s3 --port COMx --baud 921600 write_flash 0x0 releases/gunkdiag_s3_es3c35p_public.merged.bin
  ```

---

## Handheld Applications & ROM-Less Arcade Suite

The top `28 px` Saab Matte (`g_font24`) status strip displays live `GunkDong™` attestation (`DONGLE: OFFICIAL` / `DONGLE: DIY` / `CONNECT USB-C`), live vehicle `VBAT`, and real-time `P-BUS` / `I-BUS` link pills above the 7-card `ICM67` **Live Gauges** carousel (`Boost`, `RPM`, `Voltage`, `Coolant`, `Fuel`, `CEL`, `Trionic 8 Live`) and signature `52 px` `< / status capsule / >` bottom dock.

1. **Gunk Diagnostics:** 36-module `/saab_diag/` presence scan, `$1A` identification & live data PIDs, DTC reading/clearing, `$AE` actuator tests, and `$3B` variant coding.
2. **Quick DTC Sweep:** Clean-room GMLAN `$A9 81` + OBD-II Mode `$03` fault sweep across P-Bus and SW-CAN I-Bus with `RPM == 0` gated `$A4 / $04` fault clearing and automatic MicroSD CSV export.
3. **CIM Adjustment:** Module marriage/divorce & `$4A/$4B/$4C` presence masks, transponder key & remote learning, `12842079AA` `SCL Delete` ROM package builder, and in-vehicle `$23` NVM shadow backups.
4. **TCM Adjustments:** `AW55-50SN` (`SH7055` `64 KB` Module 03) shift, lockup, and torque-limiter editor with `330 Nm` safe guard, `[ DEFAULT ]` baseline reset, 4-stage clamps, and `$AE 08 33` shift adaptation reset (`RPM == 0` gated).
5. **Module Flasher:** Flashes SPS manifest folders and standalone `.gbf` containers from `/FLASHER/` using `GunkDong™` hardware-timed ISO-TP with `11.80 V` `VBAT` pre-flight guard.
6. **LED Enable:** Clean-room `UEC 0x24F` / `REC 0x249` LED bulb-check setup with `/LIGHTING_BACKUPS/<VIN>_stock_lighting.bin` backup & restore, `AHM 0x25E` / `REC 0x45/0x46` towbar safety guard, and 3-second `$AE` live lamp test monitoring `0x380`.
7. **Saab WIS, espTECH 32, CAN Logger & Security Vault:** On-device Saab Workshop Information System viewer (`/wis/`), portable C Musashi MC68000 `espTECH 32` host (`/tech2/`), Dual-CAN CSV logger + SLCAN USB passthrough, and PSRAM `/SECURITY/sec_vault.bin` loader with 128-vehicle `/SECURITY/BACKUPS/` manager.
8. **ROM-Less Game Emulators (`OpenLara`, `DOOM`, `CubeBoy`):** User supplies game data/WADs/ROMs on MicroSD (`/tomb/`, `/doom/`, `/roms/`). Includes PSRAM-backed Save & Backup Manager (`/GAMES/BACKUPS/`), `DOOM` & `OpenLara` touch overlays/cheats, and `CubeBoy`'s 8-slot `01VVAAAA` VBlank WRAM (`$C000-$DFFF`) Touch Hex Keypad `CHEATS` engine with NVS + `/GAMES/CHEATS/` persistence across dual-partition boot handoff. See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) for the `ota_0` (`PolyForm-Noncommercial-1.0.0`) / `ota_1` (`GPL-2.0-or-later` `GunkArcade_GPL`) dual-partition separation.

---

## MicroSD Card Folder Layout (`FAT32`)

Copy [`sdcard_template/`](sdcard_template/) to a `FAT32`-formatted MicroSD card (zero copyrighted ROMs, WADs, or OEM firmware binaries are included):

```text
/
├── saab_diag/                        # 36 clean-room Saab GMLAN module schemas
├── FLASHER/                          # User-supplied SPS package folders & .gbf files
├── TCM_TUNES/                        # AW55-50SN 64 KB .bin / .gbf calibrations & backups
├── LIGHTING_BACKUPS/                 # Auto-saved <VIN>_stock_lighting.bin UEC/REC backups
├── SECURITY/                         # User-generated sec_vault.bin & /SECURITY/BACKUPS/
├── wis/                              # User-supplied Saab WIS database archive
├── tech2/                            # User-supplied PCMCIA image (tech2.bin)
├── roms/                             # User-supplied .gb / .gbc ROMs for CubeBoy
├── saves/                            # CubeBoy .sav SRAM & .rtc MBC3 clock saves
├── doom/                             # User-supplied .wad files & /doom/saves/
├── tomb/                             # User-supplied Tomb Raider I data & /tomb/saves/
└── GAMES/
    ├── BACKUPS/                      # One-tap timestamped game save backups
    └── CHEATS/                       # Per-ROM 8-slot 01VVAAAA .cht files (synced with NVS)
```
