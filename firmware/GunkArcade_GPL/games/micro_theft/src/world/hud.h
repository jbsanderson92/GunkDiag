#pragma once
// Free-city HUD with unclipped rectangular edge sirens (int16_t safe for 480x320) + procedural siren hook.
#include "../hud.h"
#include "../sprites.h"
#include "canvas.h"
#include "things.h"
#include "map.h"

namespace world {

uint8_t showClock = 0;
uint8_t smallMap = 1;

// Projects angle (0 = up, 64 = right, 128 = down, 192 = left) onto rectangular W x H screen rim
void drawArc(int mid, int half, uint8_t col) {
  const int rx = W / 2 - 3, ry = H / 2 - 3;
  for (int i = mid - half; i <= mid + half; i++) {
    const float a = (i & 255) * FULL_TURN / 256.0f;
    const float dx = sinf(a), dy = -cosf(a);
    const float kx = fabsf(dx) > 1e-4f ? (rx / fabsf(dx)) : 1e6f;
    const float ky = fabsf(dy) > 1e-4f ? (ry / fabsf(dy)) : 1e6f;
    const float k  = min(kx, ky);
    const int x = W / 2 + (int)lroundf(dx * k);
    const int y = H / 2 + (int)lroundf(dy * k);
    rect(x - 2, y - 2, x + 3, y + 3, col, -1);
  }
}

void drawSirens() {
  const bool now = blink(), wasHit = copHits && hitLeft > HIT_EVERY - 1.2f;
  if (caughtFor > 0 || held > 0.25f || wasHit) {
    if (!byItself) mtSfxSirenPing(1.0f);
    drawArc(64, 64, now ? C_TAIL : C_SIREN);
    drawArc(192, 63, now ? C_SIREN : C_TAIL);
  } else {
    float closest = 99.0f;
    for (int i = COP0; i < BODIES; i++) if (bodies[i].mode == CHASES) {
      const float dx = bodies[i].x - me.x, dy = bodies[i].y - me.y, d = sqrtf(dx * dx + dy * dy);
      if (d < closest) closest = d;
      if (d >= 3.5f) continue;
      const int at = (int)((atan2f(dy, dx) - me.camH) * 256 / FULL_TURN) & 255;
      drawArc(at, 4 + (int)((3.5f - d) * 6), now != (bool)(i & 1) ? C_TAIL : C_SIREN);
    }
    if (!byItself && closest < 4.2f) {
      mtSfxSirenPing(constrain(1.0f - closest / 4.5f, 0.25f, 0.95f));
    }
  }
  if (wasHit && caughtFor <= 0) drawSprite(copHits == 1 ? SPR_HIT_1 : SPR_HIT_2, 68);
}

void drawCaught() {
  const int top = H / 2 - 28, high = 64;
  const uint16_t edge = blink() ? C(0xff2a2a) : C(0x2f6bff);
  gfx->fillRect(0, top, W, high, hud::EDGE);
  gfx->fillRect(0, top, W, 2, edge);
  gfx->fillRect(0, top + high - 2, W, 2, edge);
  drawSprite(SPR_CITY_CAUGHT, top + (lost ? 22 : 32));
  if (!lost) return;
  char number[8];
  snprintf(number, sizeof number, "-%d", lost);
  hud::drawCoins(number, W / 2 - hud::coinsWidth(number) / 2, top + 50);
}

void drawStars() {
  for (int i = 0; i < MAX_STARS; i++) {
    const bool on = i < stars, fresh = on && starNew > 0 && i >= starFrom;
    const bool going = i == stars - 1 && starLeft < 3 && ((int)(starLeft * 6) & 1);
    const bool white = fresh && ((int)(starNew * 10) & 1);
    hud::drawStar(i, !on || going ? hud::STAR_OFF : white ? C(0xffffff) : hud::STAR_ON, fresh);
  }
}

void drawHud() {
  canvas.setDimensions(W, H);
  gfx = &canvas;
  if (showClock) {
    char clock[8];
    snprintf(clock, sizeof clock, "%02d:%02d", (int)minutes / 60, (int)minutes % 60);
    hud::print(clock, W / 2 - 5 * hud::LETTER_W / 2 + 1, 6, C(0xffffff));
  }
  if (smallMap) drawSmallMap();
  drawSirens();
  drawStars();
  hud::drawCoins(coins, coinPop > 0.9f);
  if (coinPop > 0) {
    char number[8];
    snprintf(number, sizeof number, "+%d", coinsNew);
    hud::print(number, W - hud::inset() + 2 - (int)strlen(number) * hud::LETTER_W, 47 - (int)((1.2f - coinPop) * 3), C(0xffffff));
  }
  if (caughtFor > 0) drawCaught();
}

}  // namespace world
