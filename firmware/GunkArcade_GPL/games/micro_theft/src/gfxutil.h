#pragma once
// Lightweight inline RGB565 / 8bpp Canvas shim + drawing helpers (zero external Arduino_GFX dependency)
#include "board.h"

class Arduino_GFX {
 public:
  Arduino_GFX(int16_t w, int16_t h) : _width(w), _height(h) {}
  virtual ~Arduino_GFX() = default;

  virtual bool begin(int32_t speed = GFX_NOT_DEFINED) { (void)speed; return true; }
  virtual void writePixelPreclipped(int16_t x, int16_t y, uint16_t c) = 0;
  virtual void writeFillRectPreclipped(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) = 0;

  void setDimensions(int16_t w, int16_t h) { _width = w; _height = h; }
  int16_t width() const  { return _width; }
  int16_t height() const { return _height; }

  inline void drawPixel(int16_t x, int16_t y, uint16_t c) {
    if (x >= 0 && x < _width && y >= 0 && y < _height) writePixelPreclipped(x, y, c);
  }

  void writeFillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > _width)  w = _width - x;
    if (y + h > _height) h = _height - y;
    if (w > 0 && h > 0) writeFillRectPreclipped(x, y, w, h, c);
  }

  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) { writeFillRect(x, y, w, h, c); }
  void fillScreen(uint16_t c) { writeFillRect(0, 0, _width, _height, c); }

  virtual void writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) { writeFillRect(x, y, w, 1, c); }
  virtual void writeFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) { writeFillRect(x, y, 1, h, c); }
  void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) { writeFastHLine(x, y, w, c); }
  void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) { writeFastVLine(x, y, h, c); }

  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    writeFastHLine(x, y, w, c);
    writeFastHLine(x, y + h - 1, w, c);
    writeFastVLine(x, y, h, c);
    writeFastVLine(x + w - 1, y, h, c);
  }

  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t c) {
    if (y0 == y1) {
      if (x0 > x1) std::swap(x0, x1);
      writeFastHLine(x0, y0, x1 - x0 + 1, c);
      return;
    }
    if (x0 == x1) {
      if (y0 > y1) std::swap(y0, y1);
      writeFastVLine(x0, y0, y1 - y0 + 1, c);
      return;
    }
    int16_t steep = abs(y1 - y0) > abs(x1 - x0);
    if (steep) { std::swap(x0, y0); std::swap(x1, y1); }
    if (x0 > x1) { std::swap(x0, x1); std::swap(y0, y1); }
    int16_t dx = x1 - x0, dy = abs(y1 - y0);
    int16_t err = dx / 2, ystep = (y0 < y1) ? 1 : -1;
    for (; x0 <= x1; x0++) {
      if (steep) drawPixel(y0, x0, c);
      else       drawPixel(x0, y0, c);
      err -= dy;
      if (err < 0) { y0 += ystep; err += dx; }
    }
  }

  void drawCircle(int16_t x0, int16_t y0, int16_t r, uint16_t c) {
    int16_t f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r;
    drawPixel(x0, y0 + r, c); drawPixel(x0, y0 - r, c);
    drawPixel(x0 + r, y0, c); drawPixel(x0 - r, y0, c);
    while (x < y) {
      if (f >= 0) { y--; ddF_y += 2; f += ddF_y; }
      x++; ddF_x += 2; f += ddF_x;
      drawPixel(x0 + x, y0 + y, c); drawPixel(x0 - x, y0 + y, c);
      drawPixel(x0 + x, y0 - y, c); drawPixel(x0 - x, y0 - y, c);
      drawPixel(x0 + y, y0 + x, c); drawPixel(x0 - y, y0 + x, c);
      drawPixel(x0 + y, y0 - x, c); drawPixel(x0 - y, y0 - x, c);
    }
  }

  void fillCircleHelper(int16_t x0, int16_t y0, int16_t r, uint8_t corners, int16_t delta, uint16_t c) {
    int16_t f = 1 - r, ddF_x = 1, ddF_y = -2 * r, x = 0, y = r, px = x, py = y;
    delta++;
    while (x < y) {
      if (f >= 0) { y--; ddF_y += 2; f += ddF_y; }
      x++; ddF_x += 2; f += ddF_x;
      if (x < (y + 1)) {
        if (corners & 1) writeFastVLine(x0 + x, y0 - y, 2 * y + delta, c);
        if (corners & 2) writeFastVLine(x0 - x, y0 - y, 2 * y + delta, c);
      }
      if (y != py) {
        if (corners & 1) writeFastVLine(x0 + py, y0 - px, 2 * px + delta, c);
        if (corners & 2) writeFastVLine(x0 - py, y0 - px, 2 * px + delta, c);
        py = y;
      }
      px = x;
    }
  }

  void fillCircle(int16_t x0, int16_t y0, int16_t r, uint16_t c) {
    if (r < 0) return;
    writeFastVLine(x0, y0 - r, 2 * r + 1, c);
    fillCircleHelper(x0, y0, r, 3, 0, c);
  }

  void fillEllipse(int16_t x0, int16_t y0, int16_t rx, int16_t ry, uint16_t c) {
    if (rx <= 0 || ry <= 0) { drawPixel(x0, y0, c); return; }
    for (int16_t dy = -ry; dy <= ry; dy++) {
      float q = 1.0f - (float)(dy * dy) / (float)(ry * ry);
      int16_t hw = (q > 0.0f) ? (int16_t)(sqrtf(q) * rx + 0.5f) : 0;
      writeFastHLine(x0 - hw, y0 + dy, 2 * hw + 1, c);
    }
  }

  void fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    int16_t maxR = ((w < h) ? w : h) / 2;
    if (r > maxR) r = maxR;
    if (r <= 0) { writeFillRect(x, y, w, h, c); return; }
    writeFillRect(x + r, y, w - 2 * r, h, c);
    fillCircleHelper(x + w - r - 1, y + r, r, 1, h - 2 * r - 1, c);
    fillCircleHelper(x + r, y + r, r, 2, h - 2 * r - 1, c);
  }

  void drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    int16_t maxR = ((w < h) ? w : h) / 2;
    if (r > maxR) r = maxR;
    if (r <= 0) { drawRect(x, y, w, h, c); return; }
    writeFastHLine(x + r, y, w - 2 * r, c);
    writeFastHLine(x + r, y + h - 1, w - 2 * r, c);
    writeFastVLine(x, y + r, h - 2 * r, c);
    writeFastVLine(x + w - 1, y + r, h - 2 * r, c);
    int16_t f = 1 - r, ddF_x = 1, ddF_y = -2 * r, cx = 0, cy = r;
    while (cx < cy) {
      if (f >= 0) { cy--; ddF_y += 2; f += ddF_y; }
      cx++; ddF_x += 2; f += ddF_x;
      drawPixel(x + r - cx,         y + r - cy,         c);
      drawPixel(x + r - cy,         y + r - cx,         c);
      drawPixel(x + w - r - 1 + cx, y + r - cy,         c);
      drawPixel(x + w - r - 1 + cy, y + r - cx,         c);
      drawPixel(x + w - r - 1 + cx, y + h - r - 1 + cy, c);
      drawPixel(x + w - r - 1 + cy, y + h - r - 1 + cx, c);
      drawPixel(x + r - cx,         y + h - r - 1 + cy, c);
      drawPixel(x + r - cy,         y + h - r - 1 + cx, c);
    }
  }

  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) {
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    if (y1 > y2) { std::swap(y2, y1); std::swap(x2, x1); }
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    if (y0 == y2) {
      int16_t a = min(x0, min(x1, x2)), b = max(x0, max(x1, x2));
      writeFastHLine(a, y0, b - a + 1, c);
      return;
    }
    int16_t dx01 = x1 - x0, dy01 = y1 - y0, dx02 = x2 - x0, dy02 = y2 - y0, dx12 = x2 - x1, dy12 = y2 - y1;
    int32_t sa = 0, sb = 0;
    int16_t last = (y1 == y2) ? y1 : (y1 - 1), y;
    for (y = y0; y <= last; y++) {
      int16_t a = x0 + sa / dy01;
      int16_t b = x0 + sb / dy02;
      sa += dx01; sb += dx02;
      if (a > b) std::swap(a, b);
      writeFastHLine(a, y, b - a + 1, c);
    }
    sa = (int32_t)dx12 * (y - y1);
    sb = (int32_t)dx02 * (y - y0);
    for (; y <= y2; y++) {
      int16_t a = x1 + sa / dy12;
      int16_t b = x0 + sb / dy02;
      sa += dx12; sb += dx02;
      if (a > b) std::swap(a, b);
      writeFastHLine(a, y, b - a + 1, c);
    }
  }

  void fillArc(int16_t cx, int16_t cy, int16_t rOut, int16_t rIn, float a0, float a1, uint16_t c) {
    (void)cx; (void)cy; (void)rOut; (void)rIn; (void)a0; (void)a1; (void)c;
  }

  void draw16bitRGBBitmap(int16_t x, int16_t y, const uint16_t *bmp, int16_t w, int16_t h) {
    if (!bmp || w <= 0 || h <= 0) return;
    for (int16_t j = 0; j < h; j++) {
      int16_t py = y + j;
      if (py < 0 || py >= _height) continue;
      const uint16_t *row = bmp + j * w;
      for (int16_t i = 0; i < w; i++) {
        int16_t px = x + i;
        if (px >= 0 && px < _width) writePixelPreclipped(px, py, row[i]);
      }
    }
  }

  void draw16bitRGBBitmapWithTranColor(int16_t x, int16_t y, const uint16_t *bmp, uint16_t key, int16_t w, int16_t h) {
    if (!bmp || w <= 0 || h <= 0) return;
    for (int16_t j = 0; j < h; j++) {
      int16_t py = y + j;
      if (py < 0 || py >= _height) continue;
      const uint16_t *row = bmp + j * w;
      for (int16_t i = 0; i < w; i++) {
        uint16_t col = row[i];
        if (col == key) continue;
        int16_t px = x + i;
        if (px >= 0 && px < _width) writePixelPreclipped(px, py, col);
      }
    }
  }

  void setTextSize(uint8_t s)    { _textSize = (s > 0) ? s : 1; }
  void setTextColor(uint16_t c)  { _textCol = c; }
  void setCursor(int16_t x, int16_t y) { _curX = x; _curY = y; }

  void drawGlyph5x7(int16_t x, int16_t y, char ch, uint16_t col, uint8_t s) {
    static const uint8_t kDigits[10][5] = {
      {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46},
      {0x21,0x41,0x45,0x4B,0x31}, {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
      {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03}, {0x36,0x49,0x49,0x49,0x36},
      {0x06,0x49,0x49,0x29,0x1E}
    };
    uint8_t cols[5] = {0,0,0,0,0};
    if (ch >= '0' && ch <= '9') memcpy(cols, kDigits[ch - '0'], 5);
    else if (ch == '+') { cols[0]=0x08; cols[1]=0x08; cols[2]=0x3E; cols[3]=0x08; cols[4]=0x08; }
    else if (ch == '-') { cols[0]=0x08; cols[1]=0x08; cols[2]=0x08; cols[3]=0x08; cols[4]=0x08; }
    else if (ch == ':') { cols[2]=0x36; }
    else if (ch == 's' || ch == 'S') { cols[0]=0x46; cols[1]=0x49; cols[2]=0x49; cols[3]=0x49; cols[4]=0x31; }
    else if (ch == 'F') { cols[0]=0x7F; cols[1]=0x09; cols[2]=0x09; cols[3]=0x09; cols[4]=0x01; }
    else if (ch == 'P') { cols[0]=0x7F; cols[1]=0x09; cols[2]=0x09; cols[3]=0x09; cols[4]=0x06; }
    else return;

    for (int i = 0; i < 5; i++) {
      uint8_t line = cols[i];
      if (!line) continue;
      for (int j = 0; j < 7; j++) {
        if (line & (1u << j)) writeFillRect(x + i * s, y + j * s, s, s, col);
      }
    }
  }

  void print(const char *s) {
    if (!s) return;
    while (*s) {
      if (*s == '\n') {
        _curY += 8 * _textSize;
        _curX = 0;
      } else {
        drawGlyph5x7(_curX, _curY, *s, _textCol, _textSize);
        _curX += 6 * _textSize;
      }
      s++;
    }
  }

 protected:
  int16_t  _width, _height;
  int16_t  _curX = 0, _curY = 0;
  uint16_t _textCol = 0xFFFF;
  uint8_t  _textSize = 1;
};

