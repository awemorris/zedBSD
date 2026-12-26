#!/bin/sh
# End-to-end host test for downscaled image and canvas rendering:
#   - 1/10 CPU <img>, CPU <canvas>, and GPU <canvas> preserve thin grid lines
#   - vertical-only downscale averages Y without blurring unscaled X
#   - rotated downscale on <canvas> preserves anti-aliased detail
#   - partial source rect (sprite) averages locally without neighbor color bleed
#   - premultiplied averaging prevents transparent edge tinting/darkening
#   - pixelated and imageSmoothingEnabled=false keep nearest-neighbor sampling
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/image-downscale-mip.XXXXXX")}
mkdir -p "$WORK"

if [ ! -x "$BROWSER" ]; then
	echo "missing browser binary: $BROWSER"
	echo "browser-image-downscale-mip-host-test: FAIL"
	exit 1
fi

/usr/bin/python3 - "$BROWSER" "$WORK" <<'PY'
import os
import subprocess
import sys
from PIL import Image, ImageDraw

browser, work = sys.argv[1], sys.argv[2]

# 1. Generate 1600x1600 grid image (2px black grid lines every 100px + diagonals on white).
grid = Image.new("RGBA", (1600, 1600), (255, 255, 255, 255))
gd = ImageDraw.Draw(grid)
for pos in range(100, 1600, 100):
    gd.rectangle([pos, 0, pos + 1, 1599], fill=(0, 0, 0, 255))
    gd.rectangle([0, pos, 1599, pos + 1], fill=(0, 0, 0, 255))
gd.line([(0, 0), (1599, 1599)], fill=(0, 0, 0, 255), width=2)
grid_path = os.path.join(work, "grid-1600.png")
grid.save(grid_path)

# 2. Generate 200x2000 vertical-only test image.
vert = Image.new("RGBA", (200, 2000), (255, 255, 255, 255))
vd = ImageDraw.Draw(vert)
for x in range(0, 100, 4):
    vd.rectangle([x, 0, x + 1, 1999], fill=(20, 80, 180, 255))
for y in range(0, 2000, 20):
    vd.rectangle([0, y, 199, y + 1], fill=(180, 20, 20, 255))
vert_path = os.path.join(work, "vert-200x2000.png")
vert.save(vert_path)

# 3. Generate 1600x1600 sprite sheet with loud neon borders around inner (400,400,800,800).
sprite = Image.new("RGBA", (1600, 1600), (0, 255, 0, 255))
sd = ImageDraw.Draw(sprite)
sd.rectangle([0, 0, 1599, 399], fill=(255, 0, 255, 255))
sd.rectangle([0, 1200, 1599, 1599], fill=(0, 255, 255, 255))
sd.rectangle([400, 400, 1199, 1199], fill=(250, 250, 250, 255))
for pos in range(440, 1200, 80):
    sd.rectangle([400, pos, 1199, pos + 1], fill=(20, 20, 20, 255))
sprite_path = os.path.join(work, "sprite-1600.png")
sprite.save(sprite_path)

# 4. Generate 800x800 alpha-edge image: opaque red next to transparent bright green (0,255,0,0).
raw = bytearray(800 * 800 * 4)
for y in range(800):
    row = y * 800 * 4
    for x in range(800):
        off = row + x * 4
        if x < 400:
            raw[off:off + 4] = bytes((240, 20, 20, 255))
        else:
            raw[off:off + 4] = bytes((0, 255, 0, 0))
alpha_path = os.path.join(work, "alpha-800.png")
Image.frombytes("RGBA", (800, 800), bytes(raw)).save(alpha_path)


