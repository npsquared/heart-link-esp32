// Desktop preview harness: compiles a sketch's drawing code (the part between
// "==== SCENE START" and "==== SCENE END") against a tiny fake of the
// Arduino_GFX drawing API, and renders frames to PPM images.
//
// The scene can see PREVIEW defined, to add demo-only code (#ifdef PREVIEW).
// It expects the scene to define:  void drawScene(float value, bool showText);
// Each command-line argument is one frame's `value`. Every second frame has
// the text hidden, to show the blink.
//
// Use preview.sh rather than building this by hand.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "glcdfont.h"  // the library's built-in 5x7 font (downloaded by preview.sh)

#define RGB565(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
#define DEG_TO_RAD 0.017453292519943295f
// The screen size comes from the sketch's own #define SCREEN_W / SCREEN_H
// (preview.sh passes them in); these are the defaults if it has none.
#ifndef SCREEN_W
#define SCREEN_W 172
#endif
#ifndef SCREEN_H
#define SCREEN_H 320
#endif
using std::max;
using std::min;

struct FakeGFX {
  uint16_t fb[SCREEN_W * SCREEN_H];
  int cx = 0, cy = 0, ts = 1;
  uint16_t tc = 0xFFFF;

  void px(int x, int y, uint16_t c) {
    if (x >= 0 && y >= 0 && x < SCREEN_W && y < SCREEN_H) fb[y * SCREEN_W + x] = c;
  }
  void fillScreen(uint16_t c) { for (auto &p : fb) p = c; }
  void drawPixel(int x, int y, uint16_t c) { px(x, y, c); }
  void drawFastHLine(int x, int y, int w, uint16_t c) { for (int i = 0; i < w; i++) px(x + i, y, c); }
  void drawFastVLine(int x, int y, int h, uint16_t c) { for (int j = 0; j < h; j++) px(x, y + j, c); }
  void drawLine(int x0, int y0, int x1, int y1, uint16_t c) {  // Bresenham
    int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
      px(x0, y0, c);
      if (x0 == x1 && y0 == y1) break;
      int e2 = 2 * err;
      if (e2 >= dy) { err += dy; x0 += sx; }
      if (e2 <= dx) { err += dx; y0 += sy; }
    }
  }
  void drawRect(int x, int y, int w, int h, uint16_t c) {
    drawFastHLine(x, y, w, c); drawFastHLine(x, y + h - 1, w, c);
    drawFastVLine(x, y, h, c); drawFastVLine(x + w - 1, y, h, c);
  }
  void drawCircle(int x0, int y0, int r, uint16_t c) {
    for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) {
      int d = i * i + j * j;
      if (d <= r * r + r && d > (r - 1) * (r - 1) + (r - 1)) px(x0 + i, y0 + j, c);
    }
  }
  void fillRect(int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) px(i, j, c);
  }
  void fillCircle(int x0, int y0, int r, uint16_t c) {
    for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++)
      if (i * i + j * j <= r * r + r) px(x0 + i, y0 + j, c);
  }
  void fillEllipse(int x0, int y0, int rx, int ry, uint16_t c) {
    if (rx < 1 || ry < 1) return;
    for (int j = -ry; j <= ry; j++) for (int i = -rx; i <= rx; i++)
      if ((float)i * i / (rx * rx) + (float)j * j / (ry * ry) <= 1.0f) px(x0 + i, y0 + j, c);
  }
  void fillRoundRect(int x, int y, int w, int h, int r, uint16_t c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
      int dx = i < x + r ? x + r - i : (i > x + w - 1 - r ? i - (x + w - 1 - r) : 0);
      int dy = j < y + r ? y + r - j : (j > y + h - 1 - r ? j - (y + h - 1 - r) : 0);
      if (dx * dx + dy * dy <= r * r) px(i, j, c);
    }
  }
  void drawRoundRect(int x, int y, int w, int h, int r, uint16_t c) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) {
      int dx = i < x + r ? x + r - i : (i > x + w - 1 - r ? i - (x + w - 1 - r) : 0);
      int dy = j < y + r ? y + r - j : (j > y + h - 1 - r ? j - (y + h - 1 - r) : 0);
      bool edge = i == x || i == x + w - 1 || j == y || j == y + h - 1;
      int d = dx * dx + dy * dy;
      if ((dx || dy) ? (d <= r * r && d > (r - 1) * (r - 1)) : edge) px(i, j, c);
    }
  }
  void fillTriangle(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t c) {
    int minx = min(x0, min(x1, x2)), maxx = max(x0, max(x1, x2));
    int miny = min(y0, min(y1, y2)), maxy = max(y0, max(y1, y2));
    auto e = [](int ax, int ay, int bx, int by, int qx, int qy) {
      return (long)(bx - ax) * (qy - ay) - (long)(by - ay) * (qx - ax);
    };
    for (int y = miny; y <= maxy; y++) for (int x = minx; x <= maxx; x++) {
      long a = e(x0, y0, x1, y1, x, y), b = e(x1, y1, x2, y2, x, y), d = e(x2, y2, x0, y0, x, y);
      if ((a >= 0 && b >= 0 && d >= 0) || (a <= 0 && b <= 0 && d <= 0)) px(x, y, c);
    }
  }
  // Angles in degrees, 0 = right, 90 = down (same convention as Arduino_GFX)
  void fillArc(int x0, int y0, int r1, int r2, float s, float e, uint16_t c) {
    for (int j = -r1; j <= r1; j++) for (int i = -r1; i <= r1; i++) {
      int d = i * i + j * j;
      if (d > r1 * r1 + r1 || d < (r2 - 1) * (r2 - 1) + (r2 - 1)) continue;
      float a = atan2f(j, i) / DEG_TO_RAD;
      if (a < 0) a += 360;
      if (a >= s && a <= e) px(x0 + i, y0 + j, c);
    }
  }
  uint16_t *getFramebuffer() { return fb; }   // like Arduino_Canvas: the frame in memory
  void setTextSize(int s) { ts = s; }
  void setTextColor(uint16_t c) { tc = c; }
  void setCursor(int x, int y) { cx = x; cy = y; }
  void getTextBounds(const char *s, int x, int y, int16_t *bx, int16_t *by, uint16_t *bw, uint16_t *bh) {
    *bx = x; *by = y; *bw = strlen(s) * 6 * ts; *bh = 8 * ts;
  }
  void print(const char *s) {
    for (; *s; s++) {
      unsigned char ch = *s;
      for (int col = 0; col < 5; col++) {
        unsigned char line = font[ch * 5 + col];
        for (int row = 0; row < 8; row++)
          if (line & (1 << row)) fillRect(cx + col * ts, cy + row * ts, ts, ts, tc);
      }
      cx += 6 * ts;
    }
  }
};

FakeGFX fake;
FakeGFX *gfx = &fake;

#define PREVIEW  // lets a sketch add preview-only demo code with #ifdef PREVIEW
#include "scene.inc"  // extracted from the sketch by preview.sh

static void savePPM(const char *fn) {
  FILE *f = fopen(fn, "wb");
  fprintf(f, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
  for (auto p : fake.fb) {
    unsigned char rgb[3] = {(unsigned char)((p >> 11) << 3),
                            (unsigned char)(((p >> 5) & 0x3F) << 2),
                            (unsigned char)((p & 0x1F) << 3)};
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    drawScene(atof(argv[i]), i % 2 == 1);
    char fn[64];
    snprintf(fn, sizeof fn, "frame%d.ppm", i - 1);
    savePPM(fn);
  }
  return 0;
}
