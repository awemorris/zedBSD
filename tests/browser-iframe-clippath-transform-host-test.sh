#!/bin/sh
# Verifies that HTML clip-path url() referencing an SVG clipPath inside an
# iframe (and a nested iframe) resolves CSS transform on the clipPath and its
# child shapes from the clipPath's owning document style rather than the
# top-level page's style, for both rendering and hit-testing, without extra
# layouts.
# Last line: browser-iframe-clippath-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-clippath-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-clippath-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/iframe-clippath-transform.XXXXXX") || exit 1
fi
failures=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<title>iframe clipPath CSS transform</title>
<style>
html, body { margin: 0; padding: 0; background: #fff; }
iframe { display: block; border: 0; width: 100px; height: 250px; }
</style>
<svg width="0" height="0" style="display:block">
  <defs>
    <clipPath id="cm" transform="translate(0, 0)" style="transform: translateX(50px)">
      <rect width="50" height="50"/>
    </clipPath>
  </defs>
</svg>
<div style="width:100px;height:50px;background:#008080;clip-path:url(#cm)"></div>
<iframe id="f" srcdoc="<!DOCTYPE html><meta charset=utf-8><style>
html, body { margin: 0; padding: 0; background: #fff; }
#c3 { transform: translateX(50px); }
iframe { display: block; border: 0; width: 100px; height: 50px; }
</style>
<svg width='0' height='0' style='display:block'>
  <defs>
    <clipPath id='c1' transform='translate(0, 0)' style='transform: translateX(50px)'>
      <rect width='50' height='50'/>
    </clipPath>
    <clipPath id='c2'>
      <rect width='50' height='50' transform='translate(0, 0)' style='transform: translateX(50px)'/>
    </clipPath>
    <clipPath id='c3' transform='translate(0, 0)'>
      <rect width='50' height='50'/>
    </clipPath>
    <clipPath id='c4' clipPathUnits='objectBoundingBox' transform='translate(0, 0)' style='transform: translateX(50px)'>
      <rect width='0.5' height='1'/>
    </clipPath>
  </defs>
</svg>
<div id='d1' style='width:100px;height:50px;background:#0000ff;clip-path:url(#c1)'></div>
<div id='d2' style='width:100px;height:50px;background:#008000;clip-path:url(#c2)'></div>
<div id='d3' style='width:100px;height:50px;background:#ff0000;clip-path:url(#c3)'></div>
<div id='d4' style='width:100px;height:50px;background:#800080;clip-path:url(#c4)'></div>
<iframe srcdoc=&quot;<!DOCTYPE html><meta charset=utf-8><style>html,body{margin:0;padding:0;background:#fff}#cn{transform:translateX(50px)}</style><svg width='0' height='0' style='display:block'><defs><clipPath id='cn' transform='translate(0, 0)'><rect width='50' height='50'/></clipPath></defs></svg><div style='width:100px;height:50px;background:#ff8000;clip-path:url(#cn)'></div>&quot;></iframe>
"></iframe>
HTML

if ! timeout 60 "$browser" --render --stats --width=100 --height=300 --output="$work/out.ppm" "$work/page.html" > "$work/render.log" 2>&1; then
	echo "FAIL render"
	cat "$work/render.log"
	echo "$name: FAIL"
	exit 1
fi

/usr/bin/python3 -I - "$work/out.ppm" <<'PY' || failures=$((failures + 1))
import sys

w, h = 100, 300
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - w * h * 3:]

def px(x, y):
    o = (y * w + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

cases = [
    ('main-clipPath-inline', 25, (0, 128, 128)),
    ('iframe-clipPath-inline', 75, (0, 0, 255)),
    ('iframe-child-inline', 125, (0, 128, 0)),
    ('iframe-clipPath-sheet', 175, (255, 0, 0)),
    ('iframe-objectBoundingBox', 225, (128, 0, 128)),
    ('nested-iframe-clipPath', 275, (255, 128, 0)),
]

bad = 0
for label, y, expected in cases:
    left = px(25, y)
    right = px(75, y)
    if left == (255, 255, 255) and right == expected:
        print('PASS', label, left, right)
    else:
        print('FAIL', label, 'left=', left, 'right=', right, 'expected=(255,255,255)/', expected)
        bad += 1
sys.exit(1 if bad else 0)
PY

lcount=$(sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' "$work/render.log" | tail -n 1)
if [ -n "$lcount" ] && [ "$lcount" -le 3 ]; then
	echo "PASS layout.count=$lcount"
else
	echo "FAIL layout.count=$lcount"
	failures=$((failures + 1))
fi

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
