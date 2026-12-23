#pragma once
#include "shared_state.h"
inline void requestSdFlush() {}
inline void requestSdSleepClose() {}
inline void setSdLoggingMode(SdLoggingMode) {}
inline SdLoggingMode getSdLoggingMode() { return LOG_OFF; }
