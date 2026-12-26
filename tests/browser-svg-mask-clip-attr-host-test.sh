#!/bin/sh
# Checks SVG mask and clip-path presentation attributes on the Linux host:
# class declarations without !important beat presentation attributes, outermost
# <svg mask="url(#id)"> applies, clip-path="circle(...)" clips both solid and
# pattern fills, mask="none" / clip-path="url(#missing)" / invalid clip-path
# leave the shape intact, and standalone SVG images without <style> still read
# mask/clip-path attributes without CSS.
# Last line: browser-svg-mask-clip-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-mask-clip-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-mask-clip-attr.XXXXXX")}
name=browser-svg-mask-clip-attr-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Standalone SVG image with no <style>: fast path reads mask & clip-path attributes.
cat > "$work/nostyle.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60">
  <mask id="mi"><rect width="30" height="60" fill="#fff"/></mask>
  <clipPath id="ci"><rect width="60" height="30"/></clipPath>
  <rect width="60" height="60" fill="#088" mask="url(#mi)" clip-path="url(#ci)"/>
</svg>
SVG

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  svg, img { position: absolute; width: 60px; height: 60px; }
  .nomask { mask: none; }
  .noclip { clip-path: none; }
  .winmask { mask: url(#m-win); }
</style>
<body>
<!-- 0: class mask:none (without !important) beats mask presentation attr -->
<svg style="left:10px;top:10px" width="60" height="60">
  <mask id="m0"><rect width="30" height="60" fill="#fff"/></mask>
  <rect class="nomask" width="60" height="60" fill="#e00" mask="url(#m0)"/>
</svg>
<!-- 1: class clip-path:none (without !important) beats clip-path presentation attr -->
<svg style="left:80px;top:10px" width="60" height="60">
  <clipPath id="c1"><rect width="30" height="60"/></clipPath>
  <rect class="noclip" width="60" height="60" fill="#080" clip-path="url(#c1)"/>
</svg>
<!-- 2: outermost <svg mask="url(#m2)"> presentation attr -->
<svg style="left:150px;top:10px" width="60" height="60" mask="url(#m2)">
  <mask id="m2"><rect width="30" height="60" fill="#fff"/></mask>
  <rect width="60" height="60" fill="#00e"/>
</svg>
<!-- 3: clip-path="circle(10px)" presentation attr on solid rect -->
<svg style="left:220px;top:10px" width="60" height="60" viewBox="0 0 60 60">
  <rect x="0" y="0" width="60" height="60" fill="#e00" clip-path="circle(10px)"/>
</svg>
<!-- 4: clip-path="circle(15px)" presentation attr on pattern-filled rect -->
<svg style="left:290px;top:10px" width="60" height="60" viewBox="0 0 60 60">
  <defs>
    <pattern id="p4" width="10" height="10" patternUnits="userSpaceOnUse">
      <rect width="10" height="10" fill="#00e"/>
      <rect width="5" height="5" fill="#e00"/>
    </pattern>
  </defs>
  <rect x="0" y="0" width="60" height="60" fill="url(#p4)" clip-path="circle(15px)"/>
</svg>
<!-- 5: mask="none" overridden by class .winmask (without !important) -->
<svg style="left:10px;top:80px" width="60" height="60">
  <mask id="m-win"><rect width="30" height="60" fill="#fff"/></mask>
  <rect class="winmask" width="60" height="60" fill="#808" mask="none"/>
</svg>
<!-- 6: mask="none" alone leaves shape intact -->
<svg style="left:80px;top:80px" width="60" height="60">
  <rect width="60" height="60" fill="#f80" mask="none"/>
</svg>
<!-- 7: clip-path="url(#missing)" leaves shape intact -->
<svg style="left:150px;top:80px" width="60" height="60">
  <rect width="60" height="60" fill="#080" clip-path="url(#missing)"/>
</svg>
<!-- 8: invalid clip-path syntax acts as if no attribute -->
<svg style="left:220px;top:80px" width="60" height="60">
  <rect width="60" height="60" fill="#00e" clip-path="notashape(10px)"/>
</svg>
<!-- 9: standalone SVG image without <style> still applies mask & clip-path attrs -->
<img src="nostyle.svg" style="left:290px;top:80px">
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 360, 150
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=4):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

white = (255, 255, 255)
red = (238, 0, 0)
green = (0, 136, 0)
blue = (0, 0, 238)
purple = (136, 0, 136)
orange = (255, 136, 0)
teal = (0, 136, 136)

checks = [
    ('0-class-nomask-left', 25, 40, red),
    ('0-class-nomask-right', 55, 40, red),
    ('1-class-noclip-left', 95, 40, green),
    ('1-class-noclip-right', 125, 40, green),
    ('2-outer-svg-mask-left', 165, 40, blue),
    ('2-outer-svg-mask-right', 195, 40, white),
    ('3-clip-circle-center', 250, 40, red),
    ('3-clip-circle-outside', 230, 20, white),
    ('4-pattern-clip-circle-center', 320, 40, None),
    ('4-pattern-clip-circle-outside', 298, 18, white),
    ('5-class-beats-mask-none-left', 25, 110, purple),
    ('5-class-beats-mask-none-right', 55, 110, white),
    ('6-mask-none-alone', 110, 110, orange),
    ('7-clip-missing-id', 180, 110, green),
    ('8-clip-invalid-syntax', 250, 110, blue),
    ('9-nostyle-img-topleft', 305, 95, teal),
    ('9-nostyle-img-topright', 335, 95, white),
    ('9-nostyle-img-bottomleft', 305, 125, white),
]

bad = []
for label, x, y, expect in checks:
    got = at(x, y)
    if expect is None:
        if close(got, white):
            bad.append(f'{label}: got {got}, expected non-white')
    elif not close(got, expect):
        bad.append(f'{label}: got {got}, expected {expect}')

if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

for mode in render render-gpu; do
	out="$work/$mode.ppm"
	if ! "$browser" "--$mode" --output="$out" --width=360 --height=150 "$work/page.html" >/dev/null 2>&1; then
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
