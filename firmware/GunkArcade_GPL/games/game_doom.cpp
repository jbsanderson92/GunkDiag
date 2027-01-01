/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
// =============================================================================
// games/game_doom.cpp - ESP-DOOM (doomgeneric) on ICM67 hardware (targetMode 4)
// -----------------------------------------------------------------------------
// ICM67 native orientation (DisplayHw rotation) - 320x200 scaled 1.5x to 480x300 full
// width. Doom renders on core 1 into the shared presenter back buffer; the core-0 task
// pushes it through ICM67's ping-pong SPI DMA strips with the unified transparent overlay
// (D-pad move/turn | FIRE, USE, STRAFE L/R, WEAPON+ | MAP, OPTIONS, MENU).
// WADs from /doom/ (auto-launch if exactly one, picker if several). Savegames and config
// in /doom/ (doomgeneric config dir "/sdcard/DOOM" -> FAT case-insensitive -> /doom/,
// saves in /doom/saves/doomsav<n>.dsg). SFX through game_audio when fitted (no music synth).
// No CAN / UART tasks are started and nothing is transmitted on any vehicle bus.
// =============================================================================
#include "game_boot.h"

#if ICM_ENABLE_DOOM

#include "../sd_compat.h"
#include <esp_heap_caps.h>
#include <DoomGlue.h>
#include <DoomSound.h>
#include <doomgeneric_fs.h>

#include "../user_config.h"
#include "../shared_state.h"
#include "../boot_handoff.h"
#include "game_overlay.h"
#include "game_audio.h"

extern "C" {
#include <doomkeys.h>
#include <d_event.h>
void  G_SaveGame(int slot, char* description);
void  G_LoadGame(char* name);
char* P_SaveGameFile(int slot);
void  M_SaveDefaults(void);
extern int      key_nextweapon;
extern int      gamestate;      // gamestate_t (GS_LEVEL == 0)
extern uint32_t usergame;       // doom_boolean
extern uint32_t demoplayback;   // doom_boolean
extern uint32_t menuactive;     // doom_boolean
extern char*    configdir;
extern char*    savegamedir;
}

