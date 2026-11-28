// ST77916 360x360 QSPI panel on the Waveshare ESP32-S3-LCD-1.85.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_W 360
#define LCD_H 360
#define LCD_BAND_ROWS 15  // rows per full-width band (360 / 15 = 24 bands)
#define LCD_BAND_BUFFERS 4

// Bring the panel up. The reset line (on the I2C expander) must already have
// been pulsed. Returns false on failure.
bool lcd_begin(void);

// DMA-capable buffers of LCD_W * LCD_BAND_ROWS pixels, i = 0..LCD_BAND_BUFFERS-1.
uint16_t *lcd_band_buffer(int i);

// Queue a rectangle of big-endian RGB565 (at most LCD_W * LCD_BAND_ROWS
// pixels). Blocks until the previous rectangle has finished, then returns
// while this one transmits. A caller must therefore alternate between two
// buffers of its own. Safe to call from more than one task.
void lcd_push_rect(int x, int y, int w, int h, const uint16_t *pixels);

// Wait for the last queued band to finish transmitting.
void lcd_flush(void);

#ifdef __cplusplus
}
#endif