class P4Rgb565Canvas : public Arduino_GFX {
 public:
  P4Rgb565Canvas() : Arduino_GFX(SCREEN_W, SCREEN_H) {}
  void setBuffer(uint16_t *fb, int16_t w, int16_t h) {
    _fb = fb;
    setDimensions(w, h);
  }
  uint16_t *getFramebuffer() const { return _fb; }
  void writePixelPreclipped(int16_t x, int16_t y, uint16_t c) override {
    if (_fb) _fb[(int32_t)y * _width + x] = c;
  }
  void writeFillRectPreclipped(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    if (!_fb) return;
    for (int16_t r = 0; r < h; r++) {
      uint16_t *row = _fb + (int32_t)(y + r) * _width + x;
      for (int16_t i = 0; i < w; i++) row[i] = c;
    }
  }
 private:
  uint16_t *_fb = nullptr;
};

extern Arduino_GFX *gfx;

namespace screen {
constexpr int LONG_SIDE = 480;
int w = SCREEN_W, h = SCREEN_H;
int cx = w / 2, cy = h / 2;
bool isRound = false;
bool lying = false;

inline void setSize(int newW, int newH) {
  isRound = false;
  w  = newW;
  h  = newH;
  cx = w / 2;
  cy = h / 2;
}

inline void turn(bool ontoItsSide) {
  lying = ontoItsSide;
}

enum Shape : uint8_t { BIG, PORTRAIT, LANDSCAPE };
inline Shape shape() { return BIG; }
}

