# Orbit clock for the Waveshare ESP32-S3-LCD-1.85 (no touch)

A Wi-Fi clock face for the round 360x360 Waveshare ESP32-S3-LCD-1.85 board.
It needs no buttons: it joins your network, keeps time with NTP and draws.

![The clock face at night, dawn and midday, and reacting to music](docs/preview.png)

*Simulator renders (`sim/run.sh`) of the same drawing code the device runs: night, dawn, midday, and dusk with music playing.*

- **Face:** big digital time, weekday and date; a minute ring and an hour ring
  ending in glowing beads; a seconds comet sweeping the tick marks. The colours
  drift through the day (night, dawn, day, dusk).
- **Sound-reactive:** the onboard microphone drives a ring of spectrum bars.
  Audio is analysed on the device and discarded; nothing is recorded or sent.
- **Speaker:** a soft tick each second, a two-note chime on the hour (daytime
  only), and the time spoken aloud when you double-clap. Chime and voice get
  quieter in a quiet room.
- **Night:** the backlight dims and the tick and chime go silent overnight.
- **Keeps time offline:** the onboard PCF85063 clock is set from the network
  and restores the time at start-up, so it runs without Wi-Fi. While Wi-Fi is
  up, the time is re-checked against NTP every hour. (Surviving a power cut
  needs the board's backup battery fitted.) Until it has a real time it shows
  `--:--` rather than a guess.

## Hardware

Waveshare ESP32-S3-LCD-1.85: ESP32-S3R8 (16 MB flash, 8 MB PSRAM), ST77916
panel over QSPI, I2S microphone, PCM5101 audio output. Pins and the panel
init sequence follow [Waveshare's reference code](https://github.com/waveshareteam/ESP32-S3-LCD-1.85).

## Build and flash

Requires [PlatformIO](https://platformio.org/) and, for the voice clips, macOS.

```sh
cp src/secrets.example.h src/secrets.h   # then put your Wi-Fi name and password in it
python3 tools/gen_voice.py Samantha      # generates src/voice.bin with the macOS `say` voice
pio run -t upload
```

`src/secrets.h` and all built binaries are git-ignored. **Do not publish
firmware images built from this project: they contain your Wi-Fi password.**

Settings (timezone, 12/24-hour, brightness, volumes, night hours, sound
reaction) are in `src/config.h`.

## Desktop preview

The renderer is plain C++, so the same code draws previews on a computer:

```sh
sh sim/run.sh        # writes PNGs to sim/out/ (needs a C++ compiler and Python with Pillow)
```

## Layout

| Path | What |
| --- | --- |
| `src/face.cpp` | The clock face renderer (no hardware dependencies) |
| `src/main.cpp` | Wi-Fi, NTP, frame scheduling across both cores |
| `src/lcd.c`, `src/esp_lcd_st77916.*` | Panel bring-up and driver |
| `src/rtc.cpp` | Battery-backed real-time clock |
| `src/mic.c` | Microphone spectrum, room loudness, clap detection |
| `src/speaker.c` | Tick, chime and spoken time |
| `tools/gen_font.py`, `tools/gen_voice.py` | Regenerate the glyphs and voice clips |
| `sim/` | Desktop simulator |

## Licence

MIT (see `LICENSE`) for the code written for this project. The third-party
parts listed below keep their own terms.

## Credits

- `src/esp_lcd_st77916.*`: Espressif Systems, Apache-2.0.
- `src/st77916_init_new.inc` and the pin assignments: from Waveshare's example for this board.
- Font: [Outfit](https://fonts.google.com/specimen/Outfit), SIL Open Font License (`tools/fonts/OFL-Outfit.txt`).
- Restoring the factory firmware: see the `firmware/` folder of Waveshare's repository.
