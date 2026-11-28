// The framework builds everything for size (-Os wins over project flags), so
// ask for speed here: this file is the entire per-frame workload.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O3")
#endif

#include "face.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "font_data.h"

// ---------------------------------------------------------------- geometry
static const float CX = (FACE_W - 1) * 0.5f;
static const float CY = (FACE_H - 1) * 0.5f;
static const float TWO_PI = 6.28318530718f;

static const float TICK_R_OUT = 176.0f;    // outer end of the second ticks
static const float TICK_R_IN = 168.0f;     // inner end, minor ticks
static const float TICK_R_IN_MAJ = 163.5f; // inner end, 5-second ticks
static const float BAR_R_OUT = 166.5f;     // sound bars grow inward from just inside the ticks
static const float BAR_R_IN = 156.5f;      // ...to here at full strength
static const float SEC_R = 172.0f;         // orbit of the seconds comet
static const float MIN_R = 150.0f;         // minute ring centre radius
static const float HOUR_R = 133.0f;        // hour ring centre radius
static const float RING_HW = 4.0f;         // ring half width
static const uint32_t TICK_MIN = 0x2A3040, TICK_MAJ = 0x566078;  // unlit tick colours

// ------------------------------------------------------------------ colour
struct RGB {
  float r, g, b;
};
static inline RGB mix(RGB a, RGB b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
static inline RGB scale(RGB a, float s) { return {a.r * s, a.g * s, a.b * s}; }
static inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static inline uint32_t pack(RGB c) {
  int r = (int)(c.r + 0.5f), g = (int)(c.g + 0.5f), b = (int)(c.b + 0.5f);
  if (r > 255) r = 255;
  if (g > 255) g = 255;
  if (b > 255) b = 255;
  if (r < 0) r = 0;
  if (g < 0) g = 0;
  if (b < 0) b = 0;
  return (uint32_t)((r << 16) | (g << 8) | b);
}
static inline RGB hex(uint32_t v) {
  return {(float)((v >> 16) & 255), (float)((v >> 8) & 255), (float)(v & 255)};
}
// lerp two packed colours, a in 0..256
static inline uint32_t lerp32(uint32_t c0, uint32_t c1, uint32_t a) {
  uint32_t rb0 = c0 & 0xFF00FF, g0 = c0 & 0x00FF00;
  uint32_t rb1 = c1 & 0xFF00FF, g1 = c1 & 0x00FF00;
  uint32_t rb = (rb0 + (((rb1 - rb0) * a) >> 8)) & 0xFF00FF;
  uint32_t g = (g0 + (((g1 - g0) * a) >> 8)) & 0x00FF00;
  return rb | g;
}
// saturating add of c1*a (a in 0..256) onto c0
static inline uint32_t add32(uint32_t c0, uint32_t c1, uint32_t a) {
  uint32_t r = ((c0 >> 16) & 255) + ((((c1 >> 16) & 255) * a) >> 8);
  uint32_t g = ((c0 >> 8) & 255) + ((((c1 >> 8) & 255) * a) >> 8);
  uint32_t b = (c0 & 255) + (((c1 & 255) * a) >> 8);
  if (r > 255) r = 255;
  if (g > 255) g = 255;
  if (b > 255) b = 255;
  return (r << 16) | (g << 8) | b;
}

// The palette drifts through the day: three accent colours per keyframe.
struct Palette {
  RGB a, b, c;
};
static const uint32_t KEYS[4][3] = {
    {0x4433FF, 0x8B5CFF, 0x38B6FF},  // 00:00 night  - indigo / violet / blue
    {0xFF3D7F, 0xFF8A3D, 0xFFD45E},  // 06:00 dawn   - rose / orange / gold
    {0x00B4FF, 0x1FE5C0, 0xB8FF5A},  // 12:00 day    - sky / teal / lime
    {0xFF5A36, 0xFF3D9E, 0xB266FF},  // 18:00 dusk   - ember / magenta / purple
};
static Palette palette_at(float hours) {
  float p = hours / 6.0f;
  int i = (int)p;
  float f = p - i;
  f = f * f * (3 - 2 * f);  // ease between keyframes
  const uint32_t *k0 = KEYS[i & 3], *k1 = KEYS[(i + 1) & 3];
  return {mix(hex(k0[0]), hex(k1[0]), f), mix(hex(k0[1]), hex(k1[1]), f),
          mix(hex(k0[2]), hex(k1[2]), f)};
}

// ------------------------------------------------------------------ layout
// External RAM on this board is slow to read (a few MB/s), so nothing here
// keeps a full frame buffer. Instead any rectangle of the face can be composed
// from scratch into a small internal buffer: a procedural background, the
// pre-computed ring pixel lists that fall inside it, text and beads.
//
// The rings are symmetric, so only the top-right quadrant is stored and the
// other three are mirrored from it. That keeps the tables small enough for
// fast internal RAM.
struct RingPx {
  uint16_t x;    // column (>= 180)
  uint16_t ang;  // clockwise angle from 12 o'clock, 0..16384 within the quadrant
  uint8_t cov;   // coverage 0..255
  uint8_t depth; // ticks: 1 = major. bars: distance in from the outer end, quarter pixels
};
static const int QUAD = FACE_H / 2;
struct PxList {
  RingPx *px;             // sorted by row, then column
  int32_t row[QUAD + 1];  // row[y]..row[y+1] are the entries on row y (y < 180)
};

static PxList g_min, g_hour, g_ticks, g_trail, g_bars;
static uint32_t g_grad[256];   // background colour by squared radius
static uint16_t *g_bg565;       // the same, already dithered for the panel: [radius index][y&3][x&3]
static int16_t g_half[FACE_H];  // half-width of the visible circle on each row
static uint32_t *g_scratch[FACE_SLOTS];  // one scratch buffer per render thread
static int g_buf_px;
static bool g_24h;

// The rectangle being composed. Passed around rather than global so two
// cores can render different rectangles of the same frame at once.
struct Ctx {
  uint32_t *buf;
  int x0, y0, w, h;
};
// Background pixels are stored as a tag plus their gradient index until
// something draws on them, so untouched ones convert with a single lookup.
static const uint32_t BG_TAG = 0x80000000u;
static uint16_t to_panel(uint32_t c, int x, int y);
static inline uint16_t to_panel_d(uint32_t c, uint32_t d);
extern const uint32_t DITHER[4][4];
static inline uint32_t *row_ptr(const Ctx &C, int y) { return C.buf + (y - C.y0) * C.w - C.x0; }  // index with absolute x

static inline uint16_t angle16(float dx, float dy) {
  float a = atan2f(dx, -dy);
  if (a < 0) a += TWO_PI;
  int v = (int)(a * (65536.0f / TWO_PI));
  return (uint16_t)(v > 65535 ? 65535 : v);
}

// One pass over the quadrant; `out` is null for the counting pass.
template <typename F>
static int scan(PxList &l, RingPx *out, F coverage) {
  int n = 0;
  for (int y = 0; y < QUAD; y++) {
    l.row[y] = n;
    for (int x = FACE_W / 2; x < FACE_W; x++) {
      float dx = x - CX, dy = y - CY;
      float r2 = dx * dx + dy * dy;
      if (r2 < 120.0f * 120.0f || r2 > 180.0f * 180.0f) continue;  // all rings live out here
      uint16_t ang = 0;
      uint8_t depth = 0;
      float c = coverage(dx, dy, sqrtf(r2), ang, depth);
      if (c <= 0.004f) continue;
      if (out) out[n] = {(uint16_t)x, ang, (uint8_t)(clamp01(c) * 255.0f + 0.5f), depth};
      n++;
    }
  }
  l.row[QUAD] = n;
  return n;
}

template <typename F>
static bool build(PxList &l, void *(*alloc)(size_t), F coverage) {
  int n = scan(l, nullptr, coverage);
  l.px = (RingPx *)alloc(sizeof(RingPx) * (n ? n : 1));
  if (!l.px) return false;
  scan(l, l.px, coverage);
  return true;
}

bool face_init(void *(*alloc_fast)(size_t), bool use_24h, int max_rect_pixels) {
  g_24h = use_24h;
  g_buf_px = max_rect_pixels;
  for (int i = 0; i < FACE_SLOTS; i++) {
    g_scratch[i] = (uint32_t *)alloc_fast((size_t)max_rect_pixels * 4);
    if (!g_scratch[i]) return false;
  }

  auto ring = [](float r0) {
    return [r0](float dx, float dy, float r, uint16_t &ang, uint8_t &) -> float {
      float c = RING_HW + 0.5f - fabsf(r - r0);
      if (c <= 0) return 0;
      ang = angle16(dx, dy);
      return c;
    };
  };
  auto ticks = [](float dx, float dy, float r, uint16_t &ang, uint8_t &depth) -> float {
    if (r < TICK_R_IN_MAJ - 2 || r > TICK_R_OUT + 2) return 0;
    float a = atan2f(dx, -dy);
    if (a < 0) a += TWO_PI;
    int k = (int)floorf(a / (TWO_PI / 60) + 0.5f);
    float ta = k * (TWO_PI / 60);
    bool major = (k % 5) == 0;
    float hw = major ? 1.5f : 0.9f;
    float ri = (major ? TICK_R_IN_MAJ : TICK_R_IN) + hw, ro = TICK_R_OUT - hw;
    // distance to the tick's centre line segment (a capsule)
    float ux = sinf(ta), uy = -cosf(ta);
    float along = dx * ux + dy * uy;
    float perp = dx * uy - dy * ux;
    float cl = along < ri ? ri : (along > ro ? ro : along);
    float d = sqrtf((along - cl) * (along - cl) + perp * perp);
    depth = major;
    ang = (uint16_t)((k * 65536) / 60);  // the whole tick lights as one
    return hw + 0.5f - d;
  };
  auto trail = [](float dx, float dy, float r, uint16_t &ang, uint8_t &) -> float {
    float c = 1.3f + 0.5f - fabsf(r - SEC_R);
    if (c <= 0) return 0;
    ang = angle16(dx, dy);
    return c;
  };
  // One bar per tick for the sound spectrum, stored at full length and
  // trimmed to the current level each frame.
  auto bars = [](float dx, float dy, float r, uint16_t &ang, uint8_t &depth) -> float {
    if (r < BAR_R_IN - 2 || r > BAR_R_OUT + 2) return 0;
    float a = atan2f(dx, -dy);
    if (a < 0) a += TWO_PI;
    int k = (int)floorf(a / (TWO_PI / 60) + 0.5f);
    float ta = k * (TWO_PI / 60);
    const float hw = 1.7f;
    float ux = sinf(ta), uy = -cosf(ta);
    float along = dx * ux + dy * uy;
    float perp = dx * uy - dy * ux;
    if (along < BAR_R_IN || along > BAR_R_OUT + 0.5f) return 0;
    float dep = (BAR_R_OUT - along) * 4.0f;
    depth = (uint8_t)(dep < 0 ? 0 : dep + 0.5f);
    ang = (uint16_t)((k * 65536) / 60);
    return hw + 0.5f - fabsf(perp);
  };
  if (!build(g_bars, alloc_fast, bars)) return false;
  if (!build(g_min, alloc_fast, ring(MIN_R)) || !build(g_hour, alloc_fast, ring(HOUR_R)) ||
      !build(g_ticks, alloc_fast, ticks) || !build(g_trail, alloc_fast, trail))
    return false;

  // Soft radial background, indexed by (2r)^2 / 1024.
  const RGB centre = hex(0x10141F), edge = hex(0x030408);
  for (int i = 0; i < 256; i++) {
    float t = clamp01(sqrtf(i * 1024.0f) * 0.5f / 180.0f);
    g_grad[i] = pack(mix(centre, edge, t * t * (3 - 2 * t)));
  }
  // Most pixels in any rectangle are plain background, so their final panel
  // values are worked out once here.
  g_bg565 = (uint16_t *)alloc_fast(256 * 16 * sizeof(uint16_t));
  if (!g_bg565) return false;
  for (int i = 0; i < 256; i++)
    for (int j = 0; j < 16; j++) g_bg565[i * 16 + j] = to_panel(g_grad[i], j & 3, j >> 2);
  for (int y = 0; y < FACE_H; y++) {
    float dy = y - CY, h2 = 180.0f * 180.0f - dy * dy;
    g_half[y] = (int16_t)(h2 > 0 ? sqrtf(h2) + 1.0f : 0);
  }
  return true;
}

// -------------------------------------------------------------- frame state
// Everything that depends only on the time is worked out once per frame.
struct Bead {
  float x, y, core_r, halo_r;
  uint32_t halo, core;
};
struct TextRun {
  const Font *font;
  char s[24];
  int x, baseline, tracking;
  uint32_t c_top, c_bot, alpha;
  int colon_lift;        // big font only: raise ':' to the middle of the digits
  uint32_t colon_alpha;
};
static struct {
  uint32_t arc_lut[2][256];  // hour, minute
  uint32_t start[2], head[2], k[2];
  uint32_t sec_head, sec_lit, sec_trail;
  int32_t bar_len[60];    // current length of each sound bar, quarter pixels
  uint32_t bar_tip[60];   // colour at its inner tip
  uint32_t bar_root;      // colour at its outer end
  bool bars_on;
  Bead beads[3];
  TextRun text[3];
} F;
static uint8_t g_tail[256];
static float g_arc_gain[256];
static float g_sqrt[1025];  // sqrt(i / 1024)
static uint8_t g_bands[FACE_BANDS];  // sound spectrum, 0..255 per band
static uint8_t g_level;              // overall loudness 0..255

void face_set_audio(const uint8_t *bands, uint8_t level) {
  memcpy(g_bands, bands, FACE_BANDS);
  g_level = level;
}
static const uint32_t TRACK = 0x161B28;

static const Glyph *find_glyph(const Font &f, char ch) {
  for (int i = 0; i < f.count; i++)
    if (f.glyphs[i].ch == (uint16_t)(uint8_t)ch) return &f.glyphs[i];
  return nullptr;
}
static int text_width(const Font &f, const char *s, int tracking) {
  int w = 0;
  for (; *s; s++) {
    const Glyph *g = find_glyph(f, *s);
    if (g) w += g->adv + tracking;
  }
  return w - tracking;
}
static void set_text(TextRun &r, const Font &f, int cx, int baseline, int tracking, uint32_t c_top, uint32_t c_bot,
                     uint32_t alpha) {
  r.font = &f;
  r.x = cx - text_width(f, r.s, tracking) / 2;
  r.baseline = baseline;
  r.tracking = tracking;
  r.c_top = c_top;
  r.c_bot = c_bot;
  r.alpha = alpha;
  r.colon_lift = 0;
  r.colon_alpha = alpha;
}
static void set_bead(Bead &b, float turns, float radius, float core_r, float halo_r, RGB colour) {
  float a = turns * TWO_PI;
  b.x = CX + sinf(a) * radius;
  b.y = CY - cosf(a) * radius;
  b.core_r = core_r;
  b.halo_r = halo_r;
  b.halo = pack(colour);
  b.core = pack(mix(colour, hex(0xFFFFFF), 0.82f));
}

void face_begin_frame(const FaceTime &t) {
  static bool once = false;
  if (!once) {
    for (int i = 0; i < 256; i++) {
      float d = i / 256.0f;  // turns behind the seconds head
      float v = d < 0.42f ? powf(1.0f - d / 0.42f, 2.2f) : 0.0f;
      g_tail[i] = (uint8_t)(v * 255.0f + 0.5f);
      g_arc_gain[i] = 0.22f + 0.78f * powf(i / 255.0f, 1.7f);
    }
    for (int i = 0; i <= 1024; i++) g_sqrt[i] = sqrtf(i / 1024.0f);
    once = true;
  }
  // Until the time is known (no network sync yet and nothing in the onboard
  // clock) show dashes and empty rings rather than a guess. The seconds comet
  // still circles so the face is visibly alive.
  const bool known = t.status == FACE_SYNCED;
  const float sec = known ? t.second + t.frac : (t.uptime_ms % 60000) / 1000.0f;
  const float min_f = known ? (t.minute + sec / 60.0f) / 60.0f : 0.0f;  // 0..1 around the dial
  const float hour_f = known ? ((t.hour % 12) + t.minute / 60.0f + sec / 3600.0f) / 12.0f : 0.0f;
  const float sec_f = sec / 60.0f;
  const Palette pal = palette_at(t.hour + t.minute / 60.0f + sec / 3600.0f);

  // Arcs run from 12 o'clock to the head, brightening toward it. At the top
  // of the hour the full ring wipes away clockwise instead of vanishing.
  auto arc = [](int i, float turns, float into_s, RGB c_tail, RGB c_head) {
    for (int j = 0; j < 256; j++) {
      float u = j / 255.0f;
      F.arc_lut[i][j] = pack(scale(mix(c_tail, c_head, u), g_arc_gain[j]));
    }
    F.start[i] = 0;
    F.head[i] = (uint32_t)(turns * 65536.0f);
    const float dur = 1.6f;
    if (into_s < dur) {
      float u = into_s / dur;
      F.start[i] = (uint32_t)(u * u * (3 - 2 * u) * 65536.0f);
      F.head[i] = 65536;
    }
    F.k[i] = F.head[i] > 0 ? (255u << 16) / F.head[i] : 0;
  };
  arc(0, hour_f, known ? (t.hour % 12) * 3600 + t.minute * 60 + sec : 1e9f, pal.a, pal.b);
  arc(1, min_f, known ? t.minute * 60 + sec : 1e9f, pal.b, pal.c);

  F.sec_head = (uint32_t)(sec_f * 65536.0f) & 0xFFFF;
  F.sec_lit = pack(mix(pal.c, hex(0xFFFFFF), 0.35f));
  F.sec_trail = pack(pal.c);

  // Sound: a bar grows inward from each tick with one band of the spectrum,
  // bass at 6 o'clock rising to treble at 12 on both sides.
  const uint32_t tip_lo = pack(mix(pal.c, hex(0xFFFFFF), 0.10f)), tip_hi = pack(mix(pal.b, hex(0xFFFFFF), 0.45f));
  F.bar_root = pack(scale(pal.c, 0.55f));
  F.bars_on = false;
  for (int k = 0; k < 60; k++) {
    int m = k <= 30 ? k : 60 - k;  // 0 at the top, 30 at the bottom
    int amp = g_bands[(30 - m) * (FACE_BANDS - 1) / 30];
    F.bar_len[k] = (int32_t)((BAR_R_OUT - BAR_R_IN) * 4.0f * amp / 255.0f);
    F.bar_tip[k] = lerp32(tip_lo, tip_hi, amp);
    if (amp > 2) F.bars_on = true;
  }
  const float swell = 1.0f + 0.45f * g_level / 255.0f;  // bead halos swell with loudness
  set_bead(F.beads[0], hour_f, HOUR_R, 6.0f, known ? 19.0f * swell : 0.0f, pal.b);  // radius 0 hides it
  set_bead(F.beads[1], min_f, MIN_R, 6.0f, known ? 19.0f * swell : 0.0f, pal.c);
  set_bead(F.beads[2], sec_f, SEC_R, 2.8f, 13.0f * swell, pal.c);

  // --- centre text
  static const char *const DAYS[] = {"SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"};
  static const char *const MONTHS[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                       "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
  const int cx = (int)(CX + 0.5f);
  const int base = (int)CY + font_big.cap / 2 + 1;
  const uint32_t white = 0xF6F8FF;
  const uint32_t tint = pack(mix(hex(white), pal.b, 0.38f));

  TextRun &time_run = F.text[0];
  if (!known) {
    snprintf(time_run.s, sizeof time_run.s, "--:--");
  } else if (g_24h) {
    snprintf(time_run.s, sizeof time_run.s, "%02d:%02d", t.hour, t.minute);
  } else {
    int h = t.hour % 12;
    snprintf(time_run.s, sizeof time_run.s, "%d:%02d", h ? h : 12, t.minute);
  }
  set_text(time_run, font_big, cx, base, 0, white, tint, 256);
  const Glyph *colon = find_glyph(font_big, ':');
  time_run.colon_lift = colon ? (colon->yo + colon->h / 2) + font_big.cap / 2 : 0;
  time_run.colon_alpha = (uint32_t)(70 + 186 * (0.5f + 0.5f * cosf(t.frac * TWO_PI)));  // breathes each second

  // Line above: weekday, or connection status until the first sync.
  TextRun &top = F.text[1];
  const int top_base = base - font_big.cap - 20;
  if (t.status == FACE_SYNCED) {
    uint32_t c = pack(mix(pal.c, hex(0xFFFFFF), 0.15f));
    snprintf(top.s, sizeof top.s, "%s", DAYS[t.wday % 7]);
    set_text(top, font_small, cx, top_base, 4, c, c, 256);
  } else {
    float pulse = 0.5f + 0.5f * sinf((t.uptime_ms % 1600) * (TWO_PI / 1600.0f));
    snprintf(top.s, sizeof top.s, "%s", t.status == FACE_SYNCING ? "SYNCING" : "NO WIFI");
    set_text(top, font_small, cx, top_base, 4, 0xFFB347, 0xFFB347, (uint32_t)(110 + 146 * pulse));
  }

  // Line below: date, plus AM/PM in 12-hour mode.
  TextRun &bot = F.text[2];
  if (!known)
    bot.s[0] = 0;
  else if (g_24h)
    snprintf(bot.s, sizeof bot.s, "%s %d", MONTHS[t.month % 12], t.mday);
  else
    snprintf(bot.s, sizeof bot.s, "%s %d  %s", MONTHS[t.month % 12], t.mday, t.hour < 12 ? "AM" : "PM");
  set_text(bot, font_small, cx, base + 20 + font_small.cap, 3, 0x8E97AB, 0x8E97AB, 256);
}

void face_seconds_bbox(int *x0, int *y0, int *x1, int *y1) {
  const Bead &b = F.beads[2];
  *x0 = (int)floorf(b.x - b.halo_r);
  *y0 = (int)floorf(b.y - b.halo_r);
  *x1 = (int)ceilf(b.x + b.halo_r) + 1;
  *y1 = (int)ceilf(b.y + b.halo_r) + 1;
}

// ------------------------------------------------------- rectangle compose
// Columns of row y inside the round glass, clipped to the rectangle.
static inline void visible_span(const Ctx &C, int y, int &xa, int &xb) {
  xa = FACE_W / 2 - g_half[y];
  xb = FACE_W / 2 + g_half[y];
  if (xa < C.x0) xa = C.x0;
  if (xb > C.x0 + C.w) xb = C.x0 + C.w;
}

static void fill_background(const Ctx &C) {
  for (int y = C.y0; y < C.y0 + C.h; y++) {
    int xa, xb;
    visible_span(C, y, xa, xb);
    uint32_t *dst = row_ptr(C, y);
    int Y = 2 * y - (FACE_H - 1);
    int X = 2 * xa - (FACE_W - 1);
    int r2 = X * X + Y * Y;
    for (int x = xa; x < xb; x++) {
      dst[x] = BG_TAG | (uint32_t)(r2 < 256 * 1024 ? r2 >> 10 : 255);
      r2 += 4 * X + 4;  // (X+2)^2 - X^2
      X += 2;
    }
  }
}

// Visit every stored pixel that falls in the current rectangle, unfolding the
// quadrant into all four. fn(angle 0..65535, entry, pixel).
template <typename F2>
static inline void for_each_px(const Ctx &C, const PxList &l, F2 fn) {
  const int xa = C.x0, xb = C.x0 + C.w;
  for (int y = C.y0; y < C.y0 + C.h; y++) {
    const bool bottom = y >= QUAD;
    const int ys = bottom ? FACE_H - 1 - y : y;
    uint32_t *row = row_ptr(C, y);
    const RingPx *p = l.px + l.row[ys], *end = l.px + l.row[ys + 1];
    for (; p < end; p++) {
      const int xr = p->x, xl = FACE_W - 1 - xr;
      if (xr >= xa && xr < xb) {
        uint32_t &px = row[xr];
        if (px >> 24) px = g_grad[px & 255];
        fn((uint16_t)(bottom ? 32768 - p->ang : p->ang), *p, px);
      }
      if (xl >= xa && xl < xb) {
        uint32_t &px = row[xl];
        if (px >> 24) px = g_grad[px & 255];
        fn((uint16_t)(bottom ? 32768 + p->ang : 0 - p->ang), *p, px);
      }
    }
  }
}

static void draw_arc(const Ctx &C, const PxList &l, int i, float radius) {
  const int32_t slope = (int32_t)(TWO_PI * radius * 256.0f);  // 256 * pixels along the arc per turn
  const int32_t start = (int32_t)F.start[i], head = (int32_t)F.head[i];
  const uint32_t k = F.k[i];
  const uint32_t *lut = F.arc_lut[i];
  for_each_px(C, l, [=](uint16_t ang, const RingPx &p, uint32_t &px) {
    const int32_t d_head = head - (int32_t)ang, d_tail = (int32_t)ang - start;
    const int32_t d = d_head < d_tail ? d_head : d_tail;  // angle inside the arc, from its nearer end
    if (d <= -256) {
      px = p.cov == 255 ? TRACK : lerp32(px, TRACK, p.cov + 1);
      return;
    }
    uint32_t li = ((uint32_t)ang * k) >> 16;
    const uint32_t c = lut[li > 255 ? 255 : li];
    if (d >= 256 && p.cov == 255) {
      px = c;  // fully lit, fully covered: the common case
      return;
    }
    int32_t e = ((d * (slope >> 8)) >> 8) + 128;  // soft edge, one pixel wide
    if (e > 256) e = 256;
    px = lerp32(px, TRACK, p.cov + 1);
    if (e > 0) px = lerp32(px, c, ((p.cov + 1) * e) >> 8);
  });
}

// Seconds: a thin trail and the ticks glow behind the comet head, then fade.
static void draw_seconds(const Ctx &C) {
  const uint32_t head = F.sec_head, lit = F.sec_lit, trail = F.sec_trail;
  for_each_px(C, g_trail, [=](uint16_t ang, const RingPx &p, uint32_t &px) {
    uint32_t glow = g_tail[(uint16_t)(head - ang) >> 8];
    glow = (glow * glow) >> 8;  // the trail fades faster than the ticks
    if (glow) px = lerp32(px, trail, ((p.cov + 1) * glow * 230) >> 16);
  });
  if (F.bars_on) {
    for_each_px(C, g_bars, [=](uint16_t ang, const RingPx &p, uint32_t &px) {
      const int k = (((uint32_t)ang * 60 + 32768) >> 16) % 60;
      const int32_t len = F.bar_len[k];
      int32_t a = (len - (int32_t)p.depth) * 64 + 128;  // trim to the current length, soft tip
      if (a <= 0) return;
      if (a > 256) a = 256;
      uint32_t c = lerp32(F.bar_root, F.bar_tip[k], (uint32_t)p.depth * 256 / (uint32_t)(len + 4));
      px = lerp32(px, c, ((p.cov + 1) * a) >> 8);
    });
  }
  for_each_px(C, g_ticks, [=](uint16_t ang, const RingPx &p, uint32_t &px) {
    uint32_t glow = g_tail[(uint16_t)(head - ang) >> 8];
    px = lerp32(px, lerp32(p.depth ? TICK_MAJ : TICK_MIN, lit, glow + (glow >> 7)), p.cov + 1);
  });
}

// A glowing bead: solid core with a soft additive halo.
static void draw_bead(const Ctx &C, const Bead &b) {
  if (b.halo_r <= 0) return;
  int x0 = (int)floorf(b.x - b.halo_r), x1 = (int)ceilf(b.x + b.halo_r) + 1;
  int y0 = (int)floorf(b.y - b.halo_r), y1 = (int)ceilf(b.y + b.halo_r) + 1;
  if (x0 < C.x0) x0 = C.x0;
  if (y0 < C.y0) y0 = C.y0;
  if (x1 > C.x0 + C.w) x1 = C.x0 + C.w;
  if (y1 > C.y0 + C.h) y1 = C.y0 + C.h;
  const float h2 = b.halo_r * b.halo_r, to_idx = 1024.0f / h2;
  for (int y = y0; y < y1; y++) {
    uint32_t *row = row_ptr(C, y);
    for (int x = x0; x < x1; x++) {
      float dx = x - b.x, dy = y - b.y;
      float d2 = dx * dx + dy * dy;
      if (d2 >= h2) continue;
      const float u = g_sqrt[(int)(d2 * to_idx)];  // distance as a fraction of the halo radius
      const float h = 1.0f - u;
      uint32_t px = row[x];
      if (px >> 24) px = g_grad[px & 255];
      px = add32(px, b.halo, (uint32_t)(h * h * h * 190.0f));
      float c = b.core_r + 0.5f - u * b.halo_r;
      if (c > 0) px = lerp32(px, b.core, (uint32_t)((c > 1 ? 1 : c) * 256.0f));
      row[x] = px;
    }
  }
}

static void draw_text(const Ctx &C, const TextRun &r) {
  const Font &f = *r.font;
  // quick reject on the vertical extent
  if (r.baseline + 10 < C.y0 || r.baseline - f.cap - 10 - r.colon_lift >= C.y0 + C.h) return;
  int pen = r.x;
  for (const char *s = r.s; *s; s++) {
    const Glyph *g = find_glyph(f, *s);
    if (!g) continue;
    const bool colon = *s == ':';
    // In the big time, ':' and '-' are raised to the middle of the digits.
    const int dash_lift = (*s == '-' && r.colon_lift) ? (g->yo + g->h / 2) + f.cap / 2 : 0;
    const int baseline = r.baseline - (colon ? r.colon_lift : dash_lift);
    const uint32_t alpha = colon ? r.colon_alpha : r.alpha;
    const int gx = pen + g->xo, gy = baseline + g->yo;
    pen += g->adv + r.tracking;
    if (gx >= C.x0 + C.w || gx + g->w <= C.x0) continue;
    const uint8_t *src = f.data + g->off;
    for (int row = 0; row < g->h; row++) {
      int y = gy + row;
      if (y < C.y0 || y >= C.y0 + C.h) continue;
      int grad = colon ? 256 : (g->yo + row + f.cap) * 256 / (f.cap ? f.cap : 1);
      grad = grad < 0 ? 0 : (grad > 256 ? 256 : grad);
      const uint32_t col = lerp32(r.c_top, r.c_bot, grad);
      uint32_t *dst = row_ptr(C, y);
      const uint8_t *a = src + row * g->w;
      int c0 = gx < C.x0 ? C.x0 - gx : 0;
      int c1 = gx + g->w > C.x0 + C.w ? C.x0 + C.w - gx : g->w;
      for (int c = c0; c < c1; c++)
        if (a[c]) {
          uint32_t px = dst[gx + c];
          if (px >> 24) px = g_grad[px & 255];
          dst[gx + c] = lerp32(px, col, ((a[c] + 1) * alpha) >> 8);
        }
    }
  }
}

void face_render_rect(int slot, int x0, int y0, int w, int h, uint16_t *out) {
  if (w <= 0 || h <= 0 || w * h > g_buf_px || slot < 0 || slot >= FACE_SLOTS) return;
  const Ctx C = {g_scratch[slot], x0, y0, w, h};

  fill_background(C);
  draw_arc(C, g_hour, 0, HOUR_R);
  draw_arc(C, g_min, 1, MIN_R);
  draw_seconds(C);
  for (const TextRun &r : F.text) draw_text(C, r);
  for (const Bead &b : F.beads) draw_bead(C, b);  // last, so the glow sits on top

  // To the panel's format. Pixels nothing drew on take the precomputed
  // background value; the rest are converted individually.
  for (int y = y0; y < y0 + h; y++, out += w) {
    int xa, xb;
    visible_span(C, y, xa, xb);
    if (xa >= xb) {
      memset(out, 0, (size_t)w * 2);
      continue;
    }
    if (xa > x0) memset(out, 0, (size_t)(xa - x0) * 2);  // outside the glass
    if (xb < x0 + w) memset(out + (xb - x0), 0, (size_t)(x0 + w - xb) * 2);
    const uint32_t *src = row_ptr(C, y);
    uint16_t *dst = out - x0;
    const uint16_t *bg = g_bg565 + ((y & 3) << 2);
    const uint32_t *dith = DITHER[y & 3];
    for (int x = xa; x < xb; x++) {
      const uint32_t c = src[x];
      dst[x] = (c >> 24) ? bg[((c & 255) << 4) | (x & 3)] : to_panel_d(c, dith[x & 3]);
    }
  }
}

// Big-endian RGB565 with ordered dithering, so the dark background gradient
// does not band. Each channel is first scaled down by the size of the largest
// dither offset, which makes the addition overflow-free without clamping.
extern const uint32_t DITHER[4][4] = {
#define D(v) ((uint32_t)(((v) >> 1) << 16 | ((v) >> 2) << 8 | ((v) >> 1)))
    {D(0), D(8), D(2), D(10)}, {D(12), D(4), D(14), D(6)}, {D(3), D(11), D(1), D(9)}, {D(15), D(7), D(13), D(5)}
#undef D
};
static inline uint16_t to_panel_d(uint32_t c, uint32_t d) {
  c -= ((c >> 5) & 0x070007) | ((c >> 6) & 0x000300);
  c += d;
  uint32_t v = ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F);
  return (uint16_t)((v << 8) | (v >> 8));
}
static uint16_t to_panel(uint32_t c, int x, int y) { return to_panel_d(c, DITHER[y & 3][x & 3]); }
