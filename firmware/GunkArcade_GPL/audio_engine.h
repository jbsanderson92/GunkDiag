#pragma once
#include <stdint.h>
enum UiAudioEventId : uint8_t {
    UI_AUDIO_TAP     = 0,
    UI_AUDIO_CONFIRM = 1,
    UI_AUDIO_BACK    = 2,
    UI_AUDIO_STEP    = 3,
    UI_AUDIO_WARN    = 4,
    UI_AUDIO_ERROR   = 5
};
inline void audioEnginePlayUiEvent(UiAudioEventId) {}
