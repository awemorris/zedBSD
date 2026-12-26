#!/bin/sh
# Verifies color emoji rendering in SVG <text>, including multi-codepoint
# sequences (flags, ZWJ family), draw order against outlines, transforms,
# opacity, fill-opacity, text-anchor, tspan, stroke-only, fill="none",
# and <clipPath><text>.
# Last line: browser-svg-text-emoji-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-text-emoji-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-text-emoji-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-svg-text-emoji.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>body { margin: 0; background: #fff; }</style>
<div style="font:32px sans-serif;height:48px;line-height:48px">😀 🇯🇵 👨‍👩‍👧‍👦</div>
<svg width="320" height="360" style="display:block;font:32px sans-serif">
  <!-- Band 1 (y=48..96): SVG emoji sequences matching HTML -->
  <text x="0" y="36">😀 🇯🇵 👨‍👩‍👧‍👦</text>
  <!-- Band 2 (y=96..156): text-anchor=middle at x=160 -->
  <text x="160" y="88" text-anchor="middle">😀</text>
  <!-- Band 3 (y=156..216): rotate + scale on left, tspan with dx/opacity on right -->
  <text x="20" y="138" transform="translate(10,0) rotate(12 40 138) scale(1.25)">😀</text>
  <text x="140" y="146">A<tspan dx="8" opacity="0.5">😀</tspan><tspan dx="8">🇯🇵</tspan></text>
  <!-- Band 4 (y=216..276): draw order (left: emoji over blue rect-like M; right: blue M over emoji) -->
  <text x="20" y="206" fill="blue">M<tspan dx="-28">😀</tspan></text>
  <text x="160" y="206">😀<tspan dx="-28" fill="blue">M</tspan></text>
  <!-- Band 5 (y=276..336): stroke-only (left), fill=none (mid), opacity/fill-opacity=0.5 (right) -->
  <text x="10" y="266" fill="none" stroke="blue" stroke-width="2">😀A</text>
  <text x="110" y="266" fill="none">😀A</text>
  <text x="210" y="266" opacity="0.5">😀</text>
  <text x="260" y="266" fill-opacity="0.5">😀</text>
  <!-- Band 6 (y=336..408): clipPath with emoji -->
  <defs><clipPath id="ce"><text x="10" y="330" font-size="36">😀</text></clipPath></defs>
  <rect x="0" y="288" width="120" height="72" fill="red" clip-path="url(#ce)"/>
</svg>
HTML

timeout 30 "$browser" --render --width=320 --height=408 --output="$work/out.ppm" "$work/test.html" > "$work/render.log" 2>&1 || failures=$((failures + 1))

/usr/bin/python3 -I - "$work/out.ppm" <<'PY' || failures=$((failures + 1))
import sys

w, h = 320, 408
data = open(sys.argv[1], 'rb').read()[-w * h * 3:]
def px(x, y):
    i = (y * w + x) * 3
    return (data[i], data[i + 1], data[i + 2])

def stats(x0, y0, x1, y1):
    nonwhite = colorful = yellow = red = blue = 0
    min_x, max_x = 9999, -1
    for y in range(y0, y1):
        for x in range(x0, x1):
            r, g, b = px(x, y)
            if r < 250 or g < 250 or b < 250:
                nonwhite += 1
                if x < min_x: min_x = x
                if x > max_x: max_x = x
            if max(r, g, b) - min(r, g, b) > 30:
                colorful += 1
            if r > 200 and g > 150 and b < 100:
                yellow += 1
            if r > 200 and g < 50 and b < 50:
                red += 1
            if b > 200 and r < 50 and g < 50:
                blue += 1
    mid = (min_x + max_x) / 2.0 if max_x >= min_x else -1.0
    return dict(nonwhite=nonwhite, colorful=colorful, yellow=yellow, red=red, blue=blue, min_x=min_x, max_x=max_x, mid=mid)

bad = 0
def check(label, cond, detail):
    global bad
    if cond:
        print('PASS', label, detail)
    else:
        print('FAIL', label, detail)
        bad += 1

s_html = stats(0, 0, 320, 48)
s_svg = stats(0, 48, 320, 96)
check('SVG emoji matches HTML', s_svg['colorful'] > 900 and abs(s_svg['colorful'] - s_html['colorful']) < 50,
      f"html={s_html['colorful']} svg={s_svg['colorful']}")

s_mid = stats(0, 96, 320, 156)
check('text-anchor middle', s_mid['colorful'] > 700 and abs(s_mid['mid'] - 160.0) <= 3.0,
      f"colorful={s_mid['colorful']} mid={s_mid['mid']:.1f}")

s_xform = stats(0, 156, 130, 216)
check('rotate+scale emoji', s_xform['colorful'] > 600, f"colorful={s_xform['colorful']}")

s_tspan = stats(135, 156, 320, 216)
check('tspan dx+opacity emoji', s_tspan['colorful'] > 800, f"colorful={s_tspan['colorful']}")

s_ord_l = stats(10, 216, 120, 276)
s_ord_r = stats(150, 216, 260, 276)
check('draw order (emoji over M vs M over emoji)',
      s_ord_l['yellow'] > s_ord_r['yellow'] + 80 and s_ord_r['blue'] > s_ord_l['blue'] + 80,
      f"left=(yellow={s_ord_l['yellow']},blue={s_ord_l['blue']}) right=(yellow={s_ord_r['yellow']},blue={s_ord_r['blue']})")

s_stroke_e = stats(0, 276, 50, 336)
s_stroke_a = stats(48, 276, 100, 336)
check('stroke-only draws color emoji and stroked letter',
      s_stroke_e['yellow'] > 500 and s_stroke_a['blue'] > 80,
      f"emoji_yellow={s_stroke_e['yellow']} a_blue={s_stroke_a['blue']}")

s_none = stats(105, 276, 195, 336)
check('fill=none without stroke draws nothing', s_none['nonwhite'] == 0, f"nonwhite={s_none['nonwhite']}")

s_op = stats(200, 276, 255, 336)
s_fop = stats(255, 276, 315, 336)
check('opacity and fill-opacity fade emoji',
      s_op['colorful'] > 600 and s_op['yellow'] == 0 and s_fop['colorful'] > 600 and s_fop['yellow'] == 0,
      f"op={s_op['colorful']}/{s_op['yellow']} fop={s_fop['colorful']}/{s_fop['yellow']}")

s_clip = stats(0, 336, 120, 408)
check('clipPath text emoji clips red rect', s_clip['red'] > 800 and s_clip['yellow'] == 0,
      f"red={s_clip['red']} yellow={s_clip['yellow']}")

sys.exit(1 if bad else 0)
PY

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