namespace doomgame {
namespace {

using sa::kW;
using sa::kH;

constexpr int16_t kViewW = 320, kViewH = 200;
constexpr int     kMaxWads = 32;

// ---- Display: Doom rows -> presenter back buffer; endFrame publishes the frame ----------------
class IcmDoomDisplay : public IDoomDisplay {
public:
    bool begin() override { return true; }
    void beginFrame() override { fb_ = ov::back(); }
    void writeRow(int x, int y, const uint16_t* rgb565, int count) override {
        if (!fb_ || y < 0 || y >= kViewH || x < 0 || x >= kViewW) return;
        if (x + count > kViewW) count = kViewW - x;
        memcpy(fb_ + y * kViewW + x, rgb565, static_cast<size_t>(count) * 2U);
    }
    void endFrame() override { ov::submit(true); fb_ = nullptr; }
    int width() const override { return kViewW; }
    int height() const override { return kViewH; }
private:
    uint16_t* fb_ = nullptr;
};

// ---- Audio: Doom SFX mixer (11025 Hz mono) -> shared game_audio ------------------------------
class IcmDoomPcm : public IDoomPCMOutput {
public:
    bool begin(uint32_t sampleRate) override { return gaudio::begin(sampleRate, false); }
    void write(const int16_t* samples, size_t count) override { gaudio::write(samples, count); }
    void end() override {}
};

IcmDoomDisplay s_disp;
IcmDoomPcm     s_pcm;

// ---- Controls ---------------------------------------------------------------------------------
enum Ctl : uint8_t { C_FWD = 0, C_BACK, C_TURNL, C_TURNR, C_FIRE, C_USE, C_STRL, C_STRR, C_WPN, C_MAP, C_OPTS, C_COUNT };
const ov::Btn kCtlBtn[C_COUNT] = { ov::B_UP, ov::B_DOWN, ov::B_LEFT, ov::B_RIGHT, ov::B_A, ov::B_B,
                                   ov::B_X3, ov::B_X2, ov::B_X1, ov::B_P2, ov::B_P1 };
int s_heldKey[C_COUNT];

int ctlKey(uint8_t c) {
    switch (c) {
        case C_FWD:   return KEY_UPARROW;
        case C_BACK:  return KEY_DOWNARROW;
        case C_TURNL: return KEY_LEFTARROW;
        case C_TURNR: return KEY_RIGHTARROW;
        case C_FIRE:  return menuactive ? KEY_ENTER : KEY_FIRE;      // FIRE selects in Doom menus
        case C_USE:   return menuactive ? KEY_BACKSPACE : KEY_USE;  // USE backs out of menus
        case C_STRL:  return KEY_STRAFE_L;
        case C_STRR:  return KEY_STRAFE_R;
        case C_WPN:   return key_nextweapon ? key_nextweapon : ']';
        case C_MAP:   return KEY_TAB;
        case C_OPTS:  return KEY_ESCAPE;                             // Doom options / main menu
        default:      return 0;
    }
}

void postKey(bool down, int key) {
    if (key == 0) return;
    event_t ev{};
    ev.type  = down ? ev_keydown : ev_keyup;
    ev.data1 = key;
    ev.data2 = (key < 128) ? key : 0;
    D_PostEvent(&ev);
}

uint32_t s_held = 0;

void releaseAll() {
    for (uint8_t c = 0; c < C_COUNT; c++) {
        if (s_held & (1UL << c)) { postKey(false, s_heldKey[c]); s_heldKey[c] = 0; }
    }
    s_held = 0;
}

void message(const char* l1, const char* l2, uint32_t col) {
    Spi2Guard guard(false);
    auto& g = sa::tft();
    g.fillScreen(TFT_BLACK);
    g.setTextDatum(MC_DATUM);
    g.setTextColor(col);
    g.setFont(&fonts::FreeSansBold12pt7b);
    g.drawString(l1, kW / 2, kH / 2 - 14);
    if (l2) {
        g.setFont(&fonts::FreeSans9pt7b);
        g.setTextColor(sa::kColDim);
        g.drawString(l2, kW / 2, kH / 2 + 18);
    }
}

bool slotExists(int slot) {
    char* p = P_SaveGameFile(slot);
    if (!p) return false;
    icm_game_io_lock();
    FILE* f = fopen(p, "rb");
    const bool ok = (f != nullptr);
    if (f) fclose(f);
    icm_game_io_unlock();
    return ok;
}

int pickSlot(const char* title, bool forLoad) {
    static char labels[6][32];
    const char* items[6];
    for (int i = 0; i < 6; i++) {
        snprintf(labels[i], sizeof(labels[i]), "SLOT %d  %s", i + 1, slotExists(i) ? "(saved)" : (forLoad ? "(empty)" : ""));
        items[i] = labels[i];
    }
    return sa::pickFromList(title, items, 6, "CANCEL");
}

uint8_t s_doomLiveCheatMask = 0U;
bool    s_doomIsDoom2       = false;
int     s_doomCheatQ[64]{};
uint8_t s_doomCheatLen      = 0U;
uint8_t s_doomCheatPos      = 0U;

void enqueueDoomCheatStr(const char* str) {
    if (!str) return;
    while (*str && s_doomCheatLen < 62U) {
        s_doomCheatQ[s_doomCheatLen++] = static_cast<unsigned char>(*str++);
    }
}

bool doomQuickSaveCb(char* msgOut, size_t msgCap) {
    if (gamestate == 0 && usergame != 0U && demoplayback == 0U) {
        static char desc[24] = "GUNK QUICK SAVE";
        G_SaveGame(0, desc);
        DoomGlue_Tick(); // commit G_DoSaveGame immediately
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "SAVED SLOT 1!");
    } else {
        if (msgOut && msgCap) snprintf(msgOut, msgCap, "CONFIG SAVED");
    }
    icm_game_io_lock();
    M_SaveDefaults();
    icm_game_io_unlock();
    return true;
}

// Returns true when the user confirmed Save & Exit to GunkDiag
bool runMenu() {
    uint8_t uiMask = 0U;
    if (s_doomLiveCheatMask & ICM_DOOM_CHT_GOD)     uiMask |= 0x01U;
    if (s_doomLiveCheatMask & ICM_DOOM_CHT_IDKFA)   uiMask |= 0x02U;
    if (s_doomLiveCheatMask & ICM_DOOM_CHT_NOCLIP)  uiMask |= 0x04U;
    if (s_doomLiveCheatMask & ICM_DOOM_CHT_AUTOMAP) uiMask |= 0x08U;

    ov::GunkSettingsDesc desc{};
    desc.gameTitle     = "GUNK SETTINGS - FREEDOOM";
    desc.saveLabel     = "QUICK SAVE (SLOT 1)";
    desc.onSave        = doomQuickSaveCb;
    desc.extraLabel    = "LOAD SAVE SLOT";
    desc.cheatCount    = 4U;
    desc.cheatNames[0] = "God Mode";
    desc.cheatNames[1] = "All Weapons & Keys";
    desc.cheatNames[2] = "No-Clip";
    desc.cheatNames[3] = "Full Automap";
    desc.cheatMask     = uiMask;

    const int res = ov::gunkSettingsModal(desc);
    const uint8_t diff = static_cast<uint8_t>(desc.cheatMask ^ uiMask);

    s_doomLiveCheatMask = 0U;
    if (desc.cheatMask & 0x01U) s_doomLiveCheatMask |= ICM_DOOM_CHT_GOD;
    if (desc.cheatMask & 0x02U) s_doomLiveCheatMask |= ICM_DOOM_CHT_IDKFA;
    if (desc.cheatMask & 0x04U) s_doomLiveCheatMask |= ICM_DOOM_CHT_NOCLIP;
    if (desc.cheatMask & 0x08U) s_doomLiveCheatMask |= ICM_DOOM_CHT_AUTOMAP;

    // Live-toggle any changed cheats directly in the running level!
    if (diff != 0U && gamestate == 0 && usergame != 0U && demoplayback == 0U) {
        s_doomCheatLen = 0U;
        s_doomCheatPos = 0U;
        if (diff & 0x01U) enqueueDoomCheatStr("iddqd");
        if ((diff & 0x02U) && (desc.cheatMask & 0x02U)) enqueueDoomCheatStr("idkfa");
        if (diff & 0x04U) enqueueDoomCheatStr(s_doomIsDoom2 ? "idclip" : "idspispopd");
        if (diff & 0x08U) {
            s_doomCheatQ[s_doomCheatLen++] = KEY_TAB;
            enqueueDoomCheatStr("iddt");
            s_doomCheatQ[s_doomCheatLen++] = KEY_TAB;
        }
    }

    if (res < 0) {
        return true; // Already auto-saved & faded out
    }
    if (res == 1) {
        ov::pause();
        const int slot = pickSlot("LOAD GAME (/GUNKYstuff/DOOM/SAVES)", true);
        if (slot >= 0 && slotExists(slot)) {
            G_LoadGame(P_SaveGameFile(slot));
        }
        ov::resume();
    }
    return false;
}

void shutdownAndExit() {
    ov::end();
    icm_game_io_lock();
    M_SaveDefaults();
    icm_game_io_unlock();
    DoomGlue_Shutdown();
    sa::exitToIcm67();
}

void doomTask(void* arg) {
    (void)arg;
    if (!sa::sdReady()) sa::fatalMessage("ESP-DOOM", "No microSD card detected", "Insert SD with /GUNKYstuff/DOOM/*.WAD");

    static char* wads[kMaxWads];
    static char* wadDirs[kMaxWads];
    int nWads = 0;
    {
        Spi2Guard guard(true);
        if (!SD.exists("/GUNKYstuff")) SD.mkdir("/GUNKYstuff");
        if (!SD.exists("/GUNKYstuff/DOOM")) SD.mkdir("/GUNKYstuff/DOOM");
        if (!SD.exists("/GUNKYstuff/DOOM/SAVES")) SD.mkdir("/GUNKYstuff/DOOM/SAVES");

        static const char* const kDoomDirs[] = { "/GUNKYstuff/DOOM", "/doom" };
        for (size_t d = 0U; d < 2U; ++d) {
            if (!SD.exists(kDoomDirs[d])) continue;
            File dir = SD.open(kDoomDirs[d]);
            if (dir && dir.isDirectory()) {
                File f = dir.openNextFile();
                while (f && nWads < kMaxWads) {
                    const char* nm = f.name();
                    const char* base = strrchr(nm, '/');
                    base = base ? base + 1 : nm;
                    const size_t n = strlen(base);
                    if (!f.isDirectory() && strncmp(base, "._", 2) != 0 && n > 4 && strcasecmp(base + n - 4, ".wad") == 0) {
                        bool dup = false;
                        for (int k = 0; k < nWads; ++k) {
                            if (strcasecmp(wads[k], base) == 0) { dup = true; break; }
                        }
                        if (!dup) {
                            wads[nWads]    = strdup(base);
                            wadDirs[nWads] = strdup(kDoomDirs[d]);
                            nWads++;
                        }
                    }
                    f.close();
                    f = dir.openNextFile();
                }
                if (f) f.close();
            }
            if (dir) dir.close();
        }
    }
    if (nWads == 0) sa::fatalMessage("DOOM", "No .WAD file in /GUNKYstuff/DOOM/", "Copy DOOM1.WAD / DOOM2.WAD / FREEDOOM1.WAD to /GUNKYstuff/DOOM/");
    int pick = -1;
    const char* preWad = icmHandoffCurrent().gameRomName;
    if (preWad && preWad[0] != '\0') {
        for (int i = 0; i < nWads; ++i) {
            if (strcasecmp(wads[i], preWad) == 0) {
                pick = i;
                break;
            }
        }
    }
    if (pick < 0) {
        if (nWads == 1) {
            pick = 0;
        } else {
            pick = sa::pickFromList("DOOM - SELECT WAD", wads, nWads);
            if (pick < 0) sa::exitToIcm67();
        }
    }
    static char wadPath[128];
    snprintf(wadPath, sizeof(wadPath), "%s/%s", wadDirs[pick], wads[pick]);

    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 6800000U) {
        sa::fatalMessage("ESP-DOOM", "Not enough free PSRAM (needs ~6.5 MB)");
    }
    message("LOADING ESP-DOOM...", wadPath, TFT_WHITE);

