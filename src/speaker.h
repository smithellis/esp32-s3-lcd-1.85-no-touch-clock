// Onboard speaker (PCM5101 DAC over I2S): a soft tick each second, an hourly
// chime, and the time spoken aloud on request.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Start the audio output. Everything is silent until volumes are set.
bool speaker_begin(void);

// Loudness 0-100 for each kind of sound; 0 turns that sound off. Safe to call
// at any time (e.g. to silence the tick and chime overnight).
void speaker_set_tick_volume(int volume);
void speaker_set_chime_volume(int volume);  // chimes on the hour when > 0
void speaker_set_voice_volume(int volume);

// When on, the chime and voice get quieter in a quiet room (using the
// microphone's reading of the room) and reach their set volume in a loud one.
void speaker_set_room_aware(bool on);

// Play the chime now / say the time now ("It's ten forty-two PM"). Both
// return at once; the sound plays in the background. hour is 0-23.
void speaker_chime(void);
void speaker_say_time(int hour, int minute);

#ifdef __cplusplus
}
#endif
