#pragma once
// The free city mode base definitions upgraded for P4 Native 320x320 & 480x320 + 40% draw distance.
#include "../config.h"
#include "../gfxutil.h"

namespace world {

#define HOT

constexpr int MAX_W = 480, MAX_H = 320;
int W = 480, H = 320, HORIZON = 124, F = 172;
const float U = 1 / 164.0f;
const float CAMH = 60 * U, CAMDIST = 78 * U;
const int MAP = 64;
const int PERIOD = 4;
const uint32_t ZMAX = 17 << 16;   // +41.7% over 12 << 16 cells

enum {
  SKY = 0,
  SUN = 48,
  C_CLOUD = 56, C_CLOUDD, C_STAR, C_RAIN, C_SIREN, C_ICE, C_GOLD, C_GOLDL,
  SUNLINE = 64, SKYLINE, M_SEA,
  WALL = 68,
  LIT = 132,
  DARK = 144,
  TRIM = 152,
  AWN = 164,
  SHOP = 168,
  GROUND = 172,
  M_SHALLOW = 224, M_SAND,
  C_PINK = 230, C_PINKD, C_ROOF, C_GLASS, C_TAIL, C_PLATE, C_BLACK, C_BLUE, C_BLUED, C_LILAC, C_LILACD, C_MINT,
  C_MINTD, C_YEL, C_YELD, C_BUMP, M_GREEN, C_PALM, C_PALMF, C_POLE, C_LAMP, C_WHITE, C_END,
  C_HEAD = C_PLATE,
};
const int FADES = 4;
enum { G_ROAD, G_WALK, G_EDGE, G_DASH, G_STRIPE, G_PLOT, G_PLOT2, G_SEA, G_SEA2, G_SHALLOW, G_FOAM, G_SAND, G_SAND2, G_N };
uint32_t rgb[256];

const float HALF_TURN = 3.14159265f, FULL_TURN = 6.2831853f, QUARTER_TURN = 1.5707963f;
struct P2 { float x, y; };
inline P2 unit(int d) {
  static const P2 u[4] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
  return u[d & 3];
}
inline float wrapAngle(float a) {
  while (a > HALF_TURN) a -= FULL_TURN;
  while (a < -HALF_TURN) a += FULL_TURN;
  return a;
}

inline uint32_t hash(uint32_t n) {
  n *= 2654435761u;
  n ^= n >> 15;
  n *= 2246822519u;
  return n ^ (n >> 13);
}
uint32_t rndState = 12345;
inline uint32_t rnd() {
  rndState ^= rndState << 13;
  rndState ^= rndState >> 17;
  rndState ^= rndState << 5;
  const uint32_t r = rndState * 0x9E3779B1u;
  return r ^ r >> 15;
}

inline bool isSet(const uint8_t *bits, int key) { return bits[key >> 3] >> (key & 7) & 1; }
inline void setBit(uint8_t *bits, int key, bool on) {
  if (on) bits[key >> 3] |= 1 << (key & 7);
  else bits[key >> 3] &= ~(1 << (key & 7));
}

extern bool byItself;

}  // namespace world
