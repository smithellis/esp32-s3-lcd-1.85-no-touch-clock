#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")  // the framework default is -Os
#endif

#include "mic.h"

#include <math.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Wiring and format follow Waveshare's reference code for this board.
#define PIN_BCLK GPIO_NUM_15
#define PIN_WS GPIO_NUM_2
#define PIN_DIN GPIO_NUM_39
#define SAMPLE_RATE 16000
#define FFT_N 512  // 32 ms window, 31.25 Hz per bin
#define HOP 256    // new spectrum every 16 ms

static i2s_chan_handle_t s_rx;
static volatile uint8_t s_bands[MIC_BANDS];
static volatile uint8_t s_level;
static volatile float s_input_db = -120.0f;
static float s_margin_db = 8.0f;
static volatile int64_t s_hold_until = 0, s_clap_hold_until = 0;
static volatile float s_ambient_db = -50.0f;
static volatile bool s_double_clap = false;
static volatile unsigned s_claps = 0;

// A clap is a sharp jump in loudness that dies away within about a tenth of
// a second. Called once per 16 ms block with that block's loudness.
static void clap_detect(float db, int64_t now) {
  static float bg = -60.0f, peak;
  static int state = 0, age = 0;
  static int64_t last_clap = 0, quiet_until = 0;
  switch (state) {
    case 0:  // listening
      if (db > bg + 18.0f && db > -38.0f && now > quiet_until) {
        state = 1;
        peak = db;
        age = 0;
      } else {
        bg += (db - bg) * 0.03f;  // ~0.5 s average of the room
      }
      break;
    case 1:  // something loud started: did it die away quickly?
      if (db > peak) peak = db;
      if (++age >= 7) {
        if (db < peak - 14.0f) {
          s_claps++;
          if (last_clap && now - last_clap > 200000 && now - last_clap < 800000) {
            s_double_clap = true;
            last_clap = 0;
            quiet_until = now + 1500000;
          } else {
            last_clap = now;
          }
        }
        state = 2;
        age = 0;
      }
      break;
    default:  // wait for the room to settle before listening again
      if (db < bg + 10.0f) {
        state = 0;
      } else if (++age > 30) {
        bg = db;  // it is simply louder now
        state = 0;
      }
      break;
  }
}

static float s_window[FFT_N], s_re[FFT_N], s_im[FFT_N], s_hist[FFT_N];
static float s_cos[FFT_N / 2], s_sin[FFT_N / 2];
static uint16_t s_rev[FFT_N];
static int s_lo[MIC_BANDS], s_hi[MIC_BANDS];

static void fft_setup(void) {
  for (int i = 0; i < FFT_N; i++) {
    s_window[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * i / (FFT_N - 1));
    int r = 0;
    for (int b = 0, v = i; b < 9; b++, v >>= 1) r = (r << 1) | (v & 1);  // 9 bits = log2(512)
    s_rev[i] = (uint16_t)r;
  }
  for (int i = 0; i < FFT_N / 2; i++) {
    s_cos[i] = cosf(2.0f * (float)M_PI * i / FFT_N);
    s_sin[i] = -sinf(2.0f * (float)M_PI * i / FFT_N);
  }
  // Log-spaced bands from 150 Hz to 7 kHz.
  const float f0 = 150.0f, f1 = 7000.0f, hz_per_bin = (float)SAMPLE_RATE / FFT_N;
  for (int b = 0; b < MIC_BANDS; b++) {
    float lo = f0 * powf(f1 / f0, (float)b / MIC_BANDS) / hz_per_bin;
    float hi = f0 * powf(f1 / f0, (float)(b + 1) / MIC_BANDS) / hz_per_bin;
    s_lo[b] = (int)lo;
    s_hi[b] = (int)ceilf(hi);
    if (s_hi[b] <= s_lo[b]) s_hi[b] = s_lo[b] + 1;
    if (s_hi[b] > FFT_N / 2) s_hi[b] = FFT_N / 2;
  }
}

static void fft(void) {
  for (int i = 0; i < FFT_N; i++) {
    int j = s_rev[i];
    if (j > i) {
      float t = s_re[i];
      s_re[i] = s_re[j];
      s_re[j] = t;
    }
    s_im[i] = 0;
  }
  for (int len = 2; len <= FFT_N; len <<= 1) {
    int half = len >> 1, step = FFT_N / len;
    for (int i = 0; i < FFT_N; i += len) {
      for (int k = 0; k < half; k++) {
        float wr = s_cos[k * step], wi = s_sin[k * step];
        float xr = s_re[i + k + half] * wr - s_im[i + k + half] * wi;
        float xi = s_re[i + k + half] * wi + s_im[i + k + half] * wr;
        s_re[i + k + half] = s_re[i + k] - xr;
        s_im[i + k + half] = s_im[i + k] - xi;
        s_re[i + k] += xr;
        s_im[i + k] += xi;
      }
    }
  }
}

