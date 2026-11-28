#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2")  // the framework default is -Os
#endif

#include "speaker.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "mic.h"

// Wiring follows Waveshare's reference code for this board.
#define PIN_BCLK GPIO_NUM_48
#define PIN_LRCK GPIO_NUM_38
#define PIN_DOUT GPIO_NUM_47
#define SAMPLE_RATE 16000
#define TICK_FRAMES 640  // 40 ms
#define LEAD_MS 25       // start writing this early to cover the output buffer
#define CHUNK 256

extern const uint8_t voice_bin[];  // see tools/gen_voice.py for the layout

static i2s_chan_handle_t s_tx;
static TaskHandle_t s_task;
static volatile int s_tick_vol, s_chime_vol, s_voice_vol;
static volatile bool s_room_aware = true;
static volatile bool s_want_chime, s_want_say;
static volatile int s_say_hour, s_say_minute;

static float s_tick_shape[2][TICK_FRAMES];  // tick and tock, peak 1.0
static float s_sine[1024];

// Loudness is perceived roughly logarithmically, so square the 0-100 setting.
static float gain_of(int volume) { return (volume / 100.0f) * (volume / 100.0f); }

// 0.3 in a hushed room rising to 1.0 in a lively one.
static float room_gain(void) {
  if (!s_room_aware) return 1.0f;
  float g = (mic_ambient_db() + 62.0f) / 27.0f;  // -62 dB -> 0, -35 dB -> 1
  if (g < 0) g = 0;
  if (g > 1) g = 1;
  return 0.3f + 0.7f * g;
}

// Send mono samples (already scaled) to both channels. Keeps the microphone
// from reacting to our own sound while it plays.
static void play(const int16_t *mono, int n, int hold_display_ms, int hold_clap_ms) {
  static int16_t stereo[CHUNK * 2];
  while (n > 0) {
    int c = n < CHUNK ? n : CHUNK;
    for (int i = 0; i < c; i++) stereo[2 * i] = stereo[2 * i + 1] = mono[i];
    mic_hold(hold_display_ms, hold_clap_ms);
    size_t written = 0;
    i2s_channel_write(s_tx, stereo, (size_t)c * 4, &written, pdMS_TO_TICKS(500));
    mono += c;
    n -= c;
  }
}

// ---------------------------------------------------------------- tick
// A mechanical-sounding click: a short noise transient into two quickly
// damped resonances. The "tock" is tuned a little lower than the "tick".
static void synth_tick(float *dst, float f1, float f2) {
  float peak = 0;
  unsigned seed = 12345;
  for (int i = 0; i < TICK_FRAMES; i++) {
    float t = (float)i / SAMPLE_RATE;
    seed = seed * 1103515245u + 12345u;
    float noise = ((seed >> 16) & 0x7FFF) / 16384.0f - 1.0f;
    float v = 0.9f * sinf(2 * (float)M_PI * f1 * t) * expf(-t / 0.0035f) +
              0.5f * sinf(2 * (float)M_PI * f2 * t) * expf(-t / 0.0020f) +
              0.25f * sinf(2 * (float)M_PI * f1 * 0.31f * t) * expf(-t / 0.0080f) +  // a little body
              0.6f * noise * expf(-t / 0.0006f);
    if (i < 6) v *= i / 6.0f;  // no hard edge at the start
    dst[i] = v;
    if (fabsf(v) > peak) peak = fabsf(v);
  }
  for (int i = 0; i < TICK_FRAMES; i++) dst[i] /= peak;
}

static void play_tick(int which) {
  static int16_t buf[TICK_FRAMES];
  const float gain = gain_of(s_tick_vol) * 0.6f * 32767.0f;
  for (int i = 0; i < TICK_FRAMES; i++) buf[i] = (int16_t)(s_tick_shape[which][i] * gain);
  play(buf, TICK_FRAMES, 260, 110);
}

// --------------------------------------------------------------- chime
// Two soft bell notes, the second a third below the first. Each note is a
// few slowly decaying partials, slightly inharmonic like a real bell.
static void play_chime(void) {
  static const float note_hz[2] = {659.3f, 523.3f};          // E5 then C5
  static const float note_start[2] = {0.0f, 0.55f};          // seconds
  static const float ratio[3] = {1.0f, 2.76f, 5.40f};
  static const float amp[3] = {1.0f, 0.22f, 0.07f};
  static const float decay_s[3] = {0.80f, 0.35f, 0.12f};
  const float total_s = 2.6f;
  const float gain = gain_of(s_chime_vol) * room_gain() * 0.55f * 32767.0f / 1.3f;

  uint32_t phase[2][3] = {{0}}, step[2][3];
  float env[2][3], fall[2][3];
  for (int n = 0; n < 2; n++)
    for (int p = 0; p < 3; p++) {
      step[n][p] = (uint32_t)(note_hz[n] * ratio[p] / SAMPLE_RATE * 4294967296.0f);
      env[n][p] = amp[p];
      fall[n][p] = expf(-1.0f / (decay_s[p] * SAMPLE_RATE));
    }
  static int16_t buf[CHUNK];
  const int total = (int)(total_s * SAMPLE_RATE);
  for (int done = 0; done < total;) {
    int c = total - done < CHUNK ? total - done : CHUNK;
    for (int i = 0; i < c; i++, done++) {
      float v = 0;
      for (int n = 0; n < 2; n++) {
        int since = done - (int)(note_start[n] * SAMPLE_RATE);
        if (since < 0) continue;
        float attack = since < 80 ? since / 80.0f : 1.0f;  // 5 ms, so the strike is soft
        for (int p = 0; p < 3; p++) {
          v += s_sine[phase[n][p] >> 22] * env[n][p] * attack;
          phase[n][p] += step[n][p];
          env[n][p] *= fall[n][p];
        }
      }
      if (total - done < 800) v *= (total - done) / 800.0f;  // fade the tail out
      buf[i] = (int16_t)(v * gain);
    }
    play(buf, c, 400, 400);
  }
}

