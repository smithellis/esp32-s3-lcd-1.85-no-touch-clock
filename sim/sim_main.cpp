// Desktop preview of the clockface: renders exactly what the device would
// show (including RGB565 dithering) to PPM images.
//
//   ./sim/run.sh            -> sim/out/*.png
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../src/face.h"

static void save(const char *path) {
  std::vector<uint16_t> px(FACE_W * FACE_H);
  for (int y = 0; y < FACE_H; y += 24) face_render_rect(y / 24 % 2, 0, y, FACE_W, 24, px.data() + y * FACE_W);
  // the seconds bead is redrawn on its own every frame on the device; do the same here
  int x0, y0, x1, y1;
  face_seconds_bbox(&x0, &y0, &x1, &y1);
  x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > FACE_W ? FACE_W : x1; y1 = y1 > FACE_H ? FACE_H : y1;
  std::vector<uint16_t> part((x1 - x0) * (y1 - y0));
  face_render_rect(1, x0, y0, x1 - x0, y1 - y0, part.data());
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++)
      if (px[y * FACE_W + x] != part[(y - y0) * (x1 - x0) + (x - x0)]) { printf("partial redraw mismatch at %d,%d\n", x, y); exit(1); }
  FILE *f = fopen(path, "wb");
  fprintf(f, "P6\n%d %d\n255\n", FACE_W, FACE_H);
  for (int y = 0; y < FACE_H; y++)
    for (int x = 0; x < FACE_W; x++) {
      uint16_t be = px[y * FACE_W + x];
      uint16_t v = (uint16_t)((be << 8) | (be >> 8));
      float dx = x - 179.5f, dy = y - 179.5f;
      bool inside = dx * dx + dy * dy <= 180.0f * 180.0f;  // the glass is round
      uint8_t rgb[3] = {(uint8_t)(((v >> 11) & 31) * 255 / 31), (uint8_t)(((v >> 5) & 63) * 255 / 63),
                        (uint8_t)((v & 31) * 255 / 31)};
      if (!inside) rgb[0] = rgb[1] = rgb[2] = 38;
      fwrite(rgb, 1, 3, f);
    }
  fclose(f);
}

int main(int argc, char **argv) {
  bool use24 = argc > 1 && atoi(argv[1]) == 24;
  if (!face_init(malloc, use24, FACE_W * 24)) return 1;
  struct Shot {
    const char *name;
    FaceTime t;
  } shots[] = {
      {"0142_night", {1, 42, 17, 0.30f, 6, 28, 10, FACE_SYNCED, 0}},
      {"0710_dawn", {7, 10, 48, 0.60f, 1, 3, 2, FACE_SYNCED, 0}},
      {"1008_day", {10, 8, 36, 0.00f, 3, 9, 6, FACE_SYNCED, 0}},
      {"1259_noon", {12, 59, 58, 0.50f, 3, 23, 8, FACE_SYNCED, 0}},
      {"1836_dusk", {18, 36, 5, 0.80f, 5, 27, 10, FACE_SYNCED, 0}},
      {"2247_late", {22, 47, 29, 0.25f, 0, 31, 11, FACE_SYNCED, 0}},
      {"1200_wipe", {12, 0, 0, 0.70f, 4, 1, 0, FACE_SYNCED, 0}},
      {"syncing", {23, 45, 12, 0.10f, 5, 27, 10, FACE_SYNCING, 400}},
  };
  char path[256];
  uint8_t quiet[FACE_BANDS] = {0}, music[FACE_BANDS];
  for (int i = 0; i < FACE_BANDS; i++) {  // a plausible music spectrum: strong bass, a mid peak, fading treble
    float f = i / (float)(FACE_BANDS - 1);
    float v = 0.95f * expf(-f * 4.0f) + 0.7f * expf(-(f - 0.45f) * (f - 0.45f) * 40.0f) + 0.15f * (rand() % 100) / 100.0f;
    music[i] = (uint8_t)(255 * (v > 1 ? 1 : v));
  }
  for (auto &s : shots) {
    face_set_audio(quiet, 0);
    face_begin_frame(s.t);
    snprintf(path, sizeof path, "sim/out/%s.ppm", s.name);
    save(path);
  }
  face_set_audio(music, 200);
  face_begin_frame(shots[4].t);
  save("sim/out/sound_music.ppm");
  face_set_audio(quiet, 0);
  // rough timing
  auto t0 = std::chrono::steady_clock::now();
  FaceTime t = shots[2].t;
  for (int i = 0; i < 200; i++) {
    t.frac = (i % 30) / 30.0f;
    face_begin_frame(t);
    static uint16_t band[FACE_W * 24];
    for (int y = 0; y < FACE_H; y += 24) face_render_rect(y / 24 % 2, 0, y, FACE_W, 24, band);
  }
  auto dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  printf("full-frame render: %.2f ms on this machine\n", dt / 200);
  return 0;
}