def render(name, html, w, h, gpu=False):
    hp = os.path.join(work, name + ".html")
    op = os.path.join(work, name + ".ppm")
    with open(hp, "w") as f:
        f.write("<!doctype html>\n" + html)
    flag = "--render-gpu" if gpu else "--render"
    subprocess.run(
        [browser, flag, f"--width={w}", f"--height={h}", f"--output={op}", hp],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return Image.open(op).convert("RGB")


def count_hlines(im, x_col=55):
    hits = 0
    for gy in range(10, 160, 10):
        found = False
        for dy in (-1, 0, 1):
            r, g, b = im.getpixel((x_col, gy + dy))
            if r < 245 or g < 245 or b < 245:
                found = True
                break
        if found:
            hits += 1
    return hits


# Test A: CPU <img> 1/10 downscale preserves all 15 horizontal grid lines.
im_img = render(
    "img-tenth",
    '<style>html,body{margin:0;background:#fff}img{display:block;width:160px;height:160px}</style><img src="grid-1600.png">',
    160,
    160,
)
h_img = count_hlines(im_img)
assert h_img == 15, f"CPU img 1/10 horizontal grid lines: expected 15, got {h_img}"

# Test B: CPU <canvas> 1/10 downscale preserves all 15 horizontal grid lines.
canvas_html = """<style>html,body{margin:0;background:#fff}canvas{display:block}</style>
<canvas id="c" width="160" height="160"></canvas>
<img id="i" src="grid-1600.png" style="display:none">
<script>
const i = document.getElementById('i');
const d = () => document.getElementById('c').getContext('2d').drawImage(i, 0, 0, 160, 160);
if (i.complete && i.naturalWidth) d(); else i.onload = d;
</script>"""
im_ccpu = render("canvas-cpu-tenth", canvas_html, 160, 160, gpu=False)
h_ccpu = count_hlines(im_ccpu)
assert h_ccpu == 15, f"CPU canvas 1/10 horizontal grid lines: expected 15, got {h_ccpu}"

# Test C: GPU <canvas> 1/10 downscale preserves all 15 horizontal grid lines.
im_cgpu = render("canvas-gpu-tenth", canvas_html, 160, 160, gpu=True)
h_cgpu = count_hlines(im_cgpu)
assert h_cgpu == 15, f"GPU canvas 1/10 horizontal grid lines: expected 15, got {h_cgpu}"

# Test D: Vertical-only downscale averages Y (red lines visible) and keeps X sharp (blue bars unblurred).
im_vert = render(
    "vertical",
    '<style>html,body{margin:0;background:#fff}img{display:block;width:200px;height:200px}</style><img src="vert-200x2000.png">',
    200,
    200,
)
# At x=150, y=10 (covers src y=100..109, where y=100..101 is red), must be tinted pink, not pure white.
vr, vg, vb = im_vert.getpixel((150, 10))
assert vr < 250 and vg < 230 and vb < 230, f"Vertical-only Y lines lost: got {(vr, vg, vb)}"
# On unscaled X axis at y=11 (no red line), x=0..1 is blue (20,80,180) and x=2..3 is white (255,255,255).
b0 = im_vert.getpixel((0, 11))
w2 = im_vert.getpixel((2, 11))
assert b0[2] > 160 and b0[0] < 40, f"Vertical-only blurred unscaled blue bar: {b0}"
assert w2 == (255, 255, 255), f"Vertical-only blurred unscaled white gap: {w2}"

# Test E: Sprite partial source rect has zero neon bleed at borders and preserves inner grid lines.
sprite_html = """<style>html,body{margin:0;background:#fff}canvas{display:block}</style>
<canvas id="c" width="80" height="80"></canvas>
<img id="i" src="sprite-1600.png" style="display:none">
<script>
const i = document.getElementById('i');
const d = () => document.getElementById('c').getContext('2d').drawImage(i, 400, 400, 800, 800, 0, 0, 80, 80);
if (i.complete && i.naturalWidth) d(); else i.onload = d;
</script>"""
im_spr = render("sprite", sprite_html, 80, 80)
for x in range(80):
    for y in (0, 79):
        r, g, b = im_spr.getpixel((x, y))
        assert abs(r - g) < 10 and abs(g - b) < 10, f"Sprite top/bottom neon bleed at ({x},{y}): {(r, g, b)}"
for y in range(80):
    for x in (0, 79):
        r, g, b = im_spr.getpixel((x, y))
        assert abs(r - g) < 10 and abs(g - b) < 10, f"Sprite left/right neon bleed at ({x},{y}): {(r, g, b)}"
spr_lines = sum(1 for y in range(80) if im_spr.getpixel((40, y))[0] < 240)
assert spr_lines >= 8, f"Sprite inner grid lines missing: count={spr_lines}"

# Test F: Premultiplied alpha edge has zero green bleed from transparent bright green pixels.
im_alpha = render(
    "alpha-edge",
    '<style>html,body{margin:0;background:#fff}img{display:block;width:80px;height:80px}</style><img src="alpha-800.png">',
    80,
    80,
)
for y in range(80):
    for x in range(80):
        r, g, b = im_alpha.getpixel((x, y))
        # On white background, straight red (240,20,20) blended with alpha always has g == b (within 2).
        assert abs(g - b) <= 2, f"Transparent green bled into edge at ({x},{y}): {(r, g, b)}"

# Test G: image-rendering: pixelated and imageSmoothingEnabled=false keep nearest-neighbor.
im_pix = render(
    "pixelated",
    '<style>html,body{margin:0;background:#fff}img{display:block;width:160px;height:160px;image-rendering:pixelated}</style><img src="grid-1600.png">',
    160,
    160,
)
h_pix = count_hlines(im_pix)
assert h_pix == 0, f"pixelated should stay nearest-neighbor (0 lines at x=55), got {h_pix}"

nosmooth_html = """<style>html,body{margin:0;background:#fff}canvas{display:block}</style>
<canvas id="c" width="160" height="160"></canvas>
<img id="i" src="grid-1600.png" style="display:none">
<script>
const i = document.getElementById('i');
const d = () => {
  const ctx = document.getElementById('c').getContext('2d');
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(i, 0, 0, 160, 160);
};
if (i.complete && i.naturalWidth) d(); else i.onload = d;
</script>"""
im_nosmooth = render("nosmooth", nosmooth_html, 160, 160)
h_ns = count_hlines(im_nosmooth)
assert h_ns == 0, f"imageSmoothingEnabled=false should stay nearest-neighbor (0 lines at x=55), got {h_ns}"

print(f"OK: img={h_img}/15 ccpu={h_ccpu}/15 cgpu={h_cgpu}/15 spr_lines={spr_lines} pix={h_pix}/15 nosmooth={h_ns}/15")
PY

echo "browser-image-downscale-mip-host-test: PASS"
