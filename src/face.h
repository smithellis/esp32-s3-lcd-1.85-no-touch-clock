// "Orbit" clockface renderer.
//
// Pure C++ with no hardware dependencies, so the same code runs on the ESP32
// and in the desktop simulator (sim/). It composes into a 24-bit frame and
// converts to the panel's big-endian RGB565 with ordered dithering.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define FACE_W 360
#define FACE_H 360

enum FaceStatus : uint8_t {
  FACE_SYNCED = 0,   // time came from the network
  FACE_SYNCING = 1,  // Wi-Fi configured, waiting for first sync
  FACE_NO_WIFI = 2,  // no credentials configured
};

struct FaceTime {
  int hour, minute, second;  // local time, hour 0-23
  float frac;                // fraction of the current second, 0..1
  int wday;                  // 0 = Sunday
  int mday;                  // 1-31
  int month;                 // 0 = January
  FaceStatus status;
  uint32_t uptime_ms;        // drives small animations
};

// `alloc_fast` must return fast (internal) RAM: about 45 KB of lookup tables
// plus FACE_SLOTS * max_rect_pixels * 4 bytes of scratch. Returns false if allocation fails.
bool face_init(void *(*alloc_fast)(size_t), bool use_24h, int max_rect_pixels);

// Sound spectrum for the next frame: FACE_BANDS values 0..255 from bass to
// treble, plus overall loudness 0..255. All zeros = a silent, ordinary clock.
#define FACE_BANDS 30
void face_set_audio(const uint8_t *bands, uint8_t level);

// Work out everything for this instant. Call once, then render rectangles.
void face_begin_frame(const FaceTime &t);

// Compose the rectangle (x0, y0, w, h) of the current frame into `out` as
// big-endian RGB565, w * h pixels. w * h must not exceed max_rect_pixels.
// Safe to call from two threads at once (e.g. one per CPU core) as long as
// each uses its own `slot` and nobody calls face_begin_frame meanwhile.
#define FACE_SLOTS 2
void face_render_rect(int slot, int x0, int y0, int w, int h, uint16_t *out);

// Bounding box (x1/y1 exclusive, not clipped) of the seconds bead this frame.
// It is the only thing that moves fast enough to need redrawing every frame.
void face_seconds_bbox(int *x0, int *y0, int *x1, int *y1);
