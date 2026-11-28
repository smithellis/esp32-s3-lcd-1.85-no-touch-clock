// Onboard PCF85063 real-time clock (I2C). It keeps counting while the board
// is unpowered as long as its backup battery is connected, so the clock can
// start with the right time before (or without) Wi-Fi. Stores UTC.
// Wire must already be started. Call from one task only.
#pragma once
#include <time.h>

// Read the time. Returns false if the chip does not answer, reports that its
// oscillator stopped (power was lost), or holds an implausible date.
// With `align`, waits up to ~1.1 s for the chip's seconds to tick over, so
// the returned time is accurate to a few milliseconds rather than a second.
bool rtc_read(time_t *utc, bool align);

// Set the chip to `utc`, with that second starting now.
bool rtc_write(time_t utc);
