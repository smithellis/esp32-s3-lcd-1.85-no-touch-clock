// Orbit clock for the Waveshare ESP32-S3-LCD-1.85 (360x360 round, no touch).
// Joins Wi-Fi, keeps time with NTP and draws the face. No buttons needed.
#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_heap_caps.h>
#include <esp_sntp.h>
#include <sys/time.h>
#include <time.h>

#include "config.h"
#include "face.h"
#include "lcd.h"
#include "mic.h"
#include "rtc.h"
#include "secrets.h"
#include "speaker.h"

// Board wiring
static const int PIN_I2C_SDA = 11, PIN_I2C_SCL = 10;
static const int PIN_BACKLIGHT = 5;
static const int PIN_PWR_KEY = 6;    // power button, low when pressed
static const int PIN_PWR_LATCH = 7;  // hold high to stay on when running from a battery
static const uint8_t EXPANDER_ADDR = 0x20;  // TCA9554; its pin 2 is the LCD reset

static volatile bool g_synced = false;       // network time received at least once
static volatile bool g_sync_event = false;   // a network sync just happened: update the RTC
static bool g_rtc_time = false;              // started from the battery-backed clock
static uint32_t g_sync_count = 0;
static time_t g_last_sync = 0;
static bool g_have_wifi = false;
static bool g_mic_ok = false;
static bool g_speaker_ok = false;
static SemaphoreHandle_t g_helper_go, g_helper_done;  // second-core render helper
static void helper_task(void *);
static uint8_t g_peak_level = 0;  // loudest reading since the last log line
static uint32_t g_level_sum = 0, g_level_n = 0;

// ------------------------------------------------------------- board bits
static bool expander_write(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(EXPANDER_ADDR);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

static bool lcd_reset_pulse() {
  bool ok = expander_write(0x01, 0xFF);  // outputs high
  ok &= expander_write(0x03, 0x00);      // all pins as outputs
  ok &= expander_write(0x01, 0xFF & ~0x02);
  delay(10);
  ok &= expander_write(0x01, 0xFF);
  delay(50);
  return ok;
}

static void set_backlight(int percent) {
  percent = constrain(percent, 0, 100);
  ledcWrite(PIN_BACKLIGHT, (uint32_t)percent * 1023 / 100);
}

// ------------------------------------------------------------------- time
static void on_time_sync(struct timeval *) {
  g_synced = true;
  g_sync_event = true;
}

// Until the first sync, start from when the firmware was built so the face
// has something sensible to show (it is labelled as unsynced meanwhile).
static void set_clock_from_build_time() {
  struct tm tm = {};
  strptime(__DATE__ " " __TIME__, "%b %d %Y %H:%M:%S", &tm);
  tm.tm_isdst = -1;
  struct timeval tv = {mktime(&tm), 0};
  settimeofday(&tv, nullptr);
}

static void start_wifi() {
  g_have_wifi = strlen(WIFI_SSID) > 0;
  if (!g_have_wifi) {
    Serial.println("[wifi] no credentials in secrets.h, running unsynced");
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setHostname("orbit-clock");
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("[wifi] connecting to \"%s\"\n", WIFI_SSID);
}

// Auto-reconnect usually copes; this covers the case where it gives up.
static void wifi_watchdog() {
  static uint32_t down_since = 0;
  if (!g_have_wifi) return;
  if (WiFi.status() == WL_CONNECTED) {
    down_since = 0;
    return;
  }
  uint32_t now = millis();
  if (!down_since) down_since = now ? now : 1;
  if (now - down_since > 30000) {
    Serial.println("[wifi] still down, retrying");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    down_since = now ? now : 1;
  }
}

// --------------------------------------------------------------- lifecycle
static void *internal_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }

static void fail(const char *why) {
  // Blink the backlight so a failure is visible without a serial cable.
  for (;;) {
    Serial.printf("[fatal] %s\n", why);
    set_backlight(40);
    delay(150);
    set_backlight(0);
    delay(850);
  }
}

void setup() {
  pinMode(PIN_PWR_LATCH, OUTPUT);
  digitalWrite(PIN_PWR_LATCH, HIGH);
  pinMode(PIN_PWR_KEY, INPUT);

  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);  // never stall the display waiting for a USB host
  ledcAttach(PIN_BACKLIGHT, 5000, 10);
  set_backlight(0);

  setenv("TZ", CLOCK_TZ, 1);
  tzset();
  set_clock_from_build_time();

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 400000);
  if (!lcd_reset_pulse()) Serial.println("[lcd] warning: IO expander did not answer, reset skipped");
  if (!lcd_begin()) fail("display init failed");
  // Start from the battery-backed clock if it has a valid time; the network
  // corrects it later. Falls back to the build time (labelled on the face).
  time_t rtc_now;
  if (rtc_read(&rtc_now, true)) {
    struct timeval tv = {rtc_now, 0};
    settimeofday(&tv, nullptr);
    g_rtc_time = true;
    struct tm tm;
    localtime_r(&rtc_now, &tm);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    Serial.printf("[rtc] time restored from the onboard clock: %s\n", when);
  } else {
    Serial.println("[rtc] no valid time in the onboard clock (first run, or it lost power)");
  }

  if (!face_init(internal_alloc, CLOCK_24H, LCD_W * LCD_BAND_ROWS)) fail("out of memory for the renderer");

