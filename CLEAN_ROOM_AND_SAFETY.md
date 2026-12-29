> [!CAUTION]
> **PRE-CAR VERIFICATION BUILD (v2.4.6) — LIVE IN-VEHICLE RE-TESTING STILL REQUIRED**  
> While offline Ghidra disassembly, hard bootloader-address whitelisting (`verifyNoBootloaderOverlap`), 3-stage Stock-First CRC verification, and automated bench `--selftest` (`14/14` suites) have passed, **live in-vehicle re-testing is still pending** before daily-driver reliance. Always connect a **`12.5–14.2 V` regulated battery maintainer**, use a **verified wired USB-C OTG cable** (Bluetooth flashing is hard-blocked), and save full **`93LC66A` / ECU backups** before flashing any vehicle module.

# Clean-Room Engineering, Anti-Brick Bootloader Whitelist & Dual-Partition Architecture (`GunkDiag` v2.4.6)

## 1. Hard Bootloader Address Whitelist (Fail-Closed Before `$28` / `$34`)

`GunkDiag` (`flasher_engine.cpp`, `gunk_v245_handheld.cpp`, `tcm_mod_standalone.cpp`) enforces `verifyNoBootloaderOverlap(ecuId, segAddr, segLen, mode)` in RAM **before** issuing GMLAN `$28` or `$34`:

- **`02_TCM` (`SH7055`):** `TCM Editor` allows **only** `0x070000..0x07FFFF` (`64 KB` CAL). Primary Bootloader `0x000000..0x00FFFF` is permanently hard-blocked in all modes.
- **`03_CIM` (`M16C/6N4`):** Allows `02_MOD749` upload strictly to volatile SRAM (`0x000400..0x002BFF`) and Application Flash strictly to `0x0D0000..0x0FBDFF`. Permanent Primary Boot Block `0x0FC000..0x0FFFFF` is hard-blocked.
- **`05_REC` & `04_UEC` (`NEC 78K0`):** Allows Application Flash `0x2900..0xEC5F` (and `0xF000..0xF7FF` for stock SPS CAL `.gbf`). Primary Bootloader `0x0000..0x28FF` and `0xF800..0xFFFF` are hard-blocked.
- **`16_ACC` (`MC9S12DG128`):** Allows only `.gbf` banked `PPAGE` windows (and `0x0FE0..0x0FEF` for `$3B F7` 16B options). Fixed boot/reset block `0xF000..0xFFFF` (`PPAGE 0x3F`) and protected EEPROM `0x080A..0x0BE6` are hard-blocked.

## 2. 3-Stage Stock-First Checksum Proof & Wired USB-C Lock

1. **Stage A (Stock Baseline CRC Proof):** Verifies factory checksums on the **unmodified stock `.gbf`** before patching a single byte.
2. **Stage B (Post-Patch Independent RAM Re-Verify & Wire `CRC-32`):** Re-verifies bootloader + runtime `B1000` checksums in RAM, matches `SHA-256` parity with `GunkDongleStudio`, and checks COBS + IEEE `CRC-32` on every USB-C OTG chunk.
3. **Stage C (Hardware `$A2` Gate):** Requires GMLAN `$A2` (`ReportProgrammingState == 0xE2 0x00`) from the ECU bootloader before `$20` reboot + `1,500 ms` neighbor `U2105..U2145` cleanup.
4. **Wired USB-C OTG Only + Auto `93LC66A` Backup:** Connecting `GunkDong` over USB-C OTG immediately preempts BLE (`USB` top-bar badge). All `.gbf` flashes and EEPROM writes abort immediately if on BLE. Before modifying `03_CIM`, `GunkDiag` requires Wired USB-C + `VBAT >= 12.0 V` + Battery Maintainer confirmation + Valid Hitag2 Key check, and auto-saves a read-only `512 B` backup to `/GUNKYstuff/BACKUPS/CIM_<VIN>_93LC66A.bin` while keeping Saab's stock `93LC66A` layout 100% unmodified.

## 3. Clean-Room & `app0` / `app1` Executable Separation

- **`app0` (`0x10000` — `firmware/GunkDiag`):** DIY Saab diagnostic & Zero-DTC module suite (`PolyForm-Noncommercial-1.0.0`). **Zero game engine code is compiled or linked into `app0`.**
- **`app1` (`0x650000` — `firmware/GunkArcade_GPL`):** Standalone open-source Arcade executable (`GPL-2.0-or-later`) hosting `Freedoom`, `OpenLara (.PHD Engine)`, `CubeBoy (8-Bit Handheld)`, and `Gunk City 3D`. See [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md) and [`LICENSES/`](LICENSES/).

---

*Independent aftermarket diagnostic project compatible with 1998–2011 Saab vehicles. Not affiliated with, sponsored by, or endorsed by Saab AB, Scania CV AB, Hedin Parts & Logistics, or General Motors.*