static void mic_task(void *arg) {
  static int32_t raw[HOP];
  static float floor_db[MIC_BANDS], smooth[MIC_BANDS], power[MIC_BANDS];
  float dc = 0, range_db = 24.0f, level_smooth = 0;
  bool primed = false;
  const float hop_s = (float)HOP / SAMPLE_RATE;

  for (;;) {
    size_t got = 0;
    if (i2s_channel_read(s_rx, raw, sizeof raw, &got, pdMS_TO_TICKS(1000)) != ESP_OK || got != sizeof raw) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    // Slide the window along and take the new samples (24-bit data in the top bits).
    memmove(s_hist, s_hist + HOP, sizeof(float) * (FFT_N - HOP));
    float sum_sq = 0;
    for (int i = 0; i < HOP; i++) {
      float v = (float)(raw[i] >> 8) * (1.0f / 8388608.0f);
      dc += (v - dc) * 0.002f;  // remove the microphone's DC offset
      v -= dc;
      s_hist[FFT_N - HOP + i] = v;
      sum_sq += v * v;
    }
    const float block_db = 10.0f * log10f(sum_sq / HOP + 1e-12f);
    s_input_db = block_db;
    const int64_t now = esp_timer_get_time();
    if (now >= s_clap_hold_until) clap_detect(block_db, now);
    if (now >= s_hold_until) s_ambient_db += (block_db - s_ambient_db) * (hop_s / 8.0f);

    for (int i = 0; i < FFT_N; i++) s_re[i] = s_hist[i] * s_window[i];
    fft();

    if (esp_timer_get_time() < s_hold_until) {
      // Our own tick is in the air: let the display decay, learn nothing.
      for (int b = 0; b < MIC_BANDS; b++) {
        smooth[b] *= 0.86f;
        s_bands[b] = (uint8_t)(smooth[b] * 255.0f + 0.5f);
      }
      level_smooth *= 0.9f;
      s_level = (uint8_t)(level_smooth * 255.0f + 0.5f);
      continue;
    }

    float peak_over = 0, total = 0;
    for (int b = 0; b < MIC_BANDS; b++) {
      float p = 0;
      for (int k = s_lo[b]; k < s_hi[b]; k++) p += s_re[k] * s_re[k] + s_im[k] * s_im[k];
      p /= (float)(s_hi[b] - s_lo[b]);
      power[b] += (p - power[b]) * 0.5f;  // steady the estimate a little
      float db = 10.0f * log10f(power[b] + 1e-12f);
      // Each band learns its own background level: it settles onto quieter
      // readings quickly and creeps up to louder ones over many seconds, so
      // fans and hum fade out of the display while speech and music stand
      // clear of it.
      if (!primed)
        floor_db[b] = db;
      else if (db < floor_db[b])
        floor_db[b] += (db - floor_db[b]) * (hop_s / 0.4f);
      else
        floor_db[b] += (db - floor_db[b]) * (hop_s / 8.0f);
      float over = db - floor_db[b] - s_margin_db;
      if (over < 0) over = 0;
      if (over > peak_over) peak_over = over;
      float v = over / range_db;
      if (v > 1) v = 1;
      smooth[b] = v > smooth[b] ? smooth[b] + (v - smooth[b]) * 0.7f : smooth[b] * 0.86f;  // fast up, gentle down
      s_bands[b] = (uint8_t)(smooth[b] * 255.0f + 0.5f);
      total += smooth[b];
    }
    primed = true;
    // Auto-range: loud sources widen the scale, which then relaxes again.
    if (peak_over > range_db)
      range_db = peak_over;
    else if (range_db > 24.0f)
      range_db -= 2.0f * hop_s;
    float lvl = total / MIC_BANDS * 2.5f;
    if (lvl > 1) lvl = 1;
    level_smooth = lvl > level_smooth ? level_smooth + (lvl - level_smooth) * 0.6f : level_smooth * 0.9f;
    s_level = (uint8_t)(level_smooth * 255.0f + 0.5f);
  }
}

bool mic_begin(int sensitivity) {
  if (sensitivity < 0) sensitivity = 0;
  if (sensitivity > 100) sensitivity = 100;
  s_margin_db = 16.0f - 0.10f * sensitivity;  // how far above the background a sound must be to show
  fft_setup();

  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  if (i2s_new_channel(&chan, NULL, &s_rx) != ESP_OK) return false;
  i2s_std_config_t cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
      .gpio_cfg = {.mclk = GPIO_NUM_NC, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = GPIO_NUM_NC, .din = PIN_DIN},
  };
  cfg.slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
  if (i2s_channel_init_std_mode(s_rx, &cfg) != ESP_OK) return false;
  if (i2s_channel_enable(s_rx) != ESP_OK) return false;
  return xTaskCreatePinnedToCore(mic_task, "mic", 4096, NULL, 3, NULL, 0) == pdPASS;
}

void mic_get(uint8_t bands[MIC_BANDS], uint8_t *level) {
  for (int i = 0; i < MIC_BANDS; i++) bands[i] = s_bands[i];
  *level = s_level;
}

void mic_hold(int display_ms, int clap_ms) {
  const int64_t now = esp_timer_get_time();
  s_hold_until = now + (int64_t)display_ms * 1000;
  s_clap_hold_until = now + (int64_t)clap_ms * 1000;
}

float mic_ambient_db(void) { return s_ambient_db; }

bool mic_take_double_clap(void) {
  if (!s_double_clap) return false;
  s_double_clap = false;
  return true;
}

unsigned mic_clap_count(void) { return s_claps; }

float mic_input_db(void) { return s_input_db; }
