#pragma once
// Unclipped rectangular island minimap & full-screen map for 320x320 & 480x320.
#include "shapes.h"
#include "coins.h"

namespace world {

const int MAP_R = 36;
const float MAP_PX = 5.0f;
inline int smallMapX() { return 48; }
inline int smallMapY() { return H - 50; }

struct MapView {
  int cx, cy, r;
  float px;
  float midX, midY;
  float heading;
};

HOT void drawMapGround(const MapView &m, float c, float s) {
  static const uint8_t NATURE[G_N] = {0, 0, 0, 0, 0, M_GREEN, M_GREEN, M_SEA, M_SEA, M_SHALLOW, C_WHITE, M_SAND, M_SAND};
  static const uint8_t BLOCK_COLORS[4] = {M_GREEN, C_LILAC, C_LILACD, C_MINT};
  uint8_t blockCol[16][16];
  for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) blockCol[y][x] = BLOCK_COLORS[blockKind(x, y)];
  const float ONE = 33554432.0f, k = ONE / m.px;
  const int32_t upX = (int32_t)(c * k), upY = (int32_t)(s * k), u0 = (int32_t)(m.midX * ONE), v0 = (int32_t)(m.midY * ONE);
  const int foam = -(int)(300 / m.px);
  const int yStart = m.r ? max(0, m.cy - m.r) : 0;
  const int yStop  = m.r ? min(H, m.cy + m.r + 1) : H;
  for (int y = yStart; y < yStop; y++) {
    const int half = m.r ? halfDisc[constrain(40 + (y - m.cy) * 40 / m.r, 0, 80)] * m.r / 40 : 0;
    const int x0 = m.r ? max(0, m.cx - half) : 0;
    const int x1 = m.r ? min(W, m.cx + half + 1) : W;
    uint32_t u = (uint32_t)u0 + upX * (m.cy - y) - upY * (x0 - m.cx), v = (uint32_t)v0 + upY * (m.cy - y) + upX * (x0 - m.cx);
    for (uint8_t *p = fb + y * W + x0, *e = fb + y * W + x1; p < e; p++, u -= upY, v += upX) {
      const int kind = (u | v) >> 31 ? DEEP : cells[(v >> 25) << 6 | u >> 25];
      *p = kind < PLOT ? C_BUMP : kind == PLOT ? blockCol[v >> 27][u >> 27] : NATURE[natural(kind, u, v, foam, 0)];
    }
  }
}

HOT void drawMap(const MapView &m) {
  const float c = cosf(m.heading), s = sinf(m.heading);
  drawMapGround(m, c, s);
  const int reach = m.r ? (m.r - 3) : (max(W, H));
  auto dot = [&](float x, float y, int size, uint8_t col, uint8_t edge) {
    x -= m.midX;
    y -= m.midY;
    const int a = (int)lroundf((y * c - x * s) * m.px), b = (int)lroundf(-(x * c + y * s) * m.px);
    if (m.r && (a * a + b * b >= reach * reach)) return;
    const int px = m.cx + a, py = m.cy + b, rim = size + (size > 3 ? 2 : 1);
    if (px < -8 || px >= W + 8 || py < -8 || py >= H + 8) return;
    if (size < 2) {
      rect(px - 1, py - 1, px + 1 + size, py + 1 + size, col, -1);
      return;
    }
    disc(px, py, rim, rim, edge, -1);
    disc(px, py, size, size, col, -1);
  };
  if (m.px >= 4) {
    const int n = (int)(reach / m.px) + 1, ex = (int)floorf(m.midX), ey = (int)floorf(m.midY);
    for (int y = max(0, ey - n); y <= min(MAP - 1, ey + n); y++) for (int x = max(0, ex - n); x <= min(MAP - 1, ex + n); x++) {
      int32_t a, b;
      int key;
      if (coinAt(x, y, a, b, key)) dot(a / 4096.0f, b / 4096.0f, m.px >= 7, C_YEL, 0);
    }
  }
  for (auto &d : drops) if (d.n) dot(d.x, d.y, 1, C_YEL, 0);
  const int copSize = m.r || m.px < 5 ? 2 : m.px < 9 ? 3 : 4;
  for (int i = COP0; i < BODIES; i++) if (bodies[i].mode == CHASES) dot(bodies[i].x, bodies[i].y, copSize, blink() ? C_TAIL : C_SIREN, C_BLACK);
  dot(me.x, me.y, m.r ? 4 : 7, C_PINK, C_WHITE);
}

void drawSmallMap() {
  const int mx = smallMapX(), my = smallMapY();
  drawMap({mx, my, MAP_R, MAP_PX, me.x, me.y, me.camH});
  static int8_t ring[128][2];
  static bool made = false;
  for (int i = 0; !made && i < 128; i++) {
    ring[i][0] = (int8_t)lroundf(cosf(i * FULL_TURN / 128) * (MAP_R + 0.6f));
    ring[i][1] = (int8_t)lroundf(sinf(i * FULL_TURN / 128) * (MAP_R + 0.6f));
  }
  made = true;
  for (auto &at : ring) {
    const int rx = mx + at[0], ry = my + at[1];
    if (rx >= 0 && rx + 1 < W && ry >= 0 && ry + 1 < H) {
      uint8_t *p = fb + ry * W + rx;
      p[0] = p[1] = p[W] = p[W + 1] = C_WHITE;
    }
  }
}

const int ZOOM_MAX = 8;
int zoom = 0;
float zoomNow = 0;
void openMap() { zoom = zoomNow = 0; }
void zoomMap(int clicks, float dt) {
  zoom = constrain(zoom + clicks, 0, ZOOM_MAX);
  zoomNow += (zoom - zoomNow) * min(1.0f, dt * 9);
}
void drawBigMap() {
  memset(wallZ, 0xff, sizeof wallZ);
  const float toPlayer = min(1.0f, zoomNow / 3);
  const float baseScale = (min(W, H) * 0.48f) / LAND_R;
  drawMap({W / 2, H / 2, 0, baseScale * powf(1.25f, zoomNow), LAND_X + (me.x - LAND_X) * toPlayer, LAND_Y + (me.y - LAND_Y) * toPlayer, -QUARTER_TURN});
}

}  // namespace world
