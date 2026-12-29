#pragma once
// GunkDiag ESP32-P4 Board Configuration for Micro Theft 3D (Native 480x320 & 320x320)

#define SCREEN_W           480
#define SCREEN_H           320
#define SCREEN_ROUND       0
#define SCREEN_TURNS       0
#define STEERS_BY_TILT     0
#define HAS_WORLD          1
#define SCREEN_SHAPE       screen::BIG
#define SCREEN_SHAPE_LYING screen::BIG

#ifndef GFX_NOT_DEFINED
#define GFX_NOT_DEFINED (-1)
#endif

// Procedural SFX event hooks implemented in game_microtheft.cpp
void mtSfxCoin(bool isStar, bool isSuper);
void mtSfxCrash(float strength);
void mtSfxSirenPing(float closeness);
