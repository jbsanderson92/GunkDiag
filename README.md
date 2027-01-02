# GunkDiag™ v3.0.0 — 16 MB ESP32-P4 3.5" Touchscreen SD-Card-Free Diagnostic Handheld (`app0`) & Open-Source Arcade (`app1`)

[![Official Release: v3.0.0](https://img.shields.io/badge/Release-v3.0.0-00E599?style=for-the-badge)](https://github.com/jbsanderson92/GunkDiag/releases/tag/v3.0.0)
[![ESP32-C6 Dongle: GunkDong v3.0.0](https://img.shields.io/badge/ESP32--C6%20Dongle-GunkDong%20v3.0.0-0A58CA?style=for-the-badge)](https://github.com/jbsanderson92/GunkDong/releases/tag/v3.0.0)
[![Windows Suite: GunkDongleSuite_9440 v3.0.0](https://img.shields.io/badge/Windows%20Suite-GunkDongleSuite__9440%20v3.0.0-14B866?style=for-the-badge)](https://github.com/jbsanderson92/GunkDongleStudio/releases/tag/v3.0.0)
[![app0 License: PolyForm Noncommercial 1.0.0](https://img.shields.io/badge/app0-PolyForm%20Noncommercial%201.0.0-8B0000?style=for-the-badge)](LICENSE.md)
[![app1 Arcade: GPL-2.0 / BSD / MIT](https://img.shields.io/badge/app1%20Arcade-GPL--2.0%20%2F%20BSD%20%2F%20MIT-2E5A88?style=for-the-badge)](THIRD_PARTY_LICENSES.md)
[![Report an Issue](https://img.shields.io/badge/Report%20Issues-GitHub-D97706?style=for-the-badge&logo=github&logoColor=white)](https://github.com/jbsanderson92/GunkDong/issues/new)
[![Donate via PayPal](https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white)](https://www.paypal.com/donate/?business=KK8LANY5RT7ZC&no_recurring=0&item_name=to+support+more+3AM+projects&currency_code=USD)

**Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC. All Commercial Rights Reserved.**

> [!IMPORTANT]
> **"AS IS" Automotive Safety Notice & Non-Affiliation:** Software, firmware patches, and documentation are provided **"AS IS" without warranty of any kind**. Always use a regulated `12.5–14.2 V` battery maintainer during ECU programming and verify local law/safety compliance.  
> **Independent Aftermarket Compatibility & Non-Affiliation Notice:** *GunkDong™, GunkDiag™, Gunk Dongle Suite™, and Gunk68K™ are independent clean-room diagnostic and hardware research products by John Benjamin Sanderson / Sanderson Tech LLC. Not affiliated with, sponsored by, or endorsed by General Motors, Saab Automobile AB, Saab AB, NEVS, Scania CV AB, Hedin Mobility Group, Opel Automobile GmbH, Vauxhall, Vetronix, or Bosch. Vehicle chassis/platform codes (9440, 9460, 9600, 9400, Epsilon, Gamma) and historical brand or protocol names are referenced strictly for factual nominative compatibility identification.*

---

## What's New in Official `v3.0.0`

1. **Cable-Free BLE 5.0 Staged ECU Flashing (`1.25 MB` `blkx_stage`) & Wireless Dongle / Handheld OTA:**
   - Paired wirelessly over **BLE 5.0 (`MTU 517`)** or wired **USB-C OTG** with **[`GunkDong`](https://github.com/jbsanderson92/GunkDong)** (`v3.0.0`), `GunkDiag` stages full RAM flash drivers and calibrations into `GunkDong`'s NOR flash and verifies **CRC-32 + SHA-256** on-chip before touching CAN—completing module programming autonomously on vehicle `+12 V` power even if BLE or USB drops mid-flash!
   - Update `GunkDong` (`ESP32-C6` Dual-OTA `ota_0 <-> ota_1`) wirelessly over BLE 5.0 directly from the handheld (`~22 s`), and update `GunkDiag` (`ESP32-P4`) or its internal `.gpack` vault from **[`GunkDongleSuite_9440.exe`](https://github.com/jbsanderson92/GunkDongleStudio)** over USB or Wi-Fi 6 (`~5 s`).
2. **SD-Card-Free Multi-Year Operation (`3.31 MB` Internal `spiffs` Vault + `.gpack`):**
   - Push your compiled `2003–2011` (`9440`) & `2006–2010` (`9460`) `gunk_my03_11.gpack` (`GPK1` XOR-delta container) into `GunkDiag`'s `3.31 MB` internal `spiffs` partition so Factory Stock Updates, Custom Gunk Upgrades, `512 B` `93LC66A` backups, `sec_nvs` `$27` tables, and `/flash_flight.log` crash breadcrumbs all run **with NO microSD card inserted** (microSD remains supported as optional expansion for `32 MB` `Gunk68K` card images and Arcade data).
3. **Split-Second `< 250 ms` Auto-VIN `READ CAR`, On-CIM `DID 0xF8` Registry & Mechanic-First UX:**
   - Auto-triggers `GD_CMD_FAST_CAR_SCAN` when `VBAT >= 11.0 V`, reads the M16C Data-Flash **`DID 0xF8` Gunk Car Registry**, displays instant **`GUNKED (v3)`** / **`STOCK - UPDATE`** / **`UPGRADE READY`** / **`LATEST STOCK`** pills, enforces live-vehicle connection gates on all write/key wizards, and unifies every screen onto a clean shop-mechanic grid with top-right `USB`/`BT + 4 RSSI bars`, auto-hiding flat-`100 mA` `AXP2101` battery HUD, and dual-color Amber `TX` / Emerald `RX` `P`/`I`/`K` bus indicators.
4. **NVS-Authoritative `app0 <-> app1` (`GunkArcade_GPL`) Dual-Slot Boot Handoff:**
   - `app0` (`0x10000`, `PolyForm-Noncommercial-1.0.0`, `0` game code) and `app1` (`0x650000`, `GPL-2.0-or-later` **`GunkArcade_GPL`**: `Freedoom`, `OpenLara`, `CubeBoy`, `Gunk City 3D`, `0` diagnostic code) use CRC32-verified NVS handoff with automatic ESP-IDF rollback cancellation so Arcade titles launch and return cleanly every time.
5. **Direct 4-Button Home Launcher, In-Car `1,500 FPS` BLE CAN-Storm Freeze Fix & [`[EXPERIMENTAL] The Overly Uncomplicated-Complicated Saab 9-3NG Remote Starter Guide (SINGLE WIRE RELAY-TO-RELAY UEC MOD)`](docs/UEC_R5_REMOTE_START_WIRING_GUIDE.md):**
   - Cold-boots directly into the **Direct 4-Button Home Launcher** (`APPS`, `GAMES`, `THEME`, `SETTINGS`), pairs a lock-free `32 KB` SPSC BLE ring + recursive `Spi2Guard` + silence-by-default `4 Hz` `P/I/K` BLE heartbeats (`<= 20.5 notif/s` filtered Live-Diag cap, `0` ring drops and `< 18 ms` frame time during `1,500 FPS` in-car CAN storms), and supports default-`OFF` (`2003–2006` `9440` Automatic only, zero cabin / untouched stock `ISM`) cooperative `03_CIM` + `04_UEC` parked remote start (`Fuse 24` + `Relay R5` + `15 A, >= 45 V Schottky, e.g. 15SQ045 / MBR1545 -> R11 Pin 86`).

---

## Official `v3.0.0` Downloads (`0` OEM Bytes)

| Release Asset (`0` OEM Bytes) | Target / Contents | Direct Download |
| :--- | :--- | :--- |
| **`GunkDiag_ESP32P4_v3.0.0.zip`** | Waveshare `ESP32-P4-WIFI6-Touch-LCD-3.5` (`FullFlash_0x0.bin` `app0+app1` + `Update_app0.bin` + `Update_app1_Arcade.bin` + `SHA256SUMS.txt`) | **[Download `GunkDiag_ESP32P4_v3.0.0.zip`](https://github.com/jbsanderson92/GunkDiag/releases/download/v3.0.0/GunkDiag_ESP32P4_v3.0.0.zip)** |
| **`GunkDong_ESP32C6_v3.0.0.zip`** | Companion 4 MB `ESP32-C6` Dongle Firmware (`Dual-OTA` + `1.25 MB` `blkx_stage`) | **[Download `GunkDong_ESP32C6_v3.0.0.zip`](https://github.com/jbsanderson92/GunkDong/releases/download/v3.0.0/GunkDong_ESP32C6_v3.0.0.zip)** |
| **`GunkDongleSuite_9440_Setup_v3.0.0.exe`** | Windows 10/11 x64 Suite + `.gpack` Handheld Pusher + `Gunk68K.exe` + 32-bit `J2534`/`D-PDU` | **[Download `GunkDongleSuite_9440_Setup_v3.0.0.exe`](https://github.com/jbsanderson92/GunkDongleStudio/releases/download/v3.0.0/GunkDongleSuite_9440_Setup_v3.0.0.exe)** |

**Hardware & Open-Source `app1` Arcade Upstreams:**
- **Handheld Target Board:** [Waveshare `ESP32-P4-WIFI6-Touch-LCD-3.5`](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-3.5) • [WCH CH343 USB-UART Driver](https://www.wch-ic.com/downloads/CH343SER_EXE.html)
- **Arcade (`app1` @ `0x650000`) Credits & Licenses ([`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)):** [**Freedoom `v0.13.0`**](https://freedoom.github.io/download.html) • [**ESP-DOOM**](https://github.com/rear16/ESP-DOOM) / [**doomgeneric**](https://github.com/ozkl/doomgeneric) / [**Chocolate Doom**](https://github.com/chocolate-doom/chocolate-doom) • [**OpenLara**](https://github.com/XProger/OpenLara/releases) • [**gnuboy**](https://github.com/rofl0r/gnuboy) / [**Retro-Go**](https://github.com/ducalex/retro-go) / [**gbdev Homebrew Hub**](https://hh.gbdev.io/)


> [!IMPORTANT]
> **One Active Controller at a Time (`USB-C` Priority + Direct Windows Bluetooth LE):**  
> - `GunkDong` serves **one active controller at once**: either **`GunkDongleSuite_9440.exe` / `Gunk68K.exe`** on Windows (USB-C or Bluetooth LE) **or** the **`GunkDiag` Handheld** (USB-C OTG or BLE 5.0). Both host bindings (`pcid` + `bhid`) stay saved in NVS, **one active at a time**—disconnect the Handheld or close the PC USB port (`DTR=0`) before switching hosts. An open USB-C port (`DTR=1` with live USB `SOF`) immediately preempts Bluetooth LE and resumes BLE advertising within `250 ms` of port close or cable unplug.  
> - **Windows 10/11 Bluetooth LE:** Simply turn **Bluetooth ON** in Windows Quick Settings and click **Connect** inside `GunkDongleSuite_9440.exe` or `Gunk68K.exe`. **Do NOT pair `GunkDong` in *Windows Settings › Bluetooth & devices***—the Suite connects directly over WinRT GATT, and an OS-level pairing can hold the link in the background and hide the dongle from the Suite.  
> - **Why NXP `TJA` (`TJA1040` / `TJA1050` / `TJA1051T/3`) Is Mentioned Alongside `SN65HVD230` (`VP230`):** NXP `TJA`-series transceivers are the factory `500 kbps` P-Bus HS-CAN transceivers soldered onboard most vehicle modules (`CIM`, `ECM`, `TCM`, `MIU`, `ESP`). The DIY `GunkDong` BOM specifies `3.3 V` single-supply **`SN65HVD230` (`VP230`)** for simple `3.3 V`-only `ESP32-C6` wiring; if building a custom PCB with **`TJA1051T/3`** to match the vehicle modules' transceiver family, note it is **not** pin-equivalent to a `3.3 V` `VP230` breakout (`TJA1051T/3` requires **`5 V` on `Pin 3 VCC`**, **`3.3 V` on `Pin 5 VIO`**, and `Pin 8 S = GND`).

---

## Live `v3.0.0` Handheld UI & Companion `GunkDong` DIY Hardware Gallery

<p align="center">
  <img src="docs/images/gunk-v3-ecosystem-and-diy-collage.jpg" alt="GunkDiag v3.0.0 Wireless BLE 5.0 APPS Menus and Companion GunkDong DIY ESP32-C6 Dual-CAN Hardware Build" width="820" />
  <br />
  <em><code>GunkDiag v3.0.0</code> mechanic-friendly <code>APPS</code> menus with live 4-bar Battery + 4-bar BLE 5.0 HUD alongside the companion <code>GunkDong</code> DIY Dual-CAN perfboard build.</em>
</p>

| `APPS` — Wireless Module Upgrades, SRS Check & Guided Wizards | `APPS` — TCM Setup, `Gunk68K`, Repair Guide & `sec_nvs` Vault |
| :---: | :---: |
| <img src="docs/images/gunkdiag-v3-apps-upgrades-and-srs.jpg" alt="GunkDiag APPS screen showing Module Upgrades & Options WIRELESS OK, Airbag & Seatbelt SRS CHECK, Steering Lock & Keys, Service Wizards GUIDED, Full Car Fault Sweep, and Live Module Diagnostics" width="410" /> | <img src="docs/images/gunkdiag-v3-apps-tools-and-vault.jpg" alt="GunkDiag APPS screen showing Live Module Diagnostics, Transmission Setup TCM, Gunk68K Card Emulator, Workshop Repair Guide, Custom File Flasher, and Security Key Vault READY" width="410" /> |
| *`Module Upgrades & Options [WIRELESS OK]`, `Airbag & Seatbelt SRS [SRS CHECK]`, `Steering Lock & Keys`, and `Service Wizards [GUIDED]`* | *`Transmission Setup (TCM)`, `Gunk68K Card Emulator`, `Workshop Repair Guide`, `Custom File Flasher`, and internal `Security Key Vault [READY]`* |
| **Companion `GunkDong` DIY Perfboard — Top Component Side** | **Companion `GunkDong` DIY Perfboard — Underside Wiring** |
| <img src="docs/images/gunkdong-diy-perfboard-top.jpg" alt="Companion GunkDong ESP32-C6 DIY perfboard top side" width="380" /> | <img src="docs/images/gunkdong-diy-perfboard-underside.jpg" alt="Companion GunkDong ESP32-C6 DIY perfboard underside wiring" width="380" /> |

---

## Complete `/docs` Technical & Builder Reference Library

| Reference Document | What It Covers |
| :--- | :--- |
| **[`docs/HARDWARE_PINOUT_AND_BUILD_GUIDE.md`](docs/HARDWARE_PINOUT_AND_BUILD_GUIDE.md)** | Forensic `ESP32-C6` SuperMini silkscreen & GPIO pinout (`TX`=`GPIO 16`, `RX`=`GPIO 17`), `SN65HVD230`, `TH8056KDC`, `220 kΩ / 15 kΩ` `GPIO 0` `VBAT`, and **`TI TLIN1027DRQ1` (`Pin 5 = GND`) vs. `L9637D` footprint incompatibility warning** |
| **[`docs/FLASH_SAFETY_AND_CIM_REGISTRY.md`](docs/FLASH_SAFETY_AND_CIM_REGISTRY.md)** | 4 MB C6 Dual-OTA (`ota_0`/`ota_1`) + `1.25 MB` `blkx_stage` autonomous `+12 V` staged flashing, M16C Data-Flash **`DID 0xF8` Gunk Car Registry**, `< 250 ms` `READ CAR` swap-healing, and hard `0x250` SRS pyrotechnic interlock |
| **[`docs/USER_AND_WIZARD_GUIDE.md`](docs/USER_AND_WIZARD_GUIDE.md)** | True Black AMOLED UI, Auto-VIN `[ READ CAR ]` lock & status pills, SD-card-free `.gpack` Stock Updates & Custom Upgrades, `Gunk68K` 1-Click Workspace Prep, Zero-Hex Key Wizards, CIM Engine Start, `Cluster Info HUD` & BLE/Wi-Fi OTA |
| **[`docs/THREE_SUITE_ROADMAP.md`](docs/THREE_SUITE_ROADMAP.md)** | **`GunkDongleSuite_9440.exe`** (`9440` & `9460`), **`GunkDongleSuite_9400_9600.exe`** (`9400` & `9600` Dual-K-Line), **`GunkDongleSuite_EUEpsilon.exe`** (European `Epsilon`/`Gamma` + **Open Call for Testers**), and Android/iOS BLE 5.0 roadmap |
| **[`[EXPERIMENTAL] The Overly Uncomplicated-Complicated Saab 9-3NG Remote Starter Guide (SINGLE WIRE RELAY-TO-RELAY UEC MOD)`](docs/UEC_R5_REMOTE_START_WIRING_GUIDE.md)** | `[EXPERIMENTAL]` · Default `OFF` · `2003–2006` `9440` Automatic only · Zero cabin / untouched stock `ISM`: underhood `UEC` `Fuse 24` + `Relay R5` + `15 A, >= 45 V Schottky, e.g. 15SQ045 / MBR1545` (`-> R11 Pin 86`), stock-fob `5x LOCK` / `4th-Btn Hold`, `750 ms` watchdog, `32-min` hard ceiling & zero-stall key takeover |

---

## Clickable `GunkDong` DIY Bill of Materials (Amazon, DigiKey & Mouser)

> [!WARNING]
> **Three Non-Negotiable DIY Hardware Rules:**
> 1. **Desolder `R2` (`120 Ω` / `121`)** on pre-made `SN65HVD230` (`VP230`) breakouts, and **never** apply `+12 V` to the ESP32-C6 SuperMini's underside `B+ / B-` LiPo pads (wire the `220 kΩ / 15 kΩ` `VBAT` divider strictly to pad **`0` / `GPIO 0`**).
> 2. **Use `TI TLIN1027DRQ1` (`SOIC-8`) for `U4` & `U5`:** **`L9637D` is NOT pin-compatible** with the `TLIN1027DRQ1` footprint (`Pin 2` is `EN` input on `TLIN1027DRQ1` vs `LO` output on `L9637D`; `Pin 3` is `NC` vs `VCC`; `Pin 5` is `GND`). Never bridge OBD Pin 7 and Pin 8 onto a single transceiver.
> 3. **Diode-OR & Switch `5 V` Buck Output:** Install `1N5822` Schottky diodes on OBD Pin 16 (`D1`) and `5 V` buck output (`D2`, cathode toward `5V` pad) with `SW1` (`HANDHELD` vs `PC`) so vehicle `+12 V` and laptop USB never clash.

| Ref | Qty | Component & Specification | Circuit Role | Clickable Supplier Links |
| :--- | :---: | :--- | :--- | :--- |
| **`U1`** | 1 | **`ESP32-C6 SuperMini`** *(4 MB Flash)* | Dual `TWAI0` + `TWAI1` + `UART1` + USB-C + BLE 5.0 MCU | [Amazon](https://www.amazon.com/s?k=ESP32-C6+SuperMini) • [DigiKey (`ESP32-C6-DEVKITM-1`)](https://www.digikey.com/en/products/result?keywords=ESP32-C6-DEVKITM-1) • [Mouser](https://www.mouser.com/c/?q=ESP32-C6-DEVKITM-1) |
| **`U2`** | 1 | **`SN65HVD230` (`VP230`)** `3.3 V` HS-CAN | `TWAI0` `500 kbps` HS-CAN (`GPIO 20/19`, **remove `R2` `120 Ω`!**) → OBD Pins 6 & 14 | [Amazon (`B00KM6XMXO`)](https://www.amazon.com/dp/B00KM6XMXO) • [DigiKey (`SN65HVD230DR`)](https://www.digikey.com/en/products/result?keywords=SN65HVD230DR) • [Mouser](https://www.mouser.com/c/?q=SN65HVD230DR) |
| **`U3`** | 1 | **`TH8056KDC`** *(or `NCV7356`)* `SOIC-8` | `TWAI1` `33.3k/83.3k` SW-CAN + `12 V` HVWU (`GPIO 18/14/2/3`) → OBD Pin 1 | [DigiKey (`2403135`)](https://www.digikey.com/en/products/result?keywords=2403135) • [Mouser (`NCV7356`)](https://www.mouser.com/c/?q=NCV7356) |
| **`U4, U5`** | 2 | **`TI TLIN1027DRQ1`** `SOIC-8` + DIP Adapter | **2x Isolated K-Line ICs:** `U4` (`GPIO 16/17/1`) → Pin 7; `U5` (`GPIO 16/7/6`) → Pin 8 | [DigiKey (`13563009`)](https://www.digikey.com/en/products/result?keywords=13563009) • [Mouser (`TLIN1027DRQ1`)](https://www.mouser.com/c/?q=TLIN1027DRQ1) • [Amazon `SOIC-8` Adapter (`B0716TB6X3`)](https://www.amazon.com/dp/B0716TB6X3) |
| **`D1, D2`** | 2 | **`1N5822`** (`3 A, 40 V` Schottky Diode) | `D1`: OBD Pin 16 `+12 V` protection; `D2`: `5 V` buck → `VBUS` OR-ing | [Amazon](https://www.amazon.com/s?k=1N5822+Schottky+Diode) • [DigiKey (`1N5822`)](https://www.digikey.com/en/products/result?keywords=1N5822) • [Mouser](https://www.mouser.com/c/?q=1N5822) |
| **`D3, D4`** | 2 | **`1N4007`** (`1 A` Reverse-Blocking Diode) | Series diodes feeding `2x 510 Ω 1/2 W` K-Line Pin 7 & Pin 8 master pull-ups | [Amazon](https://www.amazon.com/s?k=1N4007+diode) • [DigiKey (`1N4007`)](https://www.digikey.com/en/products/result?keywords=1N4007) • [Mouser](https://www.mouser.com/c/?q=1N4007) |
| **`PSU1, SW1`** | 1+1 | **`MP1584EN` `5 V 3 A` Buck** + **`SPDT` Switch** | Optional OBD `+12 V → 5 V` handheld OTG supply + `HANDHELD / PC` isolation | [Amazon (`B01MQGMOKI`)](https://www.amazon.com/dp/B01MQGMOKI) • [DigiKey (`OKI-78SR-5/1.5-W36-C`)](https://www.digikey.com/en/products/detail/murata-power-solutions-inc/OKI-78SR-5-1-5-W36-C/2259781) • [Amazon `SPDT`](https://www.amazon.com/s?k=mini+SPDT+slide+switch) |
| **`R_KIT, J1`** | Set | **`1/2 W` Metal-Film Resistors** + **`J1962M` Plug** | `220k/15k` `GPIO 0` `VBAT`, `6.49k` `LOAD`, `10k`+`2x 4.7k` `RXD`, `2x 510 Ω` K-Line | [DigiKey (`YAGEO 1/2W`)](https://www.digikey.com/en/products/result?keywords=YAGEO+MFR-50FTF52) • [Amazon `J1962M` Male Shell](https://www.amazon.com/s?k=OBD2+16+pin+male+connector+shell) |

---

## Building & Flashing `app0` + `app1` (`16 MB Waveshare ESP32-P4 3.5"`)

```powershell
# 1. Compile app0 (Diagnostics @ 0x10000) & app1 (Open-Source Arcade @ 0x650000):
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkDiag
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkArcade_GPL

# 2. Flash app0 + app1 at 921600 baud (preserving nvs @ 0x9000, spiffs @ 0xc90000 & sec_nvs @ 0xfe0000):
esptool --chip esp32p4 --port COM28 --baud 921600 write-flash -z 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 GunkDiag.ino.bin 0x650000 GunkArcade_GPL.ino.bin
```

---

## A Quick Note From My Workbench / Support 3AM Projects

Every circuit trace, clean-room protocol driver, Dual-OTA anti-brick flash guard, and late-night module upgrade in the **Gunk v3.0.0** ecosystem was built after hours at the workbench—usually well past 3 AM with the shop rabbit supervising. If `GunkDong`, `Gunk Dongle Suite`, or `GunkDiag` helped keep your car on the road, saved a trip to a dealer tool, or inspired your own DIY hardware build, consider fueling the next round of transceivers, connectors, and late-night coffee:

<p align="center">
  <a href="https://www.paypal.com/donate/?business=KK8LANY5RT7ZC&no_recurring=0&item_name=to+support+more+3AM+projects&currency_code=USD">
    <img src="https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white" alt="Donate via PayPal to support more 3AM projects" />
  </a>
</p>

<p align="center">
  <img src="assets/bench-and-bun-collage.jpg" alt="Late-night PCB hardware mods, board experiments, and shop supervisor rabbit" width="580" />
  <br />
  <sub><em>Late-night bench prototypes, PCB/thermal mods &amp; the shop supervisor.</em></sub>
</p>
