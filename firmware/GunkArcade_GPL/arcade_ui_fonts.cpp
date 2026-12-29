#include "icm2_ui.h"
#include "ui_font_24.h"
#include "ui_font_30.h"
#include "audio_engine.h"
#include "gunkdong_ble_client.h"

namespace {
lgfx::PointerWrapper s_wrap24;
lgfx::PointerWrapper s_wrap30;
lgfx::VLWfont        s_font24;
lgfx::VLWfont        s_font30;
bool                 s_loaded = false;
UiThemePalette       s_pal{};

void ensureFonts() {
    if (s_loaded) return;
    s_wrap24.set(kUiFont24Vlw, sizeof(kUiFont24Vlw));
    s_wrap30.set(kUiFont30Vlw, sizeof(kUiFont30Vlw));
    s_font24.loadFont(&s_wrap24);
    s_font30.loadFont(&s_wrap30);
    s_loaded = true;
}
} // namespace

const lgfx::IFont* icm2UiFont24() { ensureFonts(); return &s_font24; }
const lgfx::IFont* icm2UiFont30() { ensureFonts(); return &s_font30; }
const UiThemePalette& icm2UiActivePalette() {
    if (s_pal.primary == 0U) {
        UiThemeConfig cfg{};
        loadThemeNvs(cfg);
        computeThemePalette(cfg, s_pal);
    }
    return s_pal;
}
void icm2UiMarkAllDirty() {}
void icmPrepareUart1ForAppRestart() {}
