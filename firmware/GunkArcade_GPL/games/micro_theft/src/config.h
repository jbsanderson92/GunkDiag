#pragma once
// P4 Native HD 60 FPS Tuning for Micro Theft 3D (GunkDiag ESP32-P4)

#define SHOW_FPS  0
#define DEBUG_LOG 0

// ---------- Intro -----------------------------------------------------------
#define INTRO_SPEED      1.3f
#define LOADING_SECONDS  2.4f

// ---------- Game ------------------------------------------------------------
#define ROAD_SPEED_START 100.0f
#define ROAD_SPEED_MAX   280.0f
#define ROAD_SPEED_RAMP  4.0f
#define TRAFFIC_SPEED_MIN 40.0f
#define TRAFFIC_SPEED_MAX 68.0f
#define SPAWN_START      1.8f
#define SPAWN_MIN        0.45f
#define SPAWN_RAMP       0.024f
#define TAXI_PERCENT     20
#define FIRST_POLICE_MIN 1.5f
#define FIRST_POLICE_MAX 4.5f
#define POLICE_AFTER     8.0f
#define POLICE_CHANCE    0.12f
#define POLICE_PER_STAR  0.06f
#define POLICE_WARNING   1.0f
#define POLICE_SPEED_START 35.0f
#define POLICE_SPEED_MAX   80.0f
#define POLICE_SPEED_RAMP  0.6f
#define POLICE_GAP       40.0f
#define YIELD_SPEED      70.0f
#define LANE_SLIDE       12.0f
#define MAX_STARS        5
#define SIREN_SECONDS    1.4f
#define CAUGHT_SECONDS   1.0f

// ---------- Coins -----------------------------------------------------------
#define COIN_GAP_MIN     2.0f
#define COIN_GAP_MAX     4.5f
#define COIN_ROW         3
#define COIN_SPACING     36.0f

// ---------- Stars on the road -----------------------------------------------
#define STAR_GAP_MIN       9.0f
#define STAR_GAP_MAX       16.0f
#define SUPER_STAR_PERCENT 20

// ---------- 3D view (+40% Draw Distance) ------------------------------------
#define VIEW_3D_DEFAULT  1
#define PLACE_DEFAULT    1
#define TIME_DEFAULT     1
#define SPEED_3D         2.0f
#define AHEAD_3D         840.0f   // +40% over 600.0f
#define CURVE_MAX        0.0016f

// ---------- Free city (60 FPS P4 Native) ------------------------------------
#define WORLD_FPS        60       // 60 FPS (16667 us frame pacing)
#define WORLD_DEFAULT    1
#define WORLD_SPEED      0.58f
#define WORLD_SPEED_TURN 0.4f
#define WORLD_TRAFFIC    28       // richer traffic density for extended draw distance
#define WORLD_PEOPLE     16
#define WORLD_STAR_SECONDS   15.0f
#define WORLD_COP_EVERY      2.5f
#define WORLD_HOLD_SECONDS   1.4f
#define WORLD_HITS           3
#define WORLD_CAUGHT_SECONDS 3.0f
#define WORLD_DAY_SECONDS    288.0f
