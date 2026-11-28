#!/usr/bin/env python3
"""Reset the clock and print its serial log for N seconds (default 25).

Run with PlatformIO's Python, which has pyserial:
  ~/.local/share/uv/tools/platformio/bin/python tools/monitor.py [seconds] [port]
"""
import sys, time
import serial

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 25
port = sys.argv[2] if len(sys.argv) > 2 else "/dev/cu.usbmodem101"
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.2
s.dtr = s.rts = False
s.open()
s.rts = True; time.sleep(0.1); s.rts = False  # reset into the app
end, buf = time.time() + secs, b""
while time.time() < end:
    buf += s.read(4096)
text = buf.decode("utf-8", "replace")
print(text[max(text.find("[lcd]"), 0):])
