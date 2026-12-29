# Third-Party Open-Source Credits & Licenses (`GunkDiag` & `GunkArcade_GPL`)

`GunkDiag` uses a strict **dual-partition (`app0` / `app1`) executable architecture** on 16 MB ESP32-P4 flash:

- **`app0` (`ota_0` @ `0x10000` — `firmware/GunkDiag`):** Clean-room Saab diagnostic, Zero-DTC firmware installer, `<1s` `$3B F7` Extra Factory Options tuner, `SDM` (`0x250`) Airbag Squib `Ω` reader, and `AW55` `OEM+` TCM editor. **Zero game engine code is compiled or linked into `app0`.**
- **`app1` (`ota_1` @ `0x650000` — `firmware/GunkArcade_GPL`):** Standalone open-source Arcade executable (`SPDX-License-Identifier: GPL-2.0-or-later`), communicating with `app0` solely through a reboot NVS handoff key (`gd_handoff`). **Zero Saab diagnostic, flasher, security, or GunkDongle code is compiled or linked into `app1`.**

Full verbatim license texts are provided in [`LICENSES/`](LICENSES/):
- [`LICENSES/GPL-2.0.txt`](LICENSES/GPL-2.0.txt) — GNU General Public License, Version 2
- [`LICENSES/BSD-3-Clause.txt`](LICENSES/BSD-3-Clause.txt) — 3-Clause BSD License (`Freedoom` Phase 1 & Phase 2 WADs)
- [`LICENSES/BSD-2-Clause.txt`](LICENSES/BSD-2-Clause.txt) — 2-Clause BSD License (`OpenLara` & `LovyanGFX`)
- [`LICENSES/MIT.txt`](LICENSES/MIT.txt) — MIT License (`Gunk City 3D` core)

---

## 1. `Freedoom` (`freedoom1.wad` & `freedoom2.wad`) — `BSD-3-Clause`
- **Upstream Authors:** Copyright (c) 2001–2024 **Contributors to the Freedoom project** (`https://freedoom.github.io/`).
- **License:** `BSD-3-Clause` (see [`LICENSES/BSD-3-Clause.txt`](LICENSES/BSD-3-Clause.txt) and `FREEDOOM_COPYING.txt` inside `GunkDiag_Freedoom_SD_Pack.zip`).

## 2. `Freedoom` Engine (`ESP-DOOM` in `app1`) — `GPL-2.0-or-later`
- **Original Doom Engine:** Copyright (c) 1993–1996 **id Software, Inc.**
- **Chocolate Doom Port:** Copyright (c) 2005–2014 **Simon Howard** (`fraggle / chocolate-doom`).
- **`doomgeneric` Portable Abstraction:** Copyright (c) **ozkl** (`https://github.com/ozkl/doomgeneric`).
- **ESP32 / Arduino Library Port (`ESP-DOOM`):** Copyright (c) **Rear Labs (`rear16`, `<rear-16@hotmail.com>`)**.
- **License:** `GPL-2.0-or-later` (see [`LICENSES/GPL-2.0.txt`](LICENSES/GPL-2.0.txt)).

## 3. `OpenLara (.PHD Engine)` (`ESP-LARA` in `app1`) — `BSD-2-Clause`
- **Upstream Engine (`OpenLara`):** Copyright (c) 2016–2023 **Timur "XProger" Gagiev** (`https://github.com/XProger/OpenLara`).
- **ESP32-P4 Software RGB565 Rasterizer Adaptation (`openlara_esp32p4`):** **alexkid77 / gamerGUNK** (`https://github.com/alexkid77`).
- **License:** `BSD-2-Clause` (see [`LICENSES/BSD-2-Clause.txt`](LICENSES/BSD-2-Clause.txt)). Requires user-supplied `.PHD` level data on MicroSD (`/GUNKYstuff/TOMB/DATA/`).

## 4. `CubeBoy (8-Bit Handheld)` (`gnuboy` in `app1`) — `GPL-2.0-only`
- **Original `gnuboy` Emulator Core:** Copyright (c) 2000–2001 **Laguna** and **Gilgamesh**.
- **`gnuboy` Maintainers & Contributors:** **Damian M Gryski**, **rofl0r** (`https://github.com/rofl0r/gnuboy`).
- **ESP32 Embedded Adaptation (`retro-go`):** Copyright (c) **ducalex / retro-go contributors** (`https://github.com/ducalex/retro-go`, commit `4ced120669750ca7228fd0414211430c1d923166`).
- **License:** `GPL-2.0-only` (see [`LICENSES/GPL-2.0.txt`](LICENSES/GPL-2.0.txt) and [`firmware/GunkArcade_GPL/src/gnuboy/CREDITS`](firmware/GunkArcade_GPL/src/gnuboy/CREDITS)).

## 5. `Gunk City 3D` (`app1`) — `MIT`
- **Upstream 3D Software City Engine:** Copyright (c) **Yousuf Amanuel**.
- **ESP32-P4 60 FPS Touch & RGB565 Adaptation:** Sanderson Tech LLC.
- **License:** `MIT` (see [`LICENSES/MIT.txt`](LICENSES/MIT.txt)).

## 6. Display, Compression & Platform Libraries (`app0` & `app1`)
- **`LovyanGFX`:** Copyright (c) **lovyan03** (`https://github.com/lovyan03/LovyanGFX`) — `BSD-2-Clause`.
- **`Arduino Core for ESP32` & `ESP-IDF`:** Copyright (c) **Espressif Systems (Shanghai) Co., Ltd.** — `Apache-2.0` / `LGPL-2.1`.
- **`mbedTLS` (SHA-256 verification):** Copyright (c) **The Mbed TLS Contributors** — `Apache-2.0`.

---

*Independent aftermarket diagnostic project compatible with 1998–2011 Saab vehicles. Not affiliated with, sponsored by, or endorsed by Saab AB, Scania CV AB, Hedin Parts & Logistics, or General Motors.*