    ov::Layout lay{};
    lay.a = "FIRE";
    lay.b = "USE";
    lay.x[0] = "W+";      // X1: next weapon
    lay.x[1] = "S>";      // X2: strafe right
    lay.x[2] = "<S";      // X3: strafe left
    lay.pill[0] = "OPTIONS";
    lay.pill[1] = "MAP";
    const ov::Video vid{ kViewW, kViewH, 0, static_cast<int16_t>(TOP_CROP_PIXELS + 2), 480, 300, 0x0000 };
    if (!ov::begin(lay, vid, false)) sa::fatalMessage("ESP-DOOM", "Display pipeline unavailable");

    DG_FS      = &boardHalSdFs();
    DG_Display = &s_disp;
    DG_Input   = nullptr;     // touch events are posted directly (D_PostEvent)
    if (gaudio::begin(11025, false)) {
        DG_PCM = &s_pcm;
        DoomSound_Init();     // SFX mixer task (music synth stays off: no DOOM_MUSIC_SYNTH)
    }
    // WAD / lump / savegame SD reads take icm_game_io_lock() inside the library (recursive),
    // so they interleave safely with the core-0 LCD DMA flush.
    DoomGlue_Begin(wadPath);
    configdir   = const_cast<char*>("/sdcard/GUNKYstuff/DOOM/");
    savegamedir = const_cast<char*>("/sdcard/GUNKYstuff/DOOM/SAVES/");
    if (key_nextweapon == 0) key_nextweapon = ']';