#if SOUND_REACTIVE
  static_assert(MIC_BANDS == FACE_BANDS, "band counts must match");
  g_mic_ok = mic_begin(SOUND_SENSITIVITY);
  if (!g_mic_ok) Serial.println("[mic] warning: microphone did not start, sound reaction off");
#endif

  if (TICK_VOLUME_DAY > 0 || TICK_VOLUME_NIGHT > 0 || CHIME_VOLUME > 0 || CLAP_ANNOUNCE) {
    g_speaker_ok = speaker_begin();
    speaker_set_room_aware(ROOM_AWARE_VOLUME);
    speaker_set_voice_volume(VOICE_VOLUME);
    if (g_speaker_ok && STARTUP_CHIME && CHIME_VOLUME > 0) {
      speaker_set_chime_volume(CHIME_VOLUME);
      speaker_chime();
    }
    if (!g_speaker_ok) Serial.println("[speaker] warning: audio output did not start, ticking off");
  }

  g_helper_go = xSemaphoreCreateBinary();
  g_helper_done = xSemaphoreCreateBinary();
  xTaskCreatePinnedToCore(helper_task, "paint", 4096, nullptr, 1, nullptr, 0);  // the loop runs on core 1

  sntp_set_time_sync_notification_cb(on_time_sync);
  start_wifi();
  sntp_set_sync_interval((uint32_t)NTP_RESYNC_MINUTES * 60 * 1000);
  if (g_have_wifi) configTzTime(CLOCK_TZ, NTP_SERVER_1, NTP_SERVER_2, NTP_SERVER_3);
  Serial.println("[clock] running");
}

// The panel keeps its own image, so only what changed needs sending. Each
// frame redraws the fast-moving seconds bead, then both CPU cores refresh as
// many full-width bands as fit in the time budget, carrying on round the
// screen from where the last frame stopped.
static const int BANDS = LCD_H / LCD_BAND_ROWS;

struct Painter {  // one per core: its own scratch slot and pair of band buffers
  int slot, buf_i;
  void push(int x, int y, int w, int h) {
    uint16_t *buf = lcd_band_buffer(slot * 2 + buf_i);
    buf_i ^= 1;
    face_render_rect(slot, x, y, w, h, buf);
    lcd_push_rect(x, y, w, h, buf);
  }
  void push_clipped(int x0, int y0, int x1, int y1) {
    x0 = max(x0, 0), y0 = max(y0, 0), x1 = min(x1, LCD_W), y1 = min(y1, LCD_H);
    if (x1 > x0 && y1 > y0 && (x1 - x0) * (y1 - y0) <= LCD_W * LCD_BAND_ROWS) push(x0, y0, x1 - x0, y1 - y0);
  }
};
static Painter g_painter[2] = {{0, 0}, {1, 0}};

// Shared band queue for the current frame.
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
static int g_next_band = 0;       // where the rolling refresh has got to
static int g_bands_left = 0;      // bands still allowed this frame
static uint32_t g_deadline_us;    // stop starting new bands after this
static bool g_all_bands;          // ignore the deadline (first frame)

