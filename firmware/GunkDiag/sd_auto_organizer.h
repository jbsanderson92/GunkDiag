#pragma once
// =============================================================================
// sd_auto_organizer.h - /GUNKYstuff Automatic Boot MicroSD Organizer (v2.3)
// -----------------------------------------------------------------------------
// Runs once on boot when MicroSD is mounted:
//   * Ensures master /GUNKYstuff root and ALL-CAPS subfolders exist.
//   * Recognizes loose root files, /GUNKYstuff root drops, and legacy folders
//      /ECU_TUNES, /SECURITY), strips duplicate suffixes (_1, (1), - Copy), and
//     normalizes exact engine filenames (GYM.PHD, TITLE.PHD, LEVEL1.PHD,
//   * Zero Replication / Zero Data Loss: atomic FAT rename when target missing;
//     byte-size + head/tail IEEE CRC32 verification before removing redundant
//     duplicates; never overwrites a distinct valid file.
// =============================================================================

#include <stddef.h>
#include <stdint.h>

// Master /GUNKYstuff directory constants (VFS-relative for SD / SD_MMC)
#define GUNK_SD_ROOT_DIR             "/GUNKYstuff"
#define GUNK_SD_TECH2_DIR            "/GUNKYstuff/TECH2"
#define GUNK_SD_SECURITY_DIR         "/GUNKYstuff/SECURITY"
#define GUNK_SD_SECURITY_BAK_DIR     "/GUNKYstuff/SECURITY/BACKUPS"
#define GUNK_SD_FLASHER_DIR          "/GUNKYstuff/FLASHER"
#define GUNK_SD_FLASHER_LOG_DIR      "/GUNKYstuff/FLASHER/LOGS"
#define GUNK_SD_FLASHER_DUMP_DIR     "/GUNKYstuff/FLASHER/DUMPS"
#define GUNK_SD_FLASHER_BAK_DIR      "/GUNKYstuff/FLASHER/BACKUPS"
#define GUNK_SD_TCM_TUNES_DIR        "/GUNKYstuff/TCM_TUNES"
#define GUNK_SD_TCM_BAK_DIR          "/GUNKYstuff/TCM_TUNES/BACKUPS"
#define GUNK_SD_ECU_TUNES_DIR        "/GUNKYstuff/ECU_TUNES"
#define GUNK_SD_WIS_DIR              "/GUNKYstuff/WIS"
#define GUNK_SD_DOOM_DIR             "/GUNKYstuff/DOOM"
#define GUNK_SD_DOOM_SAVES_DIR       "/GUNKYstuff/DOOM/SAVES"
#define GUNK_SD_ROMS_DIR             "/GUNKYstuff/ROMS"
#define GUNK_SD_SAVES_DIR            "/GUNKYstuff/SAVES"
#define GUNK_SD_TOMB_DIR             "/GUNKYstuff/TOMB"
#define GUNK_SD_TOMB_DATA_DIR        "/GUNKYstuff/TOMB/DATA"
#define GUNK_SD_TOMB_CACHE_DIR       "/GUNKYstuff/TOMB/CACHE"
#define GUNK_SD_TOMB_SAVES_DIR       "/GUNKYstuff/TOMB/SAVES"
#define GUNK_SD_MICROTHEFT_DIR       "/GUNKYstuff/MICROTHEFT"

struct SdAutoOrganizeSummary {
    bool     ran          = false;
    bool     toastShown   = false;
    uint16_t movedCount   = 0U;
    uint16_t dedupedCount = 0U;
    uint16_t renamedCount = 0U;
};

// Ensures /GUNKYstuff and all ALL-CAPS subfolders exist if SD is already mounted.
// Never probes SD pins if boardHalSdMounted() is false (safe for SDIO Slot 1 BLE).
bool sdAutoEnsureGunkyDirs();

// Runs boot auto-scan & normalization on mounted SD card.
// If showDisplayBanner is true and loose/legacy files require organization,
// renders "Auto-scanning SD card files..." banner while organizing.
SdAutoOrganizeSummary sdAutoOrganizeOnBoot(bool showDisplayBanner = true);
