> [!CAUTION]
> **PRE-CAR VERIFICATION BUILD (v2.4.6) — LIVE IN-VEHICLE RE-TESTING STILL REQUIRED**  
> Offline Ghidra disassembly, hard bootloader-whitelist (`verifyNoBootloaderOverlap`), 3-stage Stock-First CRCs, and automated bench `--selftest` (`14/14` suites) have passed, **live in-car re-testing is still pending** before daily-driver reliance. Always connect a **`12.5–14.2 V` regulated battery maintainer**, use a **verified wired USB-C OTG cable** (Bluetooth flashing is hard-blocked), and save full **`93LC66A` / ECU backups** first. See [`CLEAN_ROOM_AND_SAFETY.md`](CLEAN_ROOM_AND_SAFETY.md).

# GunkDiag™ — 3.5" Touchscreen Saab Diagnostic, Zero-DTC Module Suite & Open-Source Arcade Handheld (v2.4.6)

[![Pre-Release: v2.4.6-pretest](https://img.shields.io/badge/Pre--Release-v2.4.6--pretest-F59E0B?style=for-the-badge)](https://github.com/jbsanderson92/GunkDiag/releases/tag/v2.4.6-pretest)
[![ESP32-C6 Dongle: GunkDong v2.4.6](https://img.shields.io/badge/ESP32--C6%20Dongle-GunkDong%20v2.4.6-0EA5A0?style=for-the-badge)](https://github.com/jbsanderson92/GunkDong)
[![Windows Studio: GunkDongleStudio v2.4.6](https://img.shields.io/badge/Windows%20Studio-GunkDongleStudio%20v2.4.6-14B866?style=for-the-badge)](https://github.com/jbsanderson92/GunkDongleStudio)
[![app0 License: PolyForm Noncommercial 1.0.0](https://img.shields.io/badge/app0-PolyForm%20Noncommercial%201.0.0-8B0000?style=for-the-badge)](LICENSE.md)
[![app1 Arcade: GPL-2.0 / BSD / MIT](https://img.shields.io/badge/app1%20Arcade-GPL--2.0%20%2F%20BSD%20%2F%20MIT-2E5A88?style=for-the-badge)](THIRD_PARTY_LICENSES.md)

**Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC. All Commercial Rights Reserved.**

**GunkDiag™ v2.4.6** is a batteryless 5 V USB-C `480×320` capacitive-touch diagnostic, live-gauge, Zero-DTC module customization, `SDM` Airbag Squib `Ω`, `AW55` `OEM+` TCM, and dual-partition open-source Arcade handheld engineered for `1998–2011` Saab vehicles on the **`Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5`** paired over USB-C OTG with **[`GunkDong™`](https://github.com/jbsanderson92/GunkDong)**.

---

## 1. Complete `GunkDiag™` v2.4.6 Feature Set (Open-Source DIY Edition)

1. **`1998–2011` Dual-CAN + Pin 7/8 K-Line 18-ECU Diagnostics & Live Gauges:**
   - Simultaneous `500 kbps` P-Bus + `33.333 / 83.333 kbps` SW-CAN I-Bus (`12 V` High-Voltage Wake-Up) + OBD Pin 7 / Saab Pin 8 ISO 14230 & KW82 K-Line 18-ECU fault reading, `RPM == 0` gated fault clearing, and 7-card real-time cockpit gauge carousel.
   - operates strictly as a clean OBD-II client with **zero autonomous head-unit / bus spoofing**.
2. **`SDM` (`0x250`) Airbag / SRS Live Squib Resistance (`Ω`) & Non-Crash SRS Light Clear:**
   - Wakes `33.3k` I-Bus (`12 V` HVWU), reads `SDM` `$1A` ID, 3-byte symptom DTCs (`$A9 81`), and live squib resistances (`~1.8–3.6 Ω` Nominal Emerald, `> 4.5 Ω` Open Plug / Clockspring Red, `< 1.3 Ω` Short Amber) across Frontal Stage 1/2, Seat Thorax, Roof Curtain, Belt Pretensioners, and Buckle/Presence.
   - Requires `RPM == 0` + Ignition `ON`; permanently blocks clearing if `B0051` (`Deployment Commanded`) is latched (zero crash-EEPROM wiping), while clearing non-crash latched SRS faults (`$14` + `$A9 81` re-verify).
3. **Anti-Brick Wired USB-C Lock, Hard Bootloader Whitelist & 3-Stage Stock-First CRCs:**
   - **Auto-Preempting `USB` vs `BLE` Transport:** Plugging `GunkDong` into the USB-C OTG port immediately preempts BLE and lights the top-bar **`USB`** badge. All `.gbf` flashes and `93LC66A` writes hard-require `isUsbConnected() == true` (BLE is strictly for Diagnostics, Gauges & `<1s` `$3B F7` option toggles).
   - **Hard Bootloader Whitelist (`verifyNoBootloaderOverlap`):** Permanently blocks Primary Bootloader ranges across `02_TCM` (`0x000000..0x00FFFF`), `03_CIM` (`0x0FC000..0x0FFFFF`), `05_REC`/`04_UEC` (`0x0000..0x28FF` & `0xF800..0xFFFF`), and `16_ACC` (`0xF000..0xFFFF` / `PPAGE 0x3F` & EEPROM `0x080A..0x0BE6`) before `$28`/`$34`.
   - **3-Stage Checksum Proof & Stock `93LC66A` Auto-Backup:** Proves CRC math on unmodified stock `.gbf` first (Stage A), independently re-verifies patched RAM + wire `CRC-32` + Studio `SHA-256` parity (Stage B), requires GMLAN `$A2 == 0xE2 0x00` before `$20` reboot + `1,500 ms` `U2105..U2145` cleanup (Stage C), and auto-saves `/GUNKYstuff/BACKUPS/CIM_<VIN>_93LC66A.bin` while keeping Saab's 512-byte `93LC66A` layout 100% stock Tech-2 compatible.
4. **`Gunk Modules`, `<1s` `$3B F7` `Extra Factory Options` & `AW55` `OEM+` TCM Flasher:**
   - **`03_CIM` (`12842079AA`):** Pickable **Steering-Wheel `MAUTO` Sentronic (`0x2F0`) Shifters** with live `0x290` wheel-button capture, `M-Gate Auto-Intercept`, and `P0826` mutual-exclusion guard; PyGhidra-verified **`CIM -> AW55 TCM` `Sport` & `Winter` Mode (`0x380`)** + `[Test MIU SPORT/WINTER]`; unplugged-SCL zero-DTC mask with safe ISM coil lifecycle; and toggleable **`No-ICM Clean Delete`**.
   - **`05_REC` / `04_UEC` / `16_ACC` / `02_TCM`:** 3-mode Smart LED (`Halogen Stock` • `Smart LED` • `Full LED`), `<28 mph` upstream cornering fogs, `3x` CHMSL brake strobe (`0xFE54` gap blanking), `VBAT >= 12.0 V` flap-safe `ACC Start`, and `AW55` `64 KB` (`0x070000..0x07FFFF`) `OEM+` TCM presets.
5. **5 Trademark-Clean Cockpit Themes & Hardware UX Polish:**
   - **5 Cockpit Themes (Synced with `GunkDongleStudio`):** `Night Panel Green`, `Blackout AMOLED`, `Gunk Workshop Slate` (Default), `Ice-Block Nordic Blue`, and `Shop Bay Daylight`.
   - **Zero Top-Bar GRAM Ghosting, 2-Finger `FT6336` (`0x38`) Multi-Touch (`11 B` `Regs 0x02..0x0C`), and Direct `CH343` `GDSYNC` Serial SD Provisioning (`460800`/`921600` baud `CRC-32` + `SHA-256` verified).**
6. **Separate `app1` (`0x650000`) Open-Source Arcade (`Freedoom` + Porter Credits):**
   - Built as a completely separate OTA executable (`firmware/GunkArcade_GPL`, **0 bytes** of game code linked into `app0`) with 4 trademark-clean open-source titles and an on-device **`[Credits & Open-Source Licenses]`** viewer:
     1. **`Freedoom`** (`freedoom1.wad` / `freedoom2.wad` `BSD-3-Clause` pack attached on GitHub Releases as `GunkDiag_Freedoom_SD_Pack.zip`; `ESP-DOOM` engine `GPL-2.0` crediting `id Software`, `Simon Howard / Chocolate Doom`, `ozkl / doomgeneric`, and `Rear Labs rear16`).
     2. **`OpenLara (.PHD Engine)`** (`BSD-2-Clause` crediting `Timur "XProger" Gagiev` and `alexkid77`).
     3. **`CubeBoy (8-Bit Handheld)`** (`GPL-2.0` `gnuboy` crediting `Laguna & Gilgamesh`, `Damian M Gryski`, `rofl0r`, and `ducalex / retro-go`).
     4. **`Gunk City 3D`** (`MIT` crediting `Yousuf Amanuel`).
   - Full attributions and verbatim license texts: [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md) & [`LICENSES/`](LICENSES/).

---

## 2. `GunkDiag™` — Garage & Independent Shop Edition

Alongside the open-source DIY firmware in this repository, **Sanderson Tech LLC** offers the turnkey **`GunkDiag™ — Garage & Independent Shop Edition`** handheld for Saab specialists, independent repair shops, and automotive locksmiths:

1. **OBD-II Port `CIM` Remanufacturing & Virginization — Zero Disassembly Required:** Reset, virginize, and remarry donor `2003–2011` `9-3` `CIM` modules directly through the OBD-II port without pulling the steering wheel, opening the CIM housing, or desoldering/clipping the `93LC66A` EEPROM.
2. **Standalone Offline Security Access for Unlimited Vehicles:** Built-in offline security access directly on the handheld for unlimited cars—no laptop, no internet connection, and no online GlobalTIS / TIS2Web security approval required.

---

## 3. Dual-Partition (`app0` + `app1`) Build & Flash Instructions (`Waveshare ESP32-P4 3.5"`)

```powershell
# 1. Compile app0 (DIY Saab Diagnostics @ 0x10000 — zero game code linked in):
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkDiag

# 2. Compile app1 (Standalone Open-Source Arcade @ 0x650000 — zero diagnostic code linked in):
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkArcade_GPL

# 3. Flash app0 + app1 over CH343 UART-C (preserving nvs @ 0x9000, spiffs @ 0xc90000 & sec_nvs @ 0xfe0000):
esptool --chip esp32p4 --port COM28 --baud 460800 --before default-reset --after hard-reset write-flash -z --flash-mode keep --flash-freq keep --flash-size keep 0x10000 firmware/GunkDiag/build/GunkDiag.ino.bin 0x650000 firmware/GunkArcade_GPL/build/GunkArcade_GPL.ino.bin
```

---

## 4. Licensing, Liability Disclaimer & Non-Affiliation

- **Licenses:** `app0` (`firmware/GunkDiag`) is licensed under **[`PolyForm Noncommercial License 1.0.0`](LICENSE.md)**; `app1` (`firmware/GunkArcade_GPL`) is licensed under **[`GPL-2.0-or-later`](LICENSES/GPL-2.0.txt)** (see **[`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)**); hardware documentation is licensed under **[`CC BY-NC-SA 4.0`](LICENSE.md)**.
- **No-Warranty Disclaimer:** PROVIDED **"AS IS"**, WITHOUT WARRANTY OF ANY KIND. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, MODULE BRICKING, INTERRUPTED FLASH, OR VEHICLE DAMAGE.
- **Non-Affiliation:** Independent aftermarket diagnostic project compatible with 1998–2011 Saab vehicles. Not affiliated with, sponsored by, or endorsed by Saab AB, Scania CV AB, Hedin Parts & Logistics, or General Motors.
