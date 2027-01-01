> [!CAUTION]
> **PRE-CAR VERIFICATION BUILD (`v2.4.6-pretest`) — LIVE IN-VEHICLE RE-TESTING STILL REQUIRED**  
> - **Pre-Car Re-Testing Notice:** `v2.4.6-pretest` passed offline disassembly, permanent-bootloader address whitelisting (`verifyNoBootloaderOverlap`), 3-stage stock-first + runtime `B1000` CRC proofs, and **22/22 `--selftest --offline` checks (`EXIT_CODE=0`)**, and **still requires live in-vehicle re-testing** before daily-driver reliance.  
> - **"AS IS" No-Warranty & Automotive Safety Disclaimer:** Software, firmware patches, schematics, and documentation are provided strictly **"AS IS" without warranty of any kind**. Modifying ECU/CIM/TCM/ACC/UEC/REC/BCM firmware or coding, actuating windows/relays, altering exterior lighting/brake strobes, or servicing SRS/Airbag systems carries inherent risk of vehicle immobilization, component damage, or personal injury; users assume all responsibility for off-road/local-law compliance, pinch/visibility safety, regulated **`12.5–14.2 V` battery maintainer** support, **wired USB-C flashing** (BLE is hard-blocked for flashing), and saving full EEPROM/flash backups first.  
> - **Dual K-Line Hardware Warning:** **Never** plug a single-transceiver bridged `Pin 7 + Pin 8` K-Line adapter into **Dodge / Plymouth / Chrysler / Mopar** vehicles (which carry switched power/SCI on OBD Pin 8); always use `GunkDong`'s two isolated K-Line transceivers (`U4` Pin 7 + `U5` Pin 8) for safe universal use.  
> - **Trademark Non-Affiliation:** *Independent aftermarket diagnostic and research project compatible with 1998–2011 Saab vehicles. Not affiliated with, sponsored by, or endorsed by Saab AB, Scania CV AB, Hedin Parts & Logistics, or General Motors.* See [`CLEAN_ROOM_AND_SAFETY.md`](CLEAN_ROOM_AND_SAFETY.md).

# GunkDiag™ — 3.5" Touchscreen Saab Diagnostic, Zero-DTC Module Suite (`app0`) & Open-Source Arcade (`app1`) Handheld (`v2.4.6-pretest`)

