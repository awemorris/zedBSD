#!/bin/sh
# Checks pictures drawn smaller or larger than they are, by the CPU renderer
# (--render) and the GPU renderer (--render-gpu):
#   - a picture shrunk by two or more is an average of its texels on the GPU,
#     close to the average over each pixel (100 to 37 and 400 to 77 texels);
#   - a pixelated picture is the same on both renderers, every pixel;
#   - a smooth picture is within 1 on average of the CPU's on the GPU (but the
#     one shrunk from 100 to 37, which the two shrink by different means);
#   - a pixelated pixel shows the texel under its centre, the first of two when
#     the centre is on their edge (64 to 40 on the CPU).
# Last line: browser-image-scale-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-scale-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-image-scale-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-image-scale.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# The pictures: one-texel stripes and checks, and noise.
/usr/bin/python3 - "$work" <<'PY' || { echo "$name: FAIL (pictures)"; exit 1; }
import random
import sys
from PIL import Image

out = sys.argv[1]
random.seed(1)
for name, side in (("stripe.png", 64), ("noise.png", 100), ("noise-large.png", 400)):
    image = Image.new("RGB", (side, side))
    for y in range(side):
        for x in range(side):
            if name == "stripe.png":
                image.putpixel((x, y), (255, 255, 255) if (x + y) % 2 else (0, 0, 0))
            else:
                image.putpixel((x, y), tuple(random.randrange(256) for _ in range(3)))
    image.save("%s/%s" % (out, name))
PY

# Row 0 (top 0): smooth.  Row 1 (top 160): pixelated.  Columns: 64 to 40, 100 to 60, 100 to 37, 400 to 130, 100 to 150
# (larger), 400 to 77, a part of the noise as a background.
cat > "$work/scale.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff;width:900px}img,div,canvas{position:absolute}.p{image-rendering:pixelated}</style>
<script>
var at = [0, 60, 140, 200, 340, 500, 600], pictures = [['stripe.png', 40], ['noise.png', 60], ['noise.png', 37], ['noise-large.png', 130], ['noise.png', 150], ['noise-large.png', 77]];
for (var row = 0; row < 2; row++) {
	pictures.forEach(function (p, n) { document.write('<img class="' + (row ? 'p' : '') + '" src="' + p[0] + '" style="left:' + at[n] + 'px;top:' + row * 160 + 'px;width:' + p[1] + 'px;height:' + p[1] + 'px">'); });
	document.write('<div class="' + (row ? 'p' : '') + '" style="left:600px;top:' + row * 160 + 'px;width:140px;height:140px;background:url(noise.png) 0 0/70px 70px"></div>');
}
</script>
HTML

for renderer in render render-gpu; do
	timeout 300 "$browser" "--$renderer" --output="$work/$renderer.ppm" --width=900 --height=320 "$work/scale.html" > "$work/$renderer.log" 2>&1 || { echo "$name: FAIL ($renderer, see $work/$renderer.log)"; exit 1; }
done

/usr/bin/python3 - "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import math
import sys
from fractions import Fraction
from PIL import Image, ImageChops, ImageStat

work = sys.argv[1]
cpu = Image.open("%s/render.ppm" % work).convert("RGB")
gpu = Image.open("%s/render-gpu.ppm" % work).convert("RGB")
failures = []

CELLS = (("64>40", 0, 40), ("100>60", 60, 60), ("100>37", 140, 37), ("400>130", 200, 130), ("100>150", 340, 150), ("400>77", 500, 77), ("background 100>70", 600, 140))


def cell(image, row, left, side):
    return image.crop((left, row * 160, left + side, row * 160 + side))


def mean_difference(first, second):
    difference = ImageChops.difference(first, second)
    return sum(ImageStat.Stat(difference).mean) / 3


# A smooth picture shrunk by two or more is close to the average of its texels under each pixel.
for source, left, side, most in (("noise.png", 140, 37, 18.0), ("noise-large.png", 500, 77, 10.0)):
    picture = Image.open("%s/%s" % (work, source)).convert("RGB")
    wanted = picture.resize((side, side), Image.BOX)
    mean = mean_difference(cell(gpu, 0, left, side), wanted)
    if mean > most:
        failures.append("GPU %s to %d: mean difference from the average %.1f, more than %.1f" % (source, side, mean, most))

# A pixelated picture is the same on both renderers.
for label, left, side in CELLS:
    difference = ImageChops.difference(cell(cpu, 1, left, side), cell(gpu, 1, left, side))
    worst = max(high for low, high in difference.getextrema())
    if worst != 0:
        failures.append("pixelated %s: the GPU differs from the CPU by up to %d" % (label, worst))

# A smooth picture is about the same on both renderers.
for label, left, side in CELLS:
    if label == "100>37":
        continue
    mean = mean_difference(cell(cpu, 0, left, side), cell(gpu, 0, left, side))
    if mean > 1.0:
        failures.append("smooth %s: mean difference between the GPU and the CPU %.1f" % (label, mean))

# A pixelated pixel of the stripes shows the texel under its centre, the first of two when the centre is on their edge.
shown = cell(cpu, 1, 0, 40)
wrong = 0
for y in range(40):
    for x in range(40):
        u = math.floor(Fraction(2 * x + 1, 2) * Fraction(64, 40) - Fraction(1, 1024))
        v = math.floor(Fraction(2 * y + 1, 2) * Fraction(64, 40) - Fraction(1, 1024))
        value = 255 if (u + v) % 2 else 0
        if shown.getpixel((x, y)) != (value, value, value):
            wrong += 1
if wrong:
    failures.append("CPU pixelated 64 to 40: %d pixels do not show the texel under their centre" % wrong)

for failure in failures:
    print("FAIL " + failure)
sys.exit(1 if failures else 0)
PY

echo "$name: PASS"
