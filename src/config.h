// User-tunable settings. Wi-Fi credentials live in secrets.h.
#pragma once

// POSIX timezone string (handles daylight saving automatically).
// US Eastern shown; others: https://github.com/nayarsystems/posix_tz_db/blob/master/zones.csv
#define CLOCK_TZ "EST5EDT,M3.2.0,M11.1.0"

// false = 12-hour with AM/PM, true = 24-hour.
#define CLOCK_24H false

#define NTP_SERVER_1 "pool.ntp.org"
#define NTP_SERVER_2 "time.google.com"
#define NTP_SERVER_3 "time.cloudflare.com"

// How often to re-check the time against the network while Wi-Fi is up. Each
// check also sets the onboard battery-backed clock, which keeps time when
// Wi-Fi (or power, if the backup battery is fitted) is unavailable.
#define NTP_RESYNC_MINUTES 60

// Backlight, 0-100. The face dims overnight between the two hours below
// (24-hour local time). Set both levels equal to disable dimming.
#define BRIGHTNESS_DAY 85
#define BRIGHTNESS_NIGHT 25
#define NIGHT_START_HOUR 22
#define NIGHT_END_HOUR 7

// Frame rate cap. The second hand sweeps, so higher is smoother.
#define TARGET_FPS 40

// Sound reaction: bars around the dial follow the room's sound spectrum and
// the beads glow with loudness. Analysed on the device only; nothing is
// recorded or sent. Sensitivity 0-100: higher reacts to quieter sounds.
#define SOUND_REACTIVE 1
#define SOUND_SENSITIVITY 60

// Ticking: a soft click from the speaker each second. Volumes 0-100, 0 = off.
// The night volume applies between NIGHT_START_HOUR and NIGHT_END_HOUR above.
// For the first TICK_PREVIEW_SECONDS after power-up it ticks at the day
// volume whatever the hour, so you can hear a new setting straight away.
#define TICK_VOLUME_DAY 15
#define TICK_VOLUME_NIGHT 0
#define TICK_PREVIEW_SECONDS 60

// Hourly chime: two soft bell notes on the hour. Volume 0-100, 0 = off.
// It never chimes during the night hours above.
#define CHIME_VOLUME 40

// Double-clap to hear the time spoken ("It's ten forty-two PM"). Works at
// any hour, since you asked for it. Volume 0-100; set CLAP_ANNOUNCE 0 to
// turn clap detection off. Needs SOUND_REACTIVE (the microphone) enabled.
#define CLAP_ANNOUNCE 1
#define VOICE_VOLUME 60

// Room-aware volume: the chime and voice play at about a third of their set
// level in a hushed room, rising to the full setting in a lively one.
#define ROOM_AWARE_VOLUME 1

// Play the chime once at power-up, so you can hear a new setting.
#define STARTUP_CHIME 1
