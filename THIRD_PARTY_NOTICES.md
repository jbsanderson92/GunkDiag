# Third-Party Open-Source Notices & Dual-Partition License Architecture

`GunkDiag` uses a **16 MB dual-application partition architecture** so that non-commercial diagnostic firmware (`ota_0`) and standalone `GPL-2.0` game emulators (`ota_1`) remain strictly separate executables that do not link together or share address space:

| Flash Partition | Offset | Size | Sketch / Binary | License | Contents |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`app0` (`ota_0`)** | `0x010000` | `6.25 MB` | [`firmware/GunkDiag/`](firmware/GunkDiag/) | `PolyForm-Noncommercial-1.0.0` | `GunkDiag` Saab Matte UI, `GunkDong` USB-C Host, OBD-II / GMLAN / K-Line Diagnostics, Flasher, TCM, CIM, WIS, `espTECH 32`, and BSD-2-Clause `OpenLara` |
| **`app1` (`ota_1`)** | `0x650000` | `6.25 MB` | [`firmware/GunkArcade_GPL/`](firmware/GunkArcade_GPL/) | `GPL-2.0-or-later` | Standalone `GunkArcade_GPL` executable hosting `ESP-DOOM` (`doomgeneric`) and `CubeBoy` (`gnuboy`) with **zero** Saab diagnostic or `GunkDong` code linked in |

Both `ota_0` and `ota_1` call `esp_ota_mark_app_valid_cancel_rollback()` on startup and switch cleanly via `esp_ota_set_boot_partition()` + `esp_restart()` using an NVS boot handoff key (`"gd_handoff"`). Full source code for `GunkArcade_GPL` (`ota_1`) is provided under `GPL-2.0-or-later` in [`firmware/GunkArcade_GPL/`](firmware/GunkArcade_GPL/).

---

## Third-Party Libraries Used in `ota_0` (`firmware/GunkDiag`)

1. **LovyanGFX** — `BSD-2-Clause` (Copyright (c) lovyan03)
2. **ArduinoJson** — `MIT` (Copyright (c) Benoit Blanchon)
3. **Musashi MC68000 Core (`src/musashi`)** — `MIT` (Copyright (c) Karl Stenerud)
4. **OpenLara / ESP-LARA** — `BSD-2-Clause` (Copyright (c) Timur Gagiev / XProger; user supplies retail Tomb Raider I data files on MicroSD `/tomb/`)

---

## Third-Party Libraries Used in `ota_1` (`firmware/GunkArcade_GPL`)

1. **gnuboy (`CubeBoy` core, `firmware/GunkArcade_GPL/src/gnuboy`)** — `GPL-2.0-or-later` (Copyright (c) Laguna & Gilgamesh / rofl0r / retro-go contributors; user supplies legally owned `.gb` / `.gbc` ROMs on MicroSD `/roms/`)
2. **doomgeneric / Chocolate Doom (`ESP-DOOM`)** — `GPL-2.0-or-later` (Copyright (c) id Software, Simon Howard, ozkl; user supplies `.wad` files on MicroSD `/doom/`)
3. **LovyanGFX** — `BSD-2-Clause` (`GPL-2.0`-compatible display & touch abstraction)

> **Zero ROM / WAD / OEM Binary Distribution:** Neither `ota_0`, `ota_1`, nor `sdcard_template/` contains any copyrighted game ROMs, WAD files, BIOS files, or OEM automotive firmware binaries.
