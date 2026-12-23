#pragma once
#include <stdint.h>
inline bool isTouchOrButtonHeldNow() { return false; }
inline void armTouchWakeSwallow() {}
inline void clearTouchShutoffCancelRequest() {}
inline void setTouchShutoffTransitionActive(bool) {}
inline bool isTouchShutoffCancelRequested() { return false; }
