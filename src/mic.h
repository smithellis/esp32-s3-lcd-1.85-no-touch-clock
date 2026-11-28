// Onboard I2S microphone -> a small loudness spectrum for the clockface.
// Audio is analysed on the device in real time and discarded; nothing is
// recorded or sent anywhere.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MIC_BANDS 30

// Start capturing. `sensitivity` 0-100: higher reacts to quieter sounds.
bool mic_begin(int sensitivity);

// Latest spectrum, bass to treble, 0..255 each, and overall loudness 0..255.
// Quiet rooms and steady background noise read as zero.
void mic_get(uint8_t bands[MIC_BANDS], uint8_t *level);

// Ignore the microphone while the clock itself makes a sound: the display
// decays for `display_ms` and clap detection pauses for `clap_ms`.
void mic_hold(int display_ms, int clap_ms);

// How loud the room has been over the last several seconds, in dB relative to
// full scale (about -75 silent, -45 conversation nearby).
float mic_ambient_db(void);

// True once after each double clap (two sharp sounds 0.2-0.8 s apart).
bool mic_take_double_clap(void);

// Sharp single sounds heard since start-up, for tuning.
unsigned mic_clap_count(void);

// Raw input loudness in dB (relative to full scale), for diagnostics.
float mic_input_db(void);

#ifdef __cplusplus
}
#endif