// --------------------------------------------------------------- voice
static void play_clip(int id, float gain) {
  uint32_t count, off, len;
  memcpy(&count, voice_bin, 4);
  if (id < 0 || (uint32_t)id >= count) return;
  memcpy(&off, voice_bin + 4 + id * 8, 4);
  memcpy(&len, voice_bin + 8 + id * 8, 4);
  const int16_t *src = (const int16_t *)(voice_bin + 4 + count * 8) + off;
  static int16_t buf[CHUNK];
  const int32_t g = (int32_t)(gain * 256.0f);
  while (len > 0) {
    int c = len < CHUNK ? (int)len : CHUNK;
    for (int i = 0; i < c; i++) buf[i] = (int16_t)((src[i] * g) >> 8);
    play(buf, c, 400, 400);
    src += c;
    len -= c;
  }
}

// "It's ten" + "forty two" (or "o'clock") + "P M"
static void say_time(int hour, int minute) {
  const float gain = gain_of(s_voice_vol) * room_gain();
  int h12 = hour % 12;
  play_clip((h12 ? h12 : 12) - 1, gain);
  play_clip(minute == 0 ? 12 : 12 + minute, gain);
  play_clip(hour < 12 ? 72 : 73, gain);
}

// ---------------------------------------------------------------- task
static void audio_task(void *arg) {
  int which = 0;
  for (;;) {
    // Sleep until just before the next whole second, or until asked to play.
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int wait_ms = 1000 - (int)(tv.tv_usec / 1000) - LEAD_MS;
    time_t upcoming = tv.tv_sec + 1;
    if (wait_ms < 5) {
      wait_ms += 1000;
      upcoming++;
    }
    bool woken = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms)) != 0;

    if (s_want_say) {
      s_want_say = false;
      if (s_voice_vol > 0) say_time(s_say_hour, s_say_minute);
      continue;
    }
    if (s_want_chime) {
      s_want_chime = false;
      if (s_chime_vol > 0) play_chime();
      continue;
    }
    if (woken) continue;

    struct tm tm;
    localtime_r(&upcoming, &tm);
    if (tm.tm_min == 0 && tm.tm_sec == 0 && s_chime_vol > 0) {
      play_chime();  // on the hour, in place of that second's tick
      continue;
    }
    if (s_tick_vol > 0) {
      play_tick(which);
      which ^= 1;
    }
  }
}

bool speaker_begin(void) {
  synth_tick(s_tick_shape[0], 3100.0f, 5200.0f);
  synth_tick(s_tick_shape[1], 2500.0f, 4300.0f);
  for (int i = 0; i < 1024; i++) s_sine[i] = sinf(2 * (float)M_PI * i / 1024.0f);

  i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan.auto_clear = true;  // play silence when nothing is being written
  chan.dma_desc_num = 3;
  chan.dma_frame_num = 256;
  if (i2s_new_channel(&chan, &s_tx, NULL) != ESP_OK) return false;
  i2s_std_config_t cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg = {.mclk = GPIO_NUM_NC, .bclk = PIN_BCLK, .ws = PIN_LRCK, .dout = PIN_DOUT, .din = GPIO_NUM_NC},
  };
  if (i2s_channel_init_std_mode(s_tx, &cfg) != ESP_OK) return false;
  if (i2s_channel_enable(s_tx) != ESP_OK) return false;
  return xTaskCreatePinnedToCore(audio_task, "audio", 4096, NULL, 4, &s_task, 0) == pdPASS;
}

static int clamp_vol(int v) { return v < 0 ? 0 : (v > 100 ? 100 : v); }
void speaker_set_tick_volume(int volume) { s_tick_vol = clamp_vol(volume); }
void speaker_set_chime_volume(int volume) { s_chime_vol = clamp_vol(volume); }
void speaker_set_voice_volume(int volume) { s_voice_vol = clamp_vol(volume); }
void speaker_set_room_aware(bool on) { s_room_aware = on; }

void speaker_chime(void) {
  s_want_chime = true;
  if (s_task) xTaskNotifyGive(s_task);
}

void speaker_say_time(int hour, int minute) {
  s_say_hour = hour;
  s_say_minute = minute;
  s_want_say = true;
  if (s_task) xTaskNotifyGive(s_task);
}