    s_doomLiveCheatMask = icmHandoffCurrent().doomCheatMask;
    s_doomIsDoom2 = (strcasestr(wads[pick], "doom2") != nullptr) ||
                    (strcasestr(wads[pick], "plutonia") != nullptr) ||
                    (strcasestr(wads[pick], "tnt") != nullptr) ||
                    (strcasestr(wads[pick], "freedoom2") != nullptr);
    uint8_t  cheatTickDiv    = 0U;
    uint8_t  levelSettleTick = 0U;
    bool     wasInLevel      = false;

    for (;;) {
        if (ov::takeMenuTap()) {
            releaseAll();
            if (runMenu()) shutdownAndExit();
            continue;
        }
        const uint32_t h = ov::held();
        uint32_t want = 0;
        for (uint8_t c = 0; c < C_COUNT; c++) {
            if (h & ov::btnMask(kCtlBtn[c])) want |= 1UL << c;
        }
        const uint32_t changed = want ^ s_held;
        for (uint8_t c = 0; c < C_COUNT; c++) {
            if (!(changed & (1UL << c))) continue;
            if (want & (1UL << c)) { s_heldKey[c] = ctlKey(c); postKey(true, s_heldKey[c]); }
            else { postKey(false, s_heldKey[c]); s_heldKey[c] = 0; }
        }
        s_held = want;

        const bool inLevel = (gamestate == 0) && (usergame != 0U) && (demoplayback == 0U);
        if (!inLevel) {
            wasInLevel      = false;
            levelSettleTick = 0U;
            s_doomCheatPos  = s_doomCheatLen;
        } else if (s_doomLiveCheatMask != 0U && !wasInLevel && menuactive == 0U) {
            if (++levelSettleTick >= 18U) {
                wasInLevel     = true;
                s_doomCheatLen = 0U;
                s_doomCheatPos = 0U;
                cheatTickDiv   = 0U;
                if (s_doomLiveCheatMask & ICM_DOOM_CHT_GOD)     enqueueDoomCheatStr("iddqd");
                if (s_doomLiveCheatMask & ICM_DOOM_CHT_IDKFA)   enqueueDoomCheatStr("idkfa");
                else if (s_doomLiveCheatMask & ICM_DOOM_CHT_IDFA) enqueueDoomCheatStr("idfa");
                if (s_doomLiveCheatMask & ICM_DOOM_CHT_NOCLIP)  enqueueDoomCheatStr(s_doomIsDoom2 ? "idclip" : "idspispopd");
                if (s_doomLiveCheatMask & ICM_DOOM_CHT_AUTOMAP) {
                    if (s_doomCheatLen + 10U <= 62U) {
                        s_doomCheatQ[s_doomCheatLen++] = KEY_TAB;
                        enqueueDoomCheatStr("iddt");
                        enqueueDoomCheatStr("iddt");
                        s_doomCheatQ[s_doomCheatLen++] = KEY_TAB;
                    }
                }
            }
        }
        if (s_doomCheatPos < s_doomCheatLen && menuactive == 0U) {
            if ((++cheatTickDiv & 1U) == 0U) {
                const int ck = s_doomCheatQ[s_doomCheatPos++];
                postKey(true, ck);
                postKey(false, ck);
            }
        }

        DoomGlue_Tick();
        if (DoomGlue_IsQuitRequested()) shutdownAndExit();   // Doom's own "Quit game"
        vTaskDelay(1);   // yield every tick: idle task + watchdogs stay fed
    }
}

} // namespace
} // namespace doomgame

void gameDoomRun() {
    sa::initHardware(true, "/sdcard");
    sa::runInTask(doomgame::doomTask, "SA_Doom", 32768);
}

#endif // ICM_ENABLE_DOOM