static int paint_bands(Painter &p) {
  int done = 0;
  for (;;) {
    int band = -1;
    portENTER_CRITICAL(&g_mux);
    if (g_bands_left > 0 && (g_all_bands || done == 0 || (int32_t)(g_deadline_us - micros()) > 0)) {
      band = g_next_band;
      g_next_band = (g_next_band + 1) % BANDS;
      g_bands_left--;
    }
    portEXIT_CRITICAL(&g_mux);
    if (band < 0) return done;
    p.push(0, band * LCD_BAND_ROWS, LCD_W, LCD_BAND_ROWS);
    done++;
  }
}

static volatile int g_helper_count = 0;
static void helper_task(void *) {
  for (;;) {
    xSemaphoreTake(g_helper_go, portMAX_DELAY);
    g_helper_count = paint_bands(g_painter[1]);
    xSemaphoreGive(g_helper_done);
  }
}

// Returns the number of bands refreshed.
static int draw_frame(uint32_t budget_us, bool everything) {
  static int px0 = 0, py0 = 0, px1 = 0, py1 = 0;  // where the seconds bead was last frame
  const uint32_t started = micros();

  struct timeval tv;
  gettimeofday(&tv, nullptr);
  struct tm tm;
  localtime_r(&tv.tv_sec, &tm);

  FaceTime t;
  t.hour = tm.tm_hour;
  t.minute = tm.tm_min;
  t.second = tm.tm_sec > 59 ? 59 : tm.tm_sec;
  t.frac = tv.tv_usec / 1e6f;
  t.wday = tm.tm_wday;
  t.mday = tm.tm_mday;
  t.month = tm.tm_mon;
  t.status = (g_synced || g_rtc_time) ? FACE_SYNCED : (g_have_wifi ? FACE_SYNCING : FACE_NO_WIFI);
  t.uptime_ms = millis();
  if (g_mic_ok) {
    uint8_t bands[MIC_BANDS], level;
    mic_get(bands, &level);
    face_set_audio(bands, level);
    if (level > g_peak_level) g_peak_level = level;
    g_level_sum += level;
    g_level_n++;
  }
  face_begin_frame(t);

  // Hand the helper core its share of the bands, then do the bead and the
  // rest here.
  g_bands_left = BANDS;
  g_deadline_us = started + budget_us;
  g_all_bands = everything;
  xSemaphoreGive(g_helper_go);

  Painter &me = g_painter[0];
  int x0, y0, x1, y1;
  face_seconds_bbox(&x0, &y0, &x1, &y1);
  if (!everything) {
    // Seconds bead: redraw where it was and where it is now.
    int ux0 = min(x0, px0), uy0 = min(y0, py0), ux1 = max(x1, px1), uy1 = max(y1, py1);
    if ((ux1 - ux0) * (uy1 - uy0) <= 2 * (x1 - x0) * (y1 - y0)) {
      me.push_clipped(ux0, uy0, ux1, uy1);  // usual case: they overlap
    } else {
      me.push_clipped(px0, py0, px1, py1);
      me.push_clipped(x0, y0, x1, y1);
    }
  }
  px0 = x0, py0 = y0, px1 = x1, py1 = y1;

  int done = paint_bands(me);
  xSemaphoreTake(g_helper_done, portMAX_DELAY);
  done += g_helper_count;
  lcd_flush();

  // Backlight: ease toward the day or night level.
  static float level = 0;
  bool night = NIGHT_START_HOUR > NIGHT_END_HOUR
                   ? (tm.tm_hour >= NIGHT_START_HOUR || tm.tm_hour < NIGHT_END_HOUR)
                   : (tm.tm_hour >= NIGHT_START_HOUR && tm.tm_hour < NIGHT_END_HOUR);
  if (g_speaker_ok) {
    bool preview = millis() < (uint32_t)TICK_PREVIEW_SECONDS * 1000;
    speaker_set_tick_volume(night && !preview ? TICK_VOLUME_NIGHT : TICK_VOLUME_DAY);
    if (millis() > 5000) speaker_set_chime_volume(night ? 0 : CHIME_VOLUME);  // after the start-up chime
    if (CLAP_ANNOUNCE && g_mic_ok && mic_take_double_clap()) {
      Serial.printf("[mic] double clap -> saying the time (%02d:%02d)\n", tm.tm_hour, tm.tm_min);
      speaker_say_time(tm.tm_hour, tm.tm_min);
    }
  }
  float target = night ? BRIGHTNESS_NIGHT : BRIGHTNESS_DAY;
  level += (target - level) * 0.06f;
  set_backlight((int)(level + 0.5f));
  return done;
}

