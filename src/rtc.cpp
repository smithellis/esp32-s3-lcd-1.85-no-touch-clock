#include "rtc.h"

#include <Arduino.h>
#include <Wire.h>

static const uint8_t ADDR = 0x51;
static const uint8_t REG_CTRL1 = 0x00, REG_SECONDS = 0x04;
static const uint8_t CTRL1_STOP = 0x20;
static const uint8_t SECONDS_OS = 0x80;  // set by the chip when its oscillator has stopped

static bool read_regs(uint8_t reg, uint8_t *buf, int n) {
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)ADDR, n) != n) return false;
  for (int i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

static bool write_regs(uint8_t reg, const uint8_t *buf, int n) {
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  for (int i = 0; i < n; i++) Wire.write(buf[i]);
  return Wire.endTransmission() == 0;
}

static int from_bcd(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static uint8_t to_bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

// Days since 1970-01-01 for a UTC calendar date (no timegm in this libc).
static long days_from_civil(int y, int m, int d) {
  y -= m <= 2;
  const long era = (y >= 0 ? y : y - 399) / 400;
  const int yoe = (int)(y - era * 400);
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

static bool read_once(time_t *utc, uint8_t *raw_seconds) {
  uint8_t r[7];
  if (!read_regs(REG_SECONDS, r, 7)) return false;
  if (r[0] & SECONDS_OS) return false;
  const int sec = from_bcd(r[0] & 0x7F), min = from_bcd(r[1] & 0x7F), hour = from_bcd(r[2] & 0x3F);
  const int day = from_bcd(r[3] & 0x3F), month = from_bcd(r[5] & 0x1F), year = 2000 + from_bcd(r[6]);
  if (sec > 59 || min > 59 || hour > 23 || day < 1 || day > 31 || month < 1 || month > 12 || year < 2025) return false;
  *utc = (time_t)days_from_civil(year, month, day) * 86400 + hour * 3600 + min * 60 + sec;
  if (raw_seconds) *raw_seconds = r[0];
  return true;
}

bool rtc_read(time_t *utc, bool align) {
  uint8_t first;
  if (!read_once(utc, &first)) return false;
  if (!align) return true;
  const uint32_t started = millis();
  while (millis() - started < 1100) {
    uint8_t now;
    time_t t;
    if (!read_once(&t, &now)) return false;
    if (now != first) {
      *utc = t;  // this second began just now
      return true;
    }
    delay(4);
  }
  return true;  // never ticked: report what we have, unaligned
}

bool rtc_write(time_t utc) {
  struct tm tm;
  gmtime_r(&utc, &tm);
  uint8_t ctrl;
  if (!read_regs(REG_CTRL1, &ctrl, 1)) return false;
  uint8_t stopped = ctrl | CTRL1_STOP;
  if (!write_regs(REG_CTRL1, &stopped, 1)) return false;  // freeze, so the second starts when we release it
  const uint8_t r[7] = {to_bcd(tm.tm_sec),  // also clears the oscillator-stopped flag
                        to_bcd(tm.tm_min),
                        to_bcd(tm.tm_hour),
                        to_bcd(tm.tm_mday),
                        (uint8_t)tm.tm_wday,
                        to_bcd(tm.tm_mon + 1),
                        to_bcd((tm.tm_year + 1900) % 100)};
  bool ok = write_regs(REG_SECONDS, r, 7);
  uint8_t running = ctrl & (uint8_t)~CTRL1_STOP;
  ok &= write_regs(REG_CTRL1, &running, 1);
  return ok;
}
