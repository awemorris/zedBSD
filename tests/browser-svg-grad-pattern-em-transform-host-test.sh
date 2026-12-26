#!/bin/sh
# Checks gradient & pattern coordinate em units (including href chains using
# the declaring element's font-size, href cycle termination, % and rem
# invariance) and CSS transform / transform-origin on <pattern> and
# <linearGradient> on the Linux host.
# Last line: browser-svg-grad-pattern-em-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-grad-pattern-em-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-grad-pattern-em-transform.XXXXXX")}
name=browser-svg-grad-pattern-em-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  svg { position: absolute; }
</style>
<body>
<!-- 0: linearGradient userSpaceOnUse x2="2em" in font-size:40px svg (2em = 80px) -->
<svg style="left:10px;top:10px;font-size:40px" width="100" height="60">
  <defs>
    <linearGradient id="g0" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="2em" y2="0">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
  </defs>
  <rect width="100" height="60" fill="url(#g0)"/>
</svg>
<!-- 1: linearGradient own style="font-size:40px" in font-size:10px svg -->
<svg style="left:120px;top:10px;font-size:10px" width="100" height="60">
  <defs>
    <linearGradient id="g1" style="font-size:40px" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="2em" y2="0">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
  </defs>
  <rect width="100" height="60" fill="url(#g1)"/>
</svg>
<!-- 2: href chain: gref (font-size:10px) inherits x2="2em" from gbase (font-size:40px) -->
<svg style="left:230px;top:10px;font-size:10px" width="100" height="60">
  <defs>
    <linearGradient id="gbase" style="font-size:40px" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="2em" y2="0">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
    <linearGradient id="gref" style="font-size:10px" href="#gbase"/>
  </defs>
  <rect width="100" height="60" fill="url(#gref)"/>
</svg>
<!-- 3: href cycle terminates cleanly -->
<svg style="left:340px;top:10px;font-size:40px" width="100" height="60">
  <defs>
    <linearGradient id="gc1" href="#gc2" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="2em" y2="0"/>
    <linearGradient id="gc2" href="#gc1">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
  </defs>
  <rect width="100" height="60" fill="url(#gc1)"/>
</svg>
<!-- 4: % invariance (80% of 100px = 80px) and rem invariance -->
<svg style="left:10px;top:80px;font-size:40px" width="100" height="60">
  <defs>
    <linearGradient id="gpct" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="80%" y2="0">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
    <linearGradient id="grem" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="2rem" y2="0">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
  </defs>
  <rect width="100" height="30" fill="url(#gpct)"/>
  <rect y="30" width="100" height="30" fill="url(#grem)"/>
</svg>
<!-- 5: pattern userSpaceOnUse width="2em" in font-size:40px svg (tile 80px) -->
<svg style="left:120px;top:80px;font-size:40px" width="100" height="60">
  <defs>
    <pattern id="p5" patternUnits="userSpaceOnUse" width="2em" height="60">
      <rect x="0" y="0" width="40" height="60" fill="#e00"/>
      <rect x="40" y="0" width="40" height="60" fill="#080"/>
    </pattern>
  </defs>
  <rect width="100" height="60" fill="url(#p5)"/>
</svg>
<!-- 6: pattern with CSS style="transform: translate(30px, 0px)" -->
<svg style="left:230px;top:80px" width="60" height="60">
  <defs>
    <pattern id="p6" patternUnits="userSpaceOnUse" width="60" height="60" style="transform: translate(30px, 0px)">
      <rect x="0" y="0" width="30" height="60" fill="#e00"/>
      <rect x="30" y="0" width="30" height="60" fill="#00e"/>
    </pattern>
  </defs>
  <rect width="60" height="60" fill="url(#p6)"/>
</svg>
<!-- 7: pattern with transform-origin: 30px 30px; transform: rotate(90deg) -->
<svg style="left:300px;top:80px" width="60" height="60">
  <defs>
    <pattern id="p7" patternUnits="userSpaceOnUse" width="60" height="60" style="transform-origin: 30px 30px; transform: rotate(90deg)">
      <rect x="0" y="0" width="30" height="60" fill="#e00"/>
      <rect x="30" y="0" width="30" height="60" fill="#00e"/>
    </pattern>
  </defs>
  <rect width="60" height="60" fill="url(#p7)"/>
</svg>
<!-- 8: linearGradient with transform-origin: 30px 30px; transform: rotate(90deg) -->
<svg style="left:370px;top:80px" width="60" height="60">
  <defs>
    <linearGradient id="g8" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="60" y2="0" style="transform-origin: 30px 30px; transform: rotate(90deg)">
      <stop offset="0" stop-color="#e00"/>
      <stop offset="1" stop-color="#00e"/>
    </linearGradient>
  </defs>
  <rect width="60" height="60" fill="url(#g8)"/>
</svg>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 450, 150
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=10):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

red = (238, 0, 0)
green = (0, 136, 0)
blue = (0, 0, 238)
mid = (119, 0, 119)

checks = [
    ('0-grad-em-mid', 50, 40, mid),
    ('1-grad-own-em-mid', 160, 40, mid),
    ('2-grad-href-owner-em-mid', 270, 40, mid),
    ('3-grad-href-cycle-mid', 380, 40, mid),
    ('4-grad-pct-mid', 50, 95, mid),
    ('4-grad-rem-invariant', 50, 125, blue),
    ('5-pat-em-green', 170, 110, green),
    ('6-pat-css-translate-left', 245, 110, blue),
    ('6-pat-css-translate-right', 275, 110, red),
    ('7-pat-transform-origin-top', 330, 95, red),
    ('7-pat-transform-origin-bot', 330, 125, blue),
    ('8-grad-transform-origin-top', 400, 85, (218, 0, 20)),
    ('8-grad-transform-origin-mid', 400, 110, mid),
    ('8-grad-transform-origin-bot', 400, 135, (20, 0, 218)),
]

bad = []
for label, x, y, expect in checks:
    got = at(x, y)
    if not close(got, expect):
        bad.append(f'{label}: got {got}, expected {expect}')

if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

for mode in render render-gpu; do
	out="$work/$mode.ppm"
	if ! "$browser" "--$mode" --output="$out" --width=450 --height=150 "$work/page.html" >/dev/null 2>&1; then
		echo "$name: $mode render failed"
		status=1
		continue
	fi
	if ! /usr/bin/python3 "$work/check.py" "$out"; then
		echo "$name: $mode mismatch"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