[![Pre-Release: v2.4.6-pretest](https://img.shields.io/badge/Pre--Release-v2.4.6--pretest-F59E0B?style=for-the-badge)](https://github.com/jbsanderson92/GunkDiag/releases/tag/v2.4.6-pretest)
[![ESP32-C6 Dongle: GunkDong v2.4.6](https://img.shields.io/badge/ESP32--C6%20Dongle-GunkDong%20v2.4.6-0EA5A0?style=for-the-badge)](https://github.com/jbsanderson92/GunkDong)
[![Windows Studio: GunkDongleStudio v2.4.6](https://img.shields.io/badge/Windows%20Studio-GunkDongleStudio%20v2.4.6-14B866?style=for-the-badge)](https://github.com/jbsanderson92/GunkDongleStudio)
[![app0 License: PolyForm Noncommercial 1.0.0](https://img.shields.io/badge/app0-PolyForm%20Noncommercial%201.0.0-8B0000?style=for-the-badge)](LICENSE.md)
[![app1 Arcade: GPL-2.0 / BSD / MIT](https://img.shields.io/badge/app1%20Arcade-GPL--2.0%20%2F%20BSD%20%2F%20MIT-2E5A88?style=for-the-badge)](THIRD_PARTY_LICENSES.md)
[![Report an Issue](https://img.shields.io/badge/Report%20Issues-GitHub-D97706?style=for-the-badge&logo=github&logoColor=white)](https://github.com/jbsanderson92/GunkDong/issues/new)
[![Donate via PayPal](https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white)](https://www.paypal.com/donate/?business=KK8LANY5RT7ZC&no_recurring=0&item_name=to+support+more+3AM+projects&currency_code=USD)

<!-- GUNKWORKS-V2411-HERO-START -->
## Autonomous `2.19 MB` (`blkx_stage`) On-Dongle BLE 5.0 & USB-C Flash Staging + Three Dedicated SD-Free Vehicle Suites (`v2.4.11-pretest`)

> [!IMPORTANT]
> **Pre-Staged On-Dongle Anti-Brick Flashing (`2.19 MB` `blkx_stage`) & Zero-microSD Handheld Operation:**  
> **`GunkDong` (`ESP32-C6`, custom 4 MB flash: `1.69 MB` `app0` + `2.19 MB` `blkx_stage` + `64 KB` `blkx_meta`)** now pre-stages the entire ECU calibration and RAM flash loader onto the dongle's internal NOR flash over **BLE 5.0** or **USB-C** and verifies full **IEEE CRC-32 + SHA-256** digests on-chip (`VBAT >= 10.70 V`, `RPM == 0`, pre-erase `$27` SecurityAccess) **before touching CAN**—completing ECU programming autonomously on vehicle `+12 V` OBD power even if wireless BLE or USB disconnects mid-flash.  
>
> To keep menus focused, isolate incompatible ECU memory maps, and keep each platform's compressed update pack compact (`~450 KB – 1.2 MB`), the PC & handheld ecosystem is now organized into **three dedicated vehicle suites** so the **16 MB `GunkDiag` ESP32-P4 handheld (`6.25 MB` `app0` + `6.25 MB` `app1` + `3.31 MB` internal `spiffs` vault) requires NO microSD card** for core diagnostics, `512 B` `93LC66A` EEPROM backups, flight-recorder logs, or module updates:
> 1. **`DongleSuite93BLS.exe` — Saab 9-3NG (2003–2014) & Cadillac BLS Suite** *(Active Pre-Release Now — Shared Renesas M16C `03_CIM` & `512 B` `93LC66A` Architecture)*
> 2. **`DongleSuite95OG93.exe` — Saab 9-5 (1998–2010) & OG 9-3 (1998–2003) Suite** *(Next Up — Dual Isolated K-Line Pins 7/8 + Trionic T7/T5, TWICE & DICE)*
> 3. **`DongleSuiteOpel.exe` — Opel / Vauxhall Suite (Vectra C, Signum, Astra H, Zafira B, Corsa D)** *(Planned After 9-3 & 9-5 — `1 KB` `93LC76` / HC912 CIM, Corsa BCM & CarPass PIN — **Community Testers Wanted:** if you know Opel/Corsa internals or own an Opel and want to help test when Opel development starts, please reach out via GitHub Issues!)*
<!-- GUNKWORKS-V2411-HERO-END -->

**Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC. All Commercial Rights Reserved.**

**GunkDiag™ v2.4.6** is a batteryless 5 V USB-C `480×320` capacitive multi-touch (`FT6336`) diagnostic, live-gauge, Zero-DTC module customization, `5-ISK` Hitag2 key vault, `SDM` (`0x250`) Airbag squib `Ohms`, `AW55` `OEM+` TCM, and dual-partition open-source Arcade handheld engineered for `1998–2011` Saab vehicles on the **[`Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5`](https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-3.5)** paired over wired USB-C OTG with **[`GunkDong™`](https://github.com/jbsanderson92/GunkDong)** and provisioned by **[`GunkDongleStudio™`](https://github.com/jbsanderson92/GunkDongleStudio)**.

---

## 1-Click Direct Downloads (`v2.4.6-pretest` — 0 OEM Bytes) & Official Companion Links

| Release Package (`0` OEM Bytes) | Platform / Target | 1-Click Direct Download |
| :--- | :--- | :--- |
| **`GunkDiag_ESP32P4_DIY_v2.4.6.zip`** | Waveshare ESP32-P4 3.5" (`app0 @ 0x10000` + `app1 @ 0x650000` + SD Template + `SHA256`) | **[Download `GunkDiag_ESP32P4_DIY_v2.4.6.zip`](https://github.com/jbsanderson92/GunkDiag/releases/download/v2.4.6-pretest/GunkDiag_ESP32P4_DIY_v2.4.6.zip)** |
| **`GunkDiag_Freedoom_SD_Pack.zip`** | `BSD-3-Clause` `freedoom1.wad` + `freedoom2.wad` + `FREEDOOM_COPYING.txt` for MicroSD | **[Download `GunkDiag_Freedoom_SD_Pack.zip`](https://github.com/jbsanderson92/GunkDiag/releases/download/v2.4.6-pretest/GunkDiag_Freedoom_SD_Pack.zip)** |
| **`GunkDongleSetup_v2.4.6.exe`** | Windows 10/11 Installer (`Studio` + Handheld Flasher/`GDSYNC` + `J2534` + Tech2Win `D-PDU`) | **[Download `GunkDongleSetup_v2.4.6.exe`](https://github.com/jbsanderson92/GunkDongleStudio/releases/download/v2.4.6-pretest/GunkDongleSetup_v2.4.6.exe)** |
| **`GunkDongleStudio_Portable_v2.4.6.zip`** | Windows 10/11 Portable Suite (`GunkDongleStudio.exe` + `J2534`/`DPDU` DLLs) | **[Download `GunkDongleStudio_Portable_v2.4.6.zip`](https://github.com/jbsanderson92/GunkDongleStudio/releases/download/v2.4.6-pretest/GunkDongleStudio_Portable_v2.4.6.zip)** |
| **`GunkDong_ESP32C6_Firmware_v2.4.6.zip`** | ESP32-C6 Dongle Firmware (`0x10000` Update + `0x0` 4 MB Full Flash) | **[Download `GunkDong_ESP32C6_Firmware_v2.4.6.zip`](https://github.com/jbsanderson92/GunkDong/releases/download/v2.4.6-pretest/GunkDong_ESP32C6_Firmware_v2.4.6.zip)** |

**Verified Official Hardware, Driver, Companion & Open-Source Arcade Links:**
- **Waveshare `ESP32-P4-WIFI6-Touch-LCD-3.5` Hardware Docs:** https://docs.waveshare.com/ESP32-P4-WIFI6-Touch-LCD-3.5
- **WCH CH343 USB-UART Driver (`UART-C` Flashing & High-Speed `GDSYNC` SD Provisioning):** https://www.wch-ic.com/downloads/CH343SER_EXE.html
- **SavvyCAN (`GVRET` Dual-Bus Sniffer):** https://www.savvycan.com/
- **ACDelco TDS (`Tech2Win` & GM SPS Subscriptions):** https://www.acdelcotds.com/
- **Hedin Parts & Logistics (Genuine Saab Original Parts):** https://hedinparts.com/en/automotive-parts/saab-original
- **`Freedoom v0.13.0` (`BSD-3-Clause` WADs):** https://freedoom.github.io/download.html
- **`ESP-DOOM` / `doomgeneric` / `Chocolate Doom` (`GPL-2.0`):** https://github.com/rear16/ESP-DOOM | https://github.com/ozkl/doomgeneric | https://github.com/chocolate-doom/chocolate-doom
- **`OpenLara` (`BSD-2-Clause` Engine + Legal 1996 `.PHD` Level Data):** https://github.com/XProger/OpenLara/releases (1996 classic `.PHD` data available on [Steam](https://store.steampowered.com/app/224960/Tomb_Raider_I_1996/) & [GOG](https://www.gog.com/en/game/tomb_raider_123))
- **`gnuboy` / `Retro-Go` / `gbdev Homebrew Hub` (`CubeBoy` 8-Bit Homebrew ROMs):** https://github.com/rofl0r/gnuboy | https://github.com/ducalex/retro-go | https://hh.gbdev.io/

---

## 1. 5-Layer Mid-Flash Cable-Pull & Power-Loss Recovery

1. **Layer 1 — OBD-Powered `GunkDong` Autonomous `$3E` (`TesterPresent`) Session-Hold:** Because `GunkDong` stays powered by OBD-II Pin 16 (`+12 V`), if the USB-C OTG cable is pulled or interrupted mid-flash, `GunkDong` drops any incomplete COBS / IEEE `CRC-32` wire chunk before it touches CAN and autonomously sends GMLAN `$3E` (`TesterPresent`) frames to keep the ECU's unlocked programming session alive for reconnection.
2. **Layer 2 — `.wal` Write-Ahead Resume Journal on MicroSD (& PC):** `GunkDiag` (and `GunkDongleStudio`) commits a block-level `.wal` Write-Ahead Resume Journal recording VIN, module ID, `SHA-256` payload digest, and last acknowledged `$36` block index alongside automatic `/GUNKYstuff/BACKUPS/CIM_<VIN>_93LC66A.bin` backups.
3. **Layer 3 — Permanent Primary Bootloader Whitelist (`verifyNoBootloaderOverlap`):** Enforced fail-closed in RAM **before** `$28` / `$34`, permanently protecting `0x0FC000..0x0FFFFF` (`03_CIM` M16C Boot ROM, keeping `02_MOD749` strictly in volatile SRAM `0x000400..0x002BFF`), `0x0000..0x28FF` & `0xF800..0xFFFF` (`05_REC` / `04_UEC` NEC `78K0` bootloader), `0x000000..0x00FFFF` (`02_TCM` `SH7055` bootloader), and `PPAGE 0x3F` (`0xF000..0xFFFF` + EEPROM `0x080A..0x0BE6` on `16_ACC`).
4. **Layer 4 — Wired USB-C OTG Flash Lock (BLE Hard-Blocked for Flashing):** Plugging `GunkDong` into the ESP32-P4 USB-C OTG port immediately preempts BLE and lights the top-bar **`USB`** badge. All `.gbf` flashes and `93LC66A` writes hard-require `isUsbConnected() == true` (`BLE` is strictly limited to live gauges, DTC scans, and `<1s` `$3B F7` option toggles).
5. **Layer 5 — 3-Stage Stock-First + Runtime `B1000` CRCs + `$A2` Gate + `1,500 ms` Sweep:** Stage A proves CRC math on unmodified stock `.gbf` first; Stage B independently re-verifies patched RAM bootloader + runtime `B1000` CRCs + Studio/Handheld `SHA-256` parity + wire `CRC-32`; Stage C requires GMLAN `$A2 == 0xE2 0x00` from the ECU bootloader before `$20` reboot plus a `1,500 ms` post-flash `U2105..U2145` sweep (`RPM == 0`).

---

## 2. Vehicle Compatibility Matrix

| Vehicle / Ecosystem | Active Buses via `GunkDong` | Supported Capabilities on `GunkDiag` + `GunkDong` |
| :--- | :--- | :--- |
| **`2003–2011` Saab 9-3 (`9440`)** | `500 kbps` P-Bus (Pins 6/14) + `33.333 / 83.333 kbps` SW-CAN I-Bus (Pin 1 + `12 V` HVWU) + OBD Pin 7 | 18-ECU DTC scan/clear, 7-card real-time cockpit gauges, MY-filtered `BCM & Doors` (`0x242` + `0x243/0x248/0x24A/0x24B`), `SDM` (`0x250`) live Airbag squib `Ohms` + `B0051`-gated SRS clear, SPS `.gbf` flasher, & **Zero-DTC Gunk Custom Firmwares** *(currently targeting `2003–2006` `12842079AA` CIM, `12772126AE` REC, `12783250BE` UEC, `12758248CA` ACC, and `55560820AA` / `55560822AA` TCM)* |
| **`1998–2010` OG 9-5 (`9600`) & `1998–2002` OG 9-3 (`9400`)** | Isolated `U4` OBD Pin 7 + `U5` Saab Pin 8 (`5-baud KW82` @ `8192`/`9600`/`10400` & `KWP2000` Fast Init) | Isolated Pin 7 + Saab Pin 8 diagnostics & service wizards (`TWICE`, `DICE`, `SID`/`OpenSID`, `ACC`, `MIU`, `SRS` `KW82`, `ABS/ESP` `0x28`, `AHL` `0x70`) |
| **GM `Tech2Win` (via Windows `GunkDongleStudio`)** | Auto-registered 32-bit `J2534` & `D-PDU` (`GunkDongleDPDU.dll`) | Native `Tech2Win` (`12 V HVWU`, live `GPIO0` `VBAT`, automatic Pin 7/8 `FastInitPins = 24:8 28:8 70:8`) |
| **Universal Any-Car (via `GunkDong`)** | Auto-detecting USB-C CDC & BLE 4.0+/5.0 | **`SavvyCAN` `GVRET`** dual-bus (`Bus 0` + `Bus 1`), **Lawicel `SLCAN`**, and **`ELM327`** USB/BLE |

---

## 3. Complete `GunkDiag™` Feature Breakdown (`app0` Saab Suite + `app1` Open-Source Arcade)

### A. `app0` (`0x10000`) — Zero-DTC `Gunk Modules`, `Extra Factory Gunk`, `TCM`, `BCM & Doors` & `SDM` `Ohms`
*(`PolyForm-Noncommercial-1.0.0` — **0 bytes** of game code compiled or linked into `app0`)*

- **5 Trademark-Clean Cockpit Themes (Synced with `GunkDongleStudio`):** `Night Panel Green` (`#07110B` / `#2EE86E`), `Blackout AMOLED` (`#000000` / `#00E599`), `Gunk Workshop Slate` (Default `#121519`), `Ice-Block Nordic Blue` (`#131821` / `#4DA3FF`), and `Shop Bay Daylight` (`#F3F5F8`), rendered with zero top-bar GRAM ghosting.
- **`03_CIM` (`12842079AA`):**
  - **Default-ON Unplugged-SCL 1st-Insert Unlock:** Unlocks immediately on 1st valid key insert with unplugged Steering Column Lock, **`0%` idle solenoid duty**, and all **33 SCL DTCs masked** (`B1000` clean).
  - **Pickable `MAUTO` Wheel Shifters (`0x381` + `M`-Gate `0x290` Mute):** Live `0x290` steering-wheel button capture for `AW55` Sentronic `UP`/`DOWN` shifts on `0x381`, muting `0x290` audio/SID presses only in the `M` gate (`P0826` mutual-exclusion guard).
  - **Held-Level `0x380` Fog/Cruise `Sport` & `Winter` Mode** + `[Test MIU SPORT/WINTER]`, **`3x–5x` Comfort Blinkers**, and **Toggleable `No-ICM` Clean Delete**.
  - **`5-ISK` (`32-bit IDE + 48-bit ISK`) Multi-Car Key Pairing (`ISK_VAULT`):** Auto-indexes `/GUNKYstuff/ISK_VAULT/known_isks.json` and SD `93LC66A` backups so up to 4 keys from your other Saabs pair into M16C flash slots `#2..#5` while leaving stock 512-byte **`93LC66A` and `Key #1` 100% untouched**.
- **`16_ACC` (`12758248CA` — 2-Stage Coolant-Driven `ACC Start` in `°F / °C`):**
  - Overrides stock ambient curves once engine runs (`> 900 RPM` + `VBAT >= 12.0 V`): Stage 1 cold-start climate/fan/airflow/defog + **SRS-aware heated seats** → Stage 2 **`70–200 °F` / `20–95 °C` `$23A3` coolant trigger** to warmup climate + **`10–100%` anti-pinch `CPID 0x01` window roll-down** with dual `02 AE 00` release + **physical ACC faceplate touch-to-cancel**.
- **`05_REC` (`12772126AE`) & `04_UEC` (`12783250BE`):**
  - **`05_REC`:** `3x` CHMSL/`ESS` brake strobe (`0xFE54` gap blanking), **3-Mode Smart LED** (`Halogen Stock` • `Smart LED` • `Full LED`), and RMS battery/relay saver.
  - **`04_UEC`:** `< 28 mph` cornering fogs, **3-Mode Smart LED**, and DRL/night low-beam bulb-saver.
- **`02_TCM` (`55560820AA` / `55560822AA`):** `64 KB` CAL-only (`0x070000..0x07FFFF`) `AW55-50SN` editor, `OEM+` presets, `$AE` adaptation reset, live ATF temp, and rigid 360° 3D surface viewer.
- **MY-Filtered `BCM & Doors` (`0x242` + `0x243/0x248/0x24A/0x24B`) & `SDM` (`0x250`) Airbag `Ohms`:** Model-year filtered body/door module options + live `SDM` (`0x250`) squib resistance (`~1.8–3.6 Ω` nominal, `> 4.5 Ω` open/clockspring, `< 1.3 Ω` short) and `B0051`-gated non-crash SRS light clear.

### B. `app1` (`0x650000`) — Standalone Open-Source Arcade & Full Porter Credits
*(`firmware/GunkArcade_GPL` — `GPL-2.0-or-later`, **0 bytes** of Saab diagnostic/flasher/`GunkDong` code linked into `app1`, 2-finger `FT6336` multi-touch + on-device `[Credits & Open-Source Licenses]` viewer)*

1. **`Freedoom` (`BSD-3-Clause` WADs + `GPL-2.0` `ESP-DOOM` Engine):** Ready-to-play `freedoom1.wad` & `freedoom2.wad` (`GunkDiag_Freedoom_SD_Pack.zip` from [`Freedoom v0.13.0`](https://freedoom.github.io/download.html)), crediting **id Software**, **Simon Howard** ([`Chocolate Doom`](https://github.com/chocolate-doom/chocolate-doom)), **ozkl** ([`doomgeneric`](https://github.com/ozkl/doomgeneric)), and **Rear Labs (`rear16`)** ([`ESP-DOOM`](https://github.com/rear16/ESP-DOOM)).
2. **`OpenLara (.PHD Engine)` (`BSD-2-Clause`):** Crediting **Timur "XProger" Gagiev** ([`OpenLara`](https://github.com/XProger/OpenLara/releases)) and **alexkid77** (ESP32-P4 RGB565 rasterizer adaptation); drop user-owned 1996 `.PHD` data ([Steam](https://store.steampowered.com/app/224960/Tomb_Raider_I_1996/) / [GOG](https://www.gog.com/en/game/tomb_raider_123)) into `/GUNKYstuff/TOMB/DATA/`.
3. **`CubeBoy (8-Bit Handheld)` (`GPL-2.0` `gnuboy`):** Crediting **Laguna & Gilgamesh**, **Damian M Gryski**, **rofl0r** ([`gnuboy`](https://github.com/rofl0r/gnuboy)), and **ducalex** ([`Retro-Go`](https://github.com/ducalex/retro-go)); play free community ROMs from [**gbdev Homebrew Hub**](https://hh.gbdev.io/).
4. **`Gunk City 3D` (`MIT`):** Crediting **Yousuf Amanuel** (3D software city engine) with 60 FPS ESP32-P4 touch adaptation.
- Full license texts: [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md) & [`LICENSES/`](LICENSES/) (`GPL-2.0.txt`, `BSD-2-Clause.txt`, `BSD-3-Clause.txt`, `MIT.txt`).

---

## 4. `GunkDiag™` — Commercial `Garage & Indie Shop Handheld Edition`

Alongside the open-source DIY firmware in this repository, **Sanderson Tech LLC** offers the turnkey **`GunkDiag™ — Garage & Indie Shop Handheld Edition`** built for Saab specialists, independent repair shops, and mobile automotive locksmiths:

1. **OBD2-Port `CIM` Virginization & Remanufacturing With Zero Disassembly:** Reset, virginize, and remarry donor `2003–2011` `9-3` `CIM` modules directly through the OBD2 port—no pulling the steering wheel, no opening the CIM housing, and no desoldering or clipping the `93LC66A` EEPROM.
2. **Unlimited-Car Standalone Offline Security Access:** Built-in standalone offline security access directly on the handheld for unlimited vehicles—no laptop, no internet connection, and no online GlobalTIS / TIS2Web security approval required.

---

## 5. Companion `GunkDong` Clickable DIY Bill of Materials (Amazon, DigiKey & Mouser)

| Ref | Qty | Component & Specification | Circuit Role | Clickable Supplier Links (Amazon / DigiKey / Mouser) |
| :--- | :---: | :--- | :--- | :--- |
| **`U1`** | 1 | **`ESP32-C6 SuperMini`** *(or `ESP32-C6-DevKitM-1`)* | Dual `TWAI0` + `TWAI1` + `UART1` + USB-C CDC + BLE 5.0 MCU | [Amazon Search](https://www.amazon.com/s?k=ESP32-C6+SuperMini) • [DigiKey (`ESP32-C6-DEVKITM-1`)](https://www.digikey.com/en/products/result?keywords=ESP32-C6-DEVKITM-1) • [Mouser](https://www.mouser.com/c/?q=ESP32-C6-DEVKITM-1) |
| **`D1, D2`** | 2 | **`1N5822`** (`3 A, 40 V` Schottky Barrier Diode) | `D1`: OBD Pin 16 `+12 V` input; `D2`: `5 V` buck->`VBUS` OR-ing | [Amazon](https://www.amazon.com/s?k=1N5822+Schottky+Diode) • [DigiKey (`1N5822`)](https://www.digikey.com/en/products/result?keywords=1N5822) • [Mouser](https://www.mouser.com/c/?q=1N5822) |
| **`D3, D4`** | 2 | **`1N4007`** (`1 A, 1000 V` Rectifier Diode) | Reverse-blocking diodes feeding `510 Ω 1/2W` K-Line Pin 7/8 pull-ups | [Amazon](https://www.amazon.com/s?k=1N4007+diode) • [DigiKey (`1N4007`)](https://www.digikey.com/en/products/result?keywords=1N4007) • [Mouser](https://www.mouser.com/c/?q=1N4007) |
| **`PSU1`** | 1 | **`MP1584EN` `5 V 3 A` Buck** *(or `OKI-78SR-5/1.5-W36-C`)* | Powers `GunkDiag` ESP32-P4 handheld directly from OBD `+12 V` | [Amazon (`B01MQGMOKI`)](https://www.amazon.com/dp/B01MQGMOKI) • [Amazon (`B0B779ZYN1`)](https://www.amazon.com/dp/B0B779ZYN1) • [DigiKey (`OKI-78SR-5/1.5-W36-C`)](https://www.digikey.com/en/products/detail/murata-power-solutions-inc/OKI-78SR-5-1-5-W36-C/2259781) |
| **`SW1`** | 1 | **Mini `SPDT` `5 V` Isolation Switch** | Isolates `5 V` buck output (`HANDHELD` vs `PC` laptop USB-C) | [Amazon](https://www.amazon.com/s?k=mini+SPDT+slide+switch) • [DigiKey](https://www.digikey.com/en/products/result?keywords=SPDT+slide+switch+through+hole) • [Mouser](https://www.mouser.com/c/?q=SPDT+slide+switch) |
| **`U2`** | 1 | **`SN65HVD230` (`VP230`)** `3.3 V` HS-CAN Transceiver | `TWAI0` `500 kbps` P-Bus (**remove `R2` `120 Ω`!**) → OBD Pins 6 & 14 | [Amazon (`B00KM6XMXO`)](https://www.amazon.com/dp/B00KM6XMXO) • [DigiKey (`SN65HVD230DR`)](https://www.digikey.com/en/products/result?keywords=SN65HVD230DR) • [Mouser (`SN65HVD230DR`)](https://www.mouser.com/c/?q=SN65HVD230DR) |
| **`U3`** | 1 | **`TH8056KDC`** *(or `NCV7356`)* `SOIC-8` SW-CAN IC | `TWAI1` `33.3k / 83.3k` SW-CAN I-Bus + `12 V` HVWU → OBD Pin 1 | [DigiKey (`2403135` / `TH8056KDC`)](https://www.digikey.com/en/products/result?keywords=2403135) • [Mouser (`TH8056` / `NCV7356`)](https://www.mouser.com/c/?q=NCV7356) |
| **`U4, U5`** | 2 | **`TLIN1027DRQ1`** *(or `L9637D`)* + **`SOIC-8` Adapter** | **2x Isolated K-Line ICs:** `U4` = OBD Pin 7, `U5` = Saab Pin 8 | [DigiKey `TLIN1027DRQ1` (`13563009`)](https://www.digikey.com/en/products/result?keywords=13563009) • [DigiKey `L9637D` (`1663478`)](https://www.digikey.com/en/products/result?keywords=1663478) • [Mouser](https://www.mouser.com/c/?q=TLIN1027DRQ1) • [Amazon `SOIC-8` Adapter (`B0716TB6X3`)](https://www.amazon.com/dp/B0716TB6X3) |
| **`R_KIT`** | Set | **`1/2 W` YAGEO Metal-Film Resistors** (`220k`, `15k`, `510Ω`, `4.7k`, `6.49k`) | `220k/15k` `GPIO0` `VBAT`; `2x 510 Ω 1/2W` K-Line; `4.7k` `RXD`; `6.49k` `LOAD` | [DigiKey (`YAGEO 1/2W`)](https://www.digikey.com/en/products/result?keywords=YAGEO+MFR-50FTF52) • [Mouser (`YAGEO 1/2W`)](https://www.mouser.com/c/?q=YAGEO+1%2F2W+metal+film) • [Amazon (`1/2W` Kit)](https://www.amazon.com/s?k=1%2F2W+1%25+metal+film+resistor+kit) |
| **`J1`** | 1 | **`J1962M` OBD-II 16-Pin Male Plug & Shell** | Vehicle OBD-II connector (Pins `1, 4, 5, 6, 7, 8, 14, 16`) | [Amazon (`J1962M` 16-Pin Male)](https://www.amazon.com/s?k=OBD2+16+pin+male+connector+shell) • [DigiKey](https://www.digikey.com/en/products/result?keywords=J1962+OBD+male) • [Mouser](https://www.mouser.com/c/?q=OBD-II+J1962+male) |

---

## 6. Dual-Partition (`app0` + `app1`) Build & Flash Instructions (`Waveshare ESP32-P4 3.5"`)

```powershell
# 1. Compile app0 (DIY Saab Diagnostics @ 0x10000 — zero game code linked in):
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkDiag

# 2. Compile app1 (Standalone Open-Source Arcade @ 0x650000 — zero diagnostic code linked in):
arduino-cli compile --fqbn esp32:esp32:esp32p4:FlashSize=16M,PartitionScheme=custom,PSRAM=enabled,ChipVariant=postv3,CDCOnBoot=default firmware/GunkArcade_GPL

# 3. Flash prebuilt app0 + app1 over CH343 UART-C (preserving nvs @ 0x9000, spiffs @ 0xc90000 & sec_nvs @ 0xfe0000):
esptool --chip esp32p4 --port COM28 --baud 460800 --before default-reset --after hard-reset write-flash -z --flash-mode keep --flash-freq keep --flash-size keep 0x10000 dist/gunkdiag_p4_ws35_public_app0_0x10000.bin 0x650000 dist/gunkarcade_p4_ws35_public_app1_0x650000.bin
```

---

## 7. Legal, Pre-Car Testing, Safety Disclaimers & Trademark Non-Affiliation

- **Pre-Car Re-Testing Notice (`v2.4.6-pretest`):** `v2.4.6-pretest` passed offline disassembly, permanent-bootloader address whitelisting (`verifyNoBootloaderOverlap`), 3-stage stock-first + runtime `B1000` CRC proofs, and **22/22 `--selftest` checks**, and **still requires live in-vehicle re-testing** before daily-driver reliance.
- **Licenses:** `app0` (`firmware/GunkDiag`) is licensed under **[`PolyForm Noncommercial License 1.0.0`](LICENSE.md)**; `app1` (`firmware/GunkArcade_GPL`) is licensed under **[`GPL-2.0-or-later`](LICENSES/GPL-2.0.txt)** (see **[`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)**); hardware documentation is licensed under **[`CC BY-NC-SA 4.0`](LICENSE.md)**.
- **"AS IS" No-Warranty & Automotive Safety Disclaimer:** Software, firmware patches, schematics, and documentation are provided strictly **"AS IS" without warranty of any kind**. Modifying ECU/CIM/TCM/ACC/UEC/REC/BCM firmware or coding, actuating windows/relays, altering exterior lighting/brake strobes, or servicing SRS/Airbag systems carries inherent risk of vehicle immobilization, component damage, or personal injury; users assume all responsibility for off-road/local-law compliance, pinch/visibility safety, regulated `12.5–14.2 V` battery maintainer support, wired USB-C flashing, and saving full EEPROM/flash backups first.
- **Dual K-Line Hardware Warning:** Never plug a single-transceiver bridged `Pin 7 + Pin 8` K-Line adapter into Dodge / Plymouth / Chrysler / Mopar vehicles (which carry switched power/SCI on Pin 8); use `GunkDong`'s two isolated K-Line transceivers (`U4` Pin 7 + `U5` Pin 8) for safe universal use.
- **Trademark Non-Affiliation Notice:** Independent aftermarket diagnostic and research project compatible with 1998–2011 Saab vehicles. Not affiliated with, sponsored by, or endorsed by Saab AB, Scania CV AB, Hedin Parts & Logistics, or General Motors.

---

## A Quick Note From My Workbench / Support 3AM Projects

Every dual-CAN host driver, bootloader guard, touch cockpit UI, and late-night Saab module patch in **GunkDiag** was built after hours at the workbench—usually well past 3 AM with the shop rabbit supervising. If `GunkDiag`, `GunkDong`, or `GunkDongleStudio` helped keep your Saab on the road or inspired your own DIY handheld build, consider supporting more 3 AM projects:

<p align="center">
  <a href="https://www.paypal.com/donate/?business=KK8LANY5RT7ZC&no_recurring=0&item_name=to+support+more+3AM+projects&currency_code=USD">
    <img src="https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white" alt="Donate via PayPal to support more 3AM projects" />
  </a>
</p>

<p align="center">
  <img src="assets/bench-and-bun-collage.jpg" alt="Late-night PCB hardware mods, Saab board experiments, and shop supervisor rabbit" width="580" />
  <br />
  <sub><em>Late-night bench prototypes, PCB/thermal mods &amp; the shop supervisor.</em></sub>
</p>

---

## Dual-MCU Flash Memory & Anti-Brick `BLKX` Staging Architecture

To eliminate the risk of a bumped USB-C cable or dropped Bluetooth LE packet interrupting an active ECU flash, the suite uses a dual-MCU **Stage-Verify-Commit** architecture across `GunkDong` (`ESP32-C6`, 4 MB NOR) and `GunkDiag` (`ESP32-P4`, 16 MB NOR):

### 4 MB `GunkDong` (`ESP32-C6`) Custom Partition Layout

| Partition | Type / Subtype | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` / `nvs` | `0x009000` | `20 KB` (`0x005000`) | Persistent BLE pairing bond, LED theme & calibration settings |
| `otadata` | `data` / `ota` | `0x00E000` | `8 KB` (`0x002000`) | Bootloader slot selection metadata |
| `app0` | `app` / `ota_0` | `0x010000` | `1.69 MB` (`0x1B0000`) | `GunkDong` v2.4.8+ Hardware ISO-TP (`STmin` & `P3_client` paced) + autonomous `BLKX` engine |
| `blkx_stage` | `data` / `0x99` | `0x1C0000` | `2.19 MB` (`0x230000`) | On-dongle NOR staging vault for complete `GDJ2` scripts, RAM flash drivers & `.gbf` payloads |
| `blkx_meta` | `data` / `0x9A` | `0x3F0000` | `64 KB` (`0x010000`) | Crash-safe `BLKX` commit journal, SHA-256 digest & autonomous progress state |

### 16 MB `GunkDiag` (`ESP32-P4`) Custom Partition Layout

| Partition | Type / Subtype | Offset | Size | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| `nvs` | `data` / `nvs` | `0x009000` | `20 KB` (`0x005000`) | UI preferences, dongle pairing & handheld configuration |
| `otadata` | `data` / `ota` | `0x00E000` | `8 KB` (`0x002000`) | Dual-slot boot selector (`GunkDiag` <-> `GunkArcade_GPL`) |
| `app0` | `app` / `ota_0` | `0x010000` | `6.25 MB` (`0x640000`) | Main `GunkDiag` handheld diagnostic, `Offline GunkSPS` & Virtual TIS firmware |
| `app1` | `app` / `ota_1` | `0x650000` | `6.25 MB` (`0x640000`) | Companion `GunkArcade_GPL` slot |
| `spiffs` | `data` / `spiffs` | `0xC90000` | `3.31 MB` (`0x350000`) | Unique `512 B` `93LC66A` EEPROM backup vault & `/flash_flight.log` crash recorder |
| `sec_nvs` | `data` / `nvs` | `0xFE0000` | `64 KB` (`0x010000`) | User-imported offline `$27` security table cache (auto-loaded on cold boot) |
| `coredump` | `data` / `coredump` | `0xFF0000` | `64 KB` (`0x010000`) | Post-mortem panic & backtrace storage |

### Pre-Flash SHA-256 Staging & Autonomous `+12 V` CAN Execution Flow

1. **Pre-CAN NOR Staging (`GDJ2`):** Before transmitting a single diagnostic session command on CAN, the host (`GunkDiag`, `GunkDongleStudio`, or `Gunk68K`) streams the entire 32-bit `GDJ2` job image (`MOD749` RAM driver + target `.gbf` calibration) into `GunkDong`'s `2.19 MB` `blkx_stage` partition (`480 B` chunks over an 8-chunk BLE 5.0 sliding window or `1024 B` chunks over USB-C).
2. **Cryptographic & Vehicle Pre-Flight Gate:** `GunkDong` verifies both the streaming **IEEE CRC-32** and **SHA-256** digest across `blkx_stage`, confirms live OBD **`VBAT >= 10.70 V`** and **`RPM == 0`**, and completes the GMLAN **`$27` SecurityAccess** challenge-response (including automatic `10.5 s` keepalive recovery on `NRC 0x37` and zero-key abort protection) **before** arming flash erase.
3. **Autonomous `+12 V` Completion:** Once `GDJ_OP_COMMIT_POINT` is recorded in `blkx_meta` and `$34` flash erase begins (tracking multi-frame `NRC 0x78` `ResponsePending` windows up to `45 s`), `GunkDong` streams every `$36` block directly from internal NOR flash on vehicle OBD `+12 V` power, verifies Stage-C **`$A2 == 0xE2 0x00`** (3-bank MCRF4XX checksums), and transmits `3x` functional `0x101` `[FE 01 20 ...]` ReturnToNormal frames autonomously even if BLE or USB disconnects mid-flash.

---

## Standalone `Gunk68K` Tech 2 VM, Automatic Offline SAS & Offline `GunkSPS`

- **Non-Destructive `32 MB` `tech2.bin` Working Clone & `.cow` Overlay:** Importing a user-supplied `32 MB` (`33,554,432 B`) PCMCIA `tech2.bin` validates its header/reset vectors and creates a dedicated working copy (`%LOCALAPPDATA%\GunkSuite\tech2\gunk_tech2_work.bin` backed by a 4 KB Copy-on-Write `.cow` delta on Windows, or `/tech2/gunk_tech2_work.bin` on the ESP32-P4 handheld SD card). Your original master `tech2.bin` is never modified, and card overlays can be reset in under `1 ms`.
- **1-Click `Gunk68K` Launch & Link Handoff:** Click **`[ Launch Gunk68K Tech 2 ]`** in `GunkDongleStudio` to pause Studio's COM/BLE polling, attach `Gunk68K.exe` (`320x240` scaled VFD with Saab Green / Amber / Nordic Blue palettes, mouse + keyboard Tech 2 keypad, and dual-color Amber `TX` / Emerald `RX` `P`/`I`/`K` bus indicators) directly to `GunkDong`, and automatically resume Studio's connection when `Gunk68K.exe` closes.
- **Zero-Click Automatic Offline Security Access (SAS):** The shared C++ **In-Process Virtual TIS Engine** (`gunk_virtual_tis`) hooks the emulated RS-232 (`MC68332` QSM SCI) TIS channel and `0x00FE0000` PCMCIA SAS sector on the working card overlay. Whenever `GunkDong` observes a live vehicle VIN (`$1A 0x90`) with ignition `ON` or Tech 2 requests TIS Security Access, the offline `POST_AUTH` SAS grant is solved and populated in milliseconds without external TIS servers.
- **Offline `GunkSPS` (Windows & ESP32-P4 Handheld):** Replaces online TIS/GlobalTIS programming across P-Bus (`03_CIM`, `01_ECM`, `02_TCM`, `09_ESP`) and I-Bus (`04_UEC`, `05_REC`, `06_BCM`, `08_MIU`, `16_ACC`, `10_ICM`):
  1. **Gather (`Request Info`):** Reads live VIN (`$1A 0x90`) and module `$1A` Hardware/Software/Calibration IDs (`0xCB`, `0xC1`, `0xC2`, `0xCC`) plus dual `$1A 0x45` / `$1A 0x10` ignition-key verification.
  2. **Cross-Flash Shield & Calibration Choice:** Enforces strict hardware compatibility (allowing `2006-2009` `12803037`/`12803038` -> `12842079AA` while hard-blocking `2003-2005` pre-facelift CIMs and `2010+` `12821667BA` downgrades) and lets you choose **`[1] Latest Factory Stock .gbf`** or **`[2] Gunk Enhanced .gbf`** (staged feature options + recomputed 3-bank MCRF4XX CRCs).
  3. **Direct `BLKX` Hardware Flash Handoff:** Pauses 68K bus polling, captures a validated `512 B` `93LC66A` EEPROM backup (`03_CIM`), stages the job into `GunkDong`'s `4 MB` `blkx_stage` partition, executes autonomous hardware flashing, sweeps transient post-flash U-codes, and returns `"Programming Complete"` cleanly.

---

## Upcoming Android & iOS Mobile Companion Integration

Native **Android** and **iOS (`CoreBluetooth`)** BLE 5.0 mobile companion apps are in active development on top of the same portable C++ Virtual TIS / `GunkSPS` core and `GunkDong`'s `4 MB` `blkx_stage` autonomous wireless staging engine—bringing live gauges, DTC sweeps, `93LC66A` EEPROM backups, and cable-free anti-brick module updates directly to phones and tablets.

---

<!-- GUNKWORKS-V2411-PORTABLE-FOOTER-START -->
## Portable USB Mode (`portable_data\`), Dual-App `FullFlash_0x0.bin` (`app0` + `app1`) & `GunkSPS`

- **Zero-Registry Portable Mode & 1-Click `[ Make Portable (.zip) ]` Exporter (`DongleSuite93BLS.exe`):** Place a `portable_data\` folder next to `DongleSuite93BLS.exe` and `Gunk68K.exe` (or click **`[ Make Portable (.zip) ]`** in the suite header / run `DongleSuite93BLS.exe --make-portable <out.zip> [--clean-shareable]`) to keep `sps_cache\`, `tech2\gunk_tech2_work.bin` (+ `.cow` overlay), `vault\`, `backups\`, and `firmware\` self-contained on a USB drive instead of `%LOCALAPPDATA%\GunkSuite\`. You can export either a **Personal Full Portable USB** bundle or a **Clean Shareable Portable** `.zip` containing zero OEM ROMs or vault files.
- **Out-of-the-Box Dual-App `GunkDiag_v2.4.11_FullFlash_0x0.bin` (`app0` + `app1` Merged):** Every `GunkDiag` full-flash image (`> 9.4 MB`) merges both **`0x10000` `GunkDiag.ino.bin` (`ota_0` diagnostic & `GunkSPS` suite)** and **`0x650000` `GunkArcade_GPL.ino.bin` (`ota_1` open-source Arcade partition)** with NVS-authoritative cross-partition boot handoff and automatic bootloader rollback cancellation, so Game Hub titles launch out of the box after a single `0x0` flash.
- **`GunkSPS` (`Gunk Standalone Programming System`) & Trademark Non-Affiliation Notice:** **`GunkSPS`** stands for **Gunk Standalone Programming System**. *Independent clean-room aftermarket diagnostic and programming research project; not affiliated with, sponsored by, or endorsed by Saab AB, NEVS, Hedin Mobility Group, General Motors, Cadillac, Opel Automobile GmbH, Vauxhall, Vetronix, or Bosch. Saab, Cadillac, BLS, Opel, Vauxhall, Tech 2, TIS2000, GlobalTIS, and GMLAN are trademarks of their respective owners, referenced solely to describe vehicle and protocol compatibility.*
<!-- GUNKWORKS-V2411-PORTABLE-FOOTER-END -->

<!-- GUNK_V300_RELEASE_SECTION -->
---

## What's New in `v3.0.0` (`v3.0.0-pretest`) — Commercial Shop-Mechanic UX, Forensic Airbag/SRS Overhaul & 7-ECU Vehicle Bench Verification

### 1. Mechanic-First Interface, ICM2 Visual Uniformity & Silent Background `GunkSPS`
- **Shop-Mechanic Terminology Across Handheld & Windows Suite:** Every menu row, status card, progress step, and wizard prompt in `GunkDiag` (`ESP32-P4`) and `DongleSuite93BLS.exe` (`Windows x64`) now uses clear automotive shop language (`Steering Lock & Keys (CIM)`, `Front Fusebox & Lights (UEC)`, `Rear Fusebox & Lights (REC)`, `Climate & Heated Seats (ACC)`, `Body & Locks (BCM)`, `Driver & Passenger Doors`, `Gauge Cluster (MIU)`, `Airbag & Seatbelt SRS`) with an optional **`Technical Hex View: OFF / ON`** developer toggle in System Info / Top Bar.
- **Unified `Module Upgrades & Options` + Silent Background `GunkSPS`:** The standalone SPS menu item has been retired into the background Virtual TIS service—automatically powering `Tech 2 (Gunk68K)` SPS sessions and giving direct **`Install Custom Upgrade`**, **`Change Module Settings`**, and **`Restore Factory Stock Software`** actions inside each module screen with full Cross-Flash Shield hardware verification.
- **ICM2 Theme & Header Grid Uniformity:** Dynamic top-right HUD title clipping (`USB` / `BT + 4 RSSI bars` + auto-hiding `Battery + 4 bars` + dual-color Amber `TX` / Emerald `RX` `P`/`I`/`K` squares) and theme-matched ICM2 status banners prevent text overlap across every submenu and step wizard.

### 2. Forensic Airbag & Seatbelt SRS (`SDM`) Overhaul & Hard Pyrotechnic Safety Interlock
- **True GMW3110 SW-CAN SRS Diagnostics:** Automatic `160 ms` `12 V` High-Voltage Wake-Up (`HVWU`) into `33.333 kbps` SW-CAN Normal mode, dual-path fault readout capturing **both `0x550` UUDT frames and `0x650` ISO-TP frames**, primary **GMW3110 Service `$04` (`ClearDiagnosticInformation` -> `0x44`)** airbag-light reset with automatic post-clear re-verification, and live Ohm readings across all 10 squib/pretensioner deployment loops + buckle/occupancy switches (`GOOD`, `OPEN — Check Under-Seat Yellow Plug / Clockspring`, `SHORTED`, `Not Equipped`).
- **Hard Compile-Time & Runtime Pyrotechnic Interlock:** Actuation, routine, security, and programming services (`$AE`, `$31`, `$30`, `$2E`, `$3B`, `$34`, `$36`, `$A5`, `$27`) are permanently blocked on `SDM` (`0x250`) across `GunkDong` (`ESP32-C6`), `GunkDiag` (`ESP32-P4`), and `DongleSuite93BLS.exe`.

### 3. Universal `2.19 MB` `blkx_stage` (`GDJ2`) USB-C + BLE 5.0 Staging & 7-ECU 1:1 Virtual Saab 9-3 Verification
- **Zero-Reset `DTR=1, RTS=0` & `64 * N` USB ZLP Hardening:** Verified across 20x COM open/close handoffs with strictly monotonic `ESP32-C6` uptime (`0` resets), 500x exact `64/128/256/512/1024`-byte COBS USB bulk boundary frames (`0` stalls/CRC errors), and `2.19 MB` `blkx_stage` on-chip CRC-32 + SHA-256 staging over **both wired USB-C (`1024 B` chunks) and wireless BLE 5.0 (`480 B` 8-chunk window)**.
- **7-ECU Stateful 1:1 Virtual Saab 9-3 Bench + Live Dual-Silicon (`COM23` + `COM28`) Proof:** Proven end-to-end against stateful virtual `03_CIM` (M16C + `MOD749` + `512 B` `93LC66A`), `04_UEC` (`0xFF00 -> 0x034F` fallback), `05_REC`, `16_ACC` (`~245 KB` with simulated **40% mid-flash USB cord yank** and **60% mid-flash BLE drop** completing autonomously on `+12 V`), `06_BCM` & `DDM/PDM`, `08_MIU` (odometer EEPROM write-protected), and `SDM` Airbag/SRS, plus live physical `ESP32-C6` + `ESP32-P4` hardware endurance testing.