// 0xRRGGBB -> RGB565
constexpr uint16_t C(uint32_t h) {
  return ((h >> 8) & 0xF800) | ((h >> 5) & 0x07E0) | ((h >> 3) & 0x001F);
}

inline uint32_t mixRGB(uint32_t a, uint32_t b, float t) {
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  uint32_t out = 0;
  for (int s = 16; s >= 0; s -= 8) {
    int ca = (a >> s) & 255, cb = (b >> s) & 255;
    out |= (uint32_t)(ca + (cb - ca) * t + 0.5f) << s;
  }
  return out;
}
inline uint16_t mix(uint32_t a, uint32_t b, float t) { return C(mixRGB(a, b, t)); }

inline uint32_t blendRGB(uint32_t a, uint32_t b, int t) {
  uint32_t rb = a & 0xff00ff, g = a & 0x00ff00;
  rb += (((b & 0xff00ff) - rb) * t) >> 8;
  g += (((b & 0x00ff00) - g) * t) >> 8;
  return (rb & 0xff00ff) | (g & 0x00ff00);
}

struct Stop { float o; uint32_t c; };
inline uint32_t gradRGB(const Stop *s, int n, float t) {
  if (t <= s[0].o) return s[0].c;
  for (int i = 1; i < n; i++)
    if (t <= s[i].o) return mixRGB(s[i - 1].c, s[i].c, (t - s[i - 1].o) / (s[i].o - s[i - 1].o));
  return s[n - 1].c;
}

