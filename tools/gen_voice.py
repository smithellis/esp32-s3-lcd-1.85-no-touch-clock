#!/usr/bin/env python3
"""Generate the spoken-time clips with the macOS `say` command.

Usage: python3 tools/gen_voice.py [voice]      (writes src/voice.bin)

Clips (16 kHz, 16-bit mono), in this order:
  0-11   "It's one" .. "It's twelve"
  12     "o'clock"
  13-71  minutes 1..59 ("oh five", "forty two")
  72-73  "A M", "P M"
File layout: uint32 count, then count x (uint32 offset_samples, uint32
length_samples), then the samples.
"""
import array, os, struct, subprocess, sys, tempfile, wave

RATE = 16000
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "src", "voice.bin")
voice = sys.argv[1] if len(sys.argv) > 1 else None

ONES = "zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen".split()
TENS = {2: "twenty", 3: "thirty", 4: "forty", 5: "fifty"}


def words(n):
    if n < 20:
        return ONES[n]
    return TENS[n // 10] + ("" if n % 10 == 0 else " " + ONES[n % 10])


texts = ["It's %s" % words(h) for h in range(1, 13)]
texts.append("o'clock")
texts += [("oh " + words(m)) if m < 10 else words(m) for m in range(1, 60)]
texts += ["A M", "P M"]


def speak(text, path):
    cmd = ["say", "-o", path, "--file-format=WAVE", "--data-format=LEI16@%d" % RATE]
    if voice:
        cmd += ["-v", voice]
    subprocess.run(cmd + [text], check=True)
    with wave.open(path) as w:
        assert w.getframerate() == RATE and w.getsampwidth() == 2 and w.getnchannels() == 1
        return array.array("h", w.readframes(w.getnframes()))


def trim(s, pad=int(0.03 * RATE), thresh=400):
    idx = [i for i, v in enumerate(s) if abs(v) > thresh]
    if not idx:
        return s
    a, b = max(0, idx[0] - pad), min(len(s), idx[-1] + pad)
    s = s[a:b]
    fade = min(160, len(s) // 2)  # 10 ms fades so clips join without clicks
    for i in range(fade):
        s[i] = int(s[i] * i / fade)
        s[-1 - i] = int(s[-1 - i] * i / fade)
    return s


clips = []
with tempfile.TemporaryDirectory() as tmp:
    for i, t in enumerate(texts):
        clips.append(trim(speak(t, os.path.join(tmp, "c%d.wav" % i))))
peak = max(max(abs(v) for v in c) for c in clips)
scale = 0.9 * 32767 / peak
table, blob, off = [], array.array("h"), 0
for c in clips:
    table.append((off, len(c)))
    blob.extend(int(v * scale) for v in c)
    off += len(c)
with open(OUT, "wb") as f:
    f.write(struct.pack("<I", len(clips)))
    for o, n in table:
        f.write(struct.pack("<II", o, n))
    f.write(blob.tobytes())
print("%d clips, %.1f s of audio, %d KB -> src/voice.bin" % (len(clips), off / RATE, os.path.getsize(OUT) // 1024))
