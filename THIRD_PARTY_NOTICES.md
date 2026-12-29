# Third-Party Open-Source Notices & Dual-Partition License Architecture

`GunkDiag` uses a **16 MB dual-application partition architecture** so that non-commercial Saab diagnostic firmware (`app0` / `ota_0`) and standalone open-source arcade ports (`app1` / `ota_1`) remain strictly separate executables that never link together or share address space:

| Flash Partition | Offset | Size | Sketch / Binary | License | Contents |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`app0` (`ota_0`)** | `0x010000` | `6.25 MB` | [`firmware/GunkDiag/`](firmware/GunkDiag/) | `PolyForm-Noncommercial-1.0.0` | `GunkDiag` Saab Diagnostics UI, `GunkDong` Wired USB-C OTG Host + BLE Client, 1998–2011 Dual-CAN + Pin 7/8 K-Line 18-ECU DTCs, `SDM` (`0x250`) Airbag Squib `Ω` & Non-Crash SRS Clear, `Gunk Modules` + `<1s` `$3B F7` `Extra Factory Options`, and `AW55` `OEM+` TCM Flasher (**zero** game code linked into `app0`) |
| **`app1` (`ota_1`)** | `0x650000` | `6.25 MB` | [`firmware/GunkArcade_GPL/`](firmware/GunkArcade_GPL/) | `GPL-2.0-or-later` | Standalone `GunkArcade_GPL` executable hosting **`Freedoom`** (`doomgeneric` / `ESP-DOOM`), **`OpenLara (.PHD Engine)`** (`ESP-LARA`), **`CubeBoy (8-Bit Handheld)`** (`gnuboy`), and **`Gunk City 3D`** (**zero** Saab diagnostic, flasher, or `GunkDong` code linked into `app1`) |

Both `app0` and `app1` call `esp_ota_mark_app_valid_cancel_rollback()` on startup and switch cleanly via `esp_ota_set_boot_partition()` + `esp_restart()` using an NVS boot handoff key (`"gd_handoff"`).

See **[`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md)** and verbatim license texts in **[`LICENSES/`](LICENSES/)** (`GPL-2.0.txt`, `BSD-2-Clause.txt`, `BSD-3-Clause.txt`, `MIT.txt`) for complete upstream and ESP32 porter attributions.

> **Zero ROM / Proprietary WAD / OEM Binary Distribution:** Neither `app0` nor `app1` embeds or distributes any copyrighted OEM automotive `.gbf`/`.utl`/`.bin` binaries, GM `$27` lookup tables, BIOS files, or commercial game ROMs. Official `BSD-3-Clause` `Freedoom` (`freedoom1.wad` / `freedoom2.wad`) data is distributed separately in the `GunkDiag_Freedoom_SD_Pack.zip` release archive with `FREEDOOM_COPYING.txt`.
