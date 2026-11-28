#!/bin/sh
# Build and run the desktop preview. Pass "24" for 24-hour mode.
set -e
cd "$(dirname "$0")/.."
mkdir -p sim/out
c++ -std=c++17 -O2 -Wall -o sim/out/sim sim/sim_main.cpp src/face.cpp
./sim/out/sim "$@"
python3 - <<'EOF'
import glob, os
from PIL import Image
files = sorted(glob.glob("sim/out/*.ppm"))
imgs = []
for f in files:
    im = Image.open(f).convert("RGB")
    im.save(f[:-4] + ".png")
    os.remove(f)
    imgs.append(im)
cols = 4
rows = (len(imgs) + cols - 1) // cols
sheet = Image.new("RGB", (cols * 360, rows * 360), (38, 38, 38))
for i, im in enumerate(imgs):
    sheet.paste(im, ((i % cols) * 360, (i // cols) * 360))
sheet.save("sim/out/_sheet.png")
print("wrote", len(imgs), "previews to sim/out/")
EOF
