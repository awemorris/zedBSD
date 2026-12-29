#!/bin/sh
# Checks on the Linux host that an HTML box's clip-path cuts it in its shape,
# not the rectangle around it: polygon() (with a content-box reference), path()
# with a hole, shape(), and url() of a clipPath with a path or two circles; and
# that elementFromPoint finds nothing where a polygon() or path() does not
# show.  The expected pixels are worked out by hand.  Each page is rendered
# with the CPU and with the GPU, and at a device scale of 2.
# Last line: browser-clip-path-box-outline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-path-box-outline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-path-box-outline.XXXXXX")}
name=browser-clip-path-box-outline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  div { position: absolute; width: 100px; height: 100px; background: #0000ff; }
</style>
<body>
<svg width="0" height="0" style="position:absolute">
  <clipPath id="tri"><path d="M50 0L100 100L0 100z"/></clipPath>
  <clipPath id="two" clipPathUnits="objectBoundingBox"><circle cx=".3" cy=".3" r=".2"/><circle cx=".7" cy=".7" r=".2"/></clipPath>
</svg>
<div id="polygon" style="left:0;top:0;clip-path:polygon(50% 0,100% 100%,0 100%)"></div>
<div id="hole" style="left:110px;top:0;clip-path:path(evenodd,'M0 0H100V100H0Z M25 25H75V75H25Z')"></div>
<div style="left:220px;top:0;clip-path:shape(from 0 0,line to 100% 0,line to 0 100%,close)"></div>
<div style="left:330px;top:0;clip-path:url(#tri)"></div>
<div style="left:440px;top:0;clip-path:url(#two)"></div>
<div style="left:0;top:110px;width:60px;height:60px;padding:20px;clip-path:polygon(0 0,100% 0,0 100%) content-box"></div>
<script>
function at(x, y) { var e = document.elementFromPoint(x, y); return e && e.id ? e.id : 'none'; }
console.log('HIT ' + [at(50, 50), at(10, 10), at(120, 10), at(160, 50)].join(' '));
</script>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

scale = int(sys.argv[2])
data = open(sys.argv[1], 'rb').read()
width, height = 560 * scale, 220 * scale
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * scale * width + x * scale) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

blue = (0, 0, 255)
white = (255, 255, 255)
checks = [
    ('polygon-inside', 50, 50, blue), ('polygon-bottom', 50, 90, blue),
    ('polygon-left-of-slope', 10, 10, white), ('polygon-right-of-slope', 90, 10, white),
    ('path-ring', 120, 10, blue), ('path-hole', 160, 50, white),
    ('shape-inside', 240, 20, blue), ('shape-outside', 300, 80, white),
    ('url-path-inside', 380, 60, blue), ('url-path-outside', 340, 10, white),
    ('url-circle-first', 470, 30, blue), ('url-circle-second', 510, 70, blue), ('url-circles-outside', 510, 30, white),
    ('content-box-inside', 30, 130, blue), ('content-box-beyond-slope', 75, 185, white), ('content-box-padding', 5, 115, white),
]

bad = []
for label, x, y, expect in checks:
    got = at(x, y)
    if any(abs(got[i] - expect[i]) > 4 for i in range(3)):
        bad.append(f'{label}: got {got}, expected {expect}')
if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

for run in render:1 render-gpu:1 render:2; do
	mode=${run%:*}
	scale=${run#*:}
	out="$work/$mode-$scale"
	if ! timeout 60 "$browser" "--$mode" --output="$out.ppm" --width=$((560 * scale)) --height=$((220 * scale)) \
	    --device-scale="$scale" "$work/page.html" >/dev/null 2>"$out.log"; then
		echo "$name: $mode at scale $scale: render failed"
		status=1
		continue
	fi
	if ! /usr/bin/python3 "$work/check.py" "$out.ppm" "$scale"; then
		echo "$name: $mode at scale $scale: mismatch"
		status=1
	fi
	if ! grep -qx 'console: HIT polygon none hole none' "$out.log"; then
		echo "$name: $mode at scale $scale: elementFromPoint:" "$(grep '^console: HIT' "$out.log")"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