void loop() {
  static uint32_t next_frame = 0, last_report = 0, frames = 0, bands = 0, key_down_since = 0;
  static bool first = true;
  const uint32_t frame_ms = 1000 / TARGET_FPS;

  // Leave a few ms of each frame for Wi-Fi and housekeeping.
  bands += draw_frame(frame_ms * 1000 - 5000, first);
  first = false;
  frames++;

  uint32_t now = millis();
  if (now - last_report >= 10000) {
    time_t tt = time(nullptr);
    struct tm tm;
    localtime_r(&tt, &tm);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    Serial.printf("[clock] %s  time=%s syncs=%u last=%lds ago  wifi=%s rssi=%d  fps=%.1f  full-refresh=%.1f/s  heap=%u\n", when,
                  g_synced ? "network" : (g_rtc_time ? "onboard-clock" : "unset"), (unsigned)g_sync_count,
                  g_last_sync ? (long)(tt - g_last_sync) : -1L, WiFi.status() == WL_CONNECTED ? "up" : "down", (int)WiFi.RSSI(),
                  frames * 1000.0f / (now - last_report), bands * 1000.0f / (now - last_report) / BANDS,
                  (unsigned)ESP.getFreeHeap());
    if (g_speaker_ok) Serial.printf("[speaker] tick volume now %s\n", millis() < (uint32_t)TICK_PREVIEW_SECONDS * 1000 ? "day level (power-up preview)" : "by time of day");
    if (g_mic_ok) Serial.printf("[mic] input=%.0fdB room=%.0fdB  reaction avg=%u%% peak=%d%%  sharp sounds=%u\n", mic_input_db(), mic_ambient_db(),
                             (unsigned)(g_level_n ? g_level_sum * 100 / 255 / g_level_n : 0), g_peak_level * 100 / 255, mic_clap_count());
    g_peak_level = 0;
    g_level_sum = g_level_n = 0;
    frames = 0;
    bands = 0;
    last_report = now;
  }
  wifi_watchdog();

  // After each network sync, set the onboard clock. Done just after a whole
  // second so the chip's seconds line up with real ones.
  if (g_sync_event) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_usec < 40000) {
      g_sync_event = false;
      time_t before;
      bool had = rtc_read(&before, false);
      bool ok = rtc_write(tv.tv_sec);
      g_sync_count++;
      g_last_sync = tv.tv_sec;
      if (!ok)
        Serial.println("[rtc] warning: could not write the onboard clock");
      else if (had)
        Serial.printf("[rtc] network time confirmed (sync #%u); onboard clock was off by %+ld s, now set\n",
                      (unsigned)g_sync_count, (long)(before - tv.tv_sec));
      else
        Serial.printf("[rtc] network time received (sync #%u); onboard clock set\n", (unsigned)g_sync_count);
    }
  }

  // Serial test hooks: send 't' to say the time, 'c' to play the chime.
  while (Serial.available() > 0) {
    int ch = Serial.read();
    if (!g_speaker_ok) continue;
    if (ch == 't') {
      time_t tt = time(nullptr);
      struct tm tm;
      localtime_r(&tt, &tm);
      Serial.printf("[speaker] saying the time (%02d:%02d)\n", tm.tm_hour, tm.tm_min);
      speaker_say_time(tm.tm_hour, tm.tm_min);
    } else if (ch == 'c') {
      Serial.println("[speaker] playing the chime");
      speaker_set_chime_volume(CHIME_VOLUME);
      speaker_chime();
    }
  }

  // On battery only: hold the power button for 3 s to switch off.
  if (digitalRead(PIN_PWR_KEY) == LOW && now > 5000) {
    if (!key_down_since) key_down_since = now;
    if (now - key_down_since > 3000) {
      set_backlight(0);
      digitalWrite(PIN_PWR_LATCH, LOW);
    }
  } else {
    key_down_since = 0;
  }

  // Pace to the target frame rate, always yielding at least a tick.
  next_frame += frame_ms;
  int32_t wait = (int32_t)(next_frame - millis());
  if (wait < 1 || wait > (int32_t)frame_ms) {
    next_frame = millis();
    wait = 1;
  }
  delay(wait);
}