inline void qpt(float x0, float y0, float cx, float cy, float x1, float y1, float t, float &ox, float &oy) {
  float u = 1 - t;
  ox = u * u * x0 + 2 * u * t * cx + t * t * x1;
  oy = u * u * y0 + 2 * u * t * cy + t * t * y1;
}

inline void thickQuad(float x0, float y0, float cx, float cy, float x1, float y1, float w, uint16_t col) {
  float len = fabsf(x1 - x0) + fabsf(y1 - y0);
  int n = max(6, (int)(len / 3));
  int r = max(1, (int)(w / 2 + 0.5f));
  for (int i = 0; i <= n; i++) {
    float px, py;
    qpt(x0, y0, cx, cy, x1, y1, (float)i / n, px, py);
    gfx->fillCircle((int16_t)px, (int16_t)py, r, col);
  }
}

inline void leaf(float x0, float y0, float ax, float ay, float bx, float by, float x1, float y1, uint16_t col, int n = 6) {
  float pa[2], pb[2], qa[2], qb[2];
  qpt(x0, y0, ax, ay, x1, y1, 0, pa[0], pa[1]);
  qpt(x0, y0, bx, by, x1, y1, 0, pb[0], pb[1]);
  for (int i = 1; i <= n; i++) {
    float t = (float)i / n;
    qpt(x0, y0, ax, ay, x1, y1, t, qa[0], qa[1]);
    qpt(x0, y0, bx, by, x1, y1, t, qb[0], qb[1]);
    gfx->fillTriangle((int16_t)pa[0], (int16_t)pa[1], (int16_t)qa[0], (int16_t)qa[1], (int16_t)pb[0], (int16_t)pb[1], col);
    gfx->fillTriangle((int16_t)qa[0], (int16_t)qa[1], (int16_t)qb[0], (int16_t)qb[1], (int16_t)pb[0], (int16_t)pb[1], col);
    pa[0] = qa[0]; pa[1] = qa[1]; pb[0] = qb[0]; pb[1] = qb[1];
  }
}

inline void palm(float bx, float by, float lean, float h, uint16_t col, float k) {
  float tx = bx + lean, ty = by - h;
  thickQuad(bx, by, bx + lean * 0.2f, by - h * 0.55f, tx, ty, 6 * k, col);
  for (int i = 0; i < 7; i++) {
    float a = -PI + (i / 6.0f) * PI + (lean > 0 ? 0.15f : -0.15f);
    float L = (30 + (i % 2) * 7) * k;
    float ca = cosf(a), sa = sinf(a);
    float ex = tx + ca * L, ey = ty + sa * L * 0.55f + L * 0.35f * fabsf(ca);
    float mx = tx + ca * L * 0.5f, my = ty + sa * L * 0.5f;
    leaf(tx, ty, mx, my - 9 * k, mx, my - 2, ex, ey, col);
  }
  gfx->fillCircle((int16_t)tx, (int16_t)(ty + 3), max(1, (int)(4 * k)), col);
}

inline void topPalm(float cx, float cy, uint16_t col, uint16_t dot) {
  for (int i = 0; i < 8; i++) {
    float a = i * TWO_PI / 8 + 0.2f;
    leaf(cx, cy, cx + cosf(a + 0.3f) * 12, cy + sinf(a + 0.3f) * 12,
         cx + cosf(a - 0.3f) * 12, cy + sinf(a - 0.3f) * 12,
         cx + cosf(a) * 18, cy + sinf(a) * 18, col, 4);
  }
  gfx->fillCircle((int16_t)cx, (int16_t)cy, 2, dot);
}

inline void star(float cx, float cy, float r, uint16_t col) {
  static const float DX[10] = {0, 0.5878f, 0.9511f, 0.9511f, 0.5878f, 0, -0.5878f, -0.9511f, -0.9511f, -0.5878f};
  static const float DY[10] = {-1, -0.8090f, -0.3090f, 0.3090f, 0.8090f, 1, 0.8090f, 0.3090f, -0.3090f, -0.8090f};
  float px[10], py[10];
  for (int i = 0; i < 10; i++) {
    float q = (i % 2) ? r * 0.45f : r;
    px[i] = cx + DX[i] * q;
    py[i] = cy + DY[i] * q;
  }
  for (int i = 0; i < 10; i++) {
    int j = (i + 1) % 10;
    gfx->fillTriangle((int16_t)cx, (int16_t)cy, (int16_t)px[i], (int16_t)py[i], (int16_t)px[j], (int16_t)py[j], col);
  }
}

inline void outlinedStar(float cx, float cy, float r, uint16_t col, uint16_t edge) {
  star(cx, cy, r + 2, edge);
  star(cx, cy, r, col);
}

inline void edgeGlow(int thick, uint16_t col) {
  for (int i = 0; i < thick; i++) gfx->drawRect(i, i, screen::w - 2 * i, screen::h - 2 * i, col);
}

inline void edgeHalves(int thick, uint16_t left, uint16_t right) {
  int side = screen::h - 2 * thick, rest = screen::w - screen::cx;
  gfx->fillRect(0, 0, screen::cx, thick, left);
  gfx->fillRect(0, screen::h - thick, screen::cx, thick, left);
  gfx->fillRect(0, thick, thick, side, left);
  gfx->fillRect(screen::cx, 0, rest, thick, right);
  gfx->fillRect(screen::cx, screen::h - thick, rest, thick, right);
  gfx->fillRect(screen::w - thick, thick, thick, side, right);
}

inline void batteryIcon(int x, int y, int percent) {
  gfx->fillRoundRect(x, y, 20, 11, 2, C(0xffffff));
  gfx->fillRect(x + 20, y + 3, 2, 5, C(0xffffff));
  gfx->fillRect(x + 2, y + 2, 16, 7, C(0x0a0014));
  gfx->fillRect(x + 3, y + 3, 14 * percent / 100, 5, percent > 20 ? C(0x3ef0ff) : C(0xff2a40));
}

inline int wrapIndex(int i, int n) { return ((i % n) + n) % n; }
