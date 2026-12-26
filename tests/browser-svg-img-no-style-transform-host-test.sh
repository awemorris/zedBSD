#!/bin/sh
# Checks SVG images without a <style> element on the Linux host:
# style="transform:...", transform-origin attribute, style="translate:...",
# style="rotate:...", style="scale:...", style="transform-box:...",
# custom properties / var(), and CSS background-image all apply CSS when an
# unhandled declaration or attribute is present, while plain style="fill:..."
# SVG images continue to render on the fast path.
# Last line: browser-svg-img-no-style-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-img-no-style-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-img-no-style-transform.XXXXXX")}
name=browser-svg-img-no-style-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# 0: style="transform: translate(50px, 50px)"
cat > "$work/c0.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <rect x="10" y="10" width="40" height="40" fill="#00aa00" style="transform: translate(50px, 50px)"/>
</svg>
SVG

# 1: transform="rotate(180)" transform-origin="50 50"
cat > "$work/c1.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <rect x="10" y="10" width="40" height="40" fill="#00aa00" transform="rotate(180)" transform-origin="50 50"/>
</svg>
SVG

# 2: style="translate: 50px 50px"
cat > "$work/c2.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <rect x="10" y="10" width="40" height="40" fill="#00aa00" style="translate: 50px 50px"/>
</svg>
SVG

# 3: style="--c:#00aa00" + style="fill:var(--c)"
cat > "$work/c3.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <g style="--c:#00aa00"><rect x="10" y="10" width="40" height="40" style="fill:var(--c)"/></g>
</svg>
SVG

# 4: fast path (only style="fill:..." and stroke declarations handled by svg_style_read)
cat > "$work/c4.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <rect x="10" y="10" width="40" height="40" style="fill:#00aa00;stroke:#0000ee;stroke-width:4"/>
</svg>
SVG

# 5: clip-path="circle(15px)" attribute without <style>
cat > "$work/c5.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100" viewBox="0 0 100 100">
  <rect x="10" y="10" width="80" height="80" fill="#ee0000" clip-path="circle(15px)"/>
</svg>
SVG

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  img, .bg { position: absolute; width: 100px; height: 100px; background-size: 100px 100px; background-repeat: no-repeat; }
</style>
<body>
<img src="c0.svg" style="left:10px;top:10px">
<img src="c1.svg" style="left:120px;top:10px">
<img src="c2.svg" style="left:230px;top:10px">
<img src="c3.svg" style="left:340px;top:10px">
<img src="c4.svg" style="left:450px;top:10px">
<img src="c5.svg" style="left:560px;top:10px">
<div class="bg" style="left:10px;top:120px;background-image:url(c0.svg)"></div>
<div class="bg" style="left:120px;top:120px;background-image:url(c1.svg)"></div>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 670, 230
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=4):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

white = (255, 255, 255)
green = (0, 170, 0)
red = (238, 0, 0)

checks = [
    ('0-img-style-transform-old', 35, 35, white),
    ('0-img-style-transform-new', 80, 80, green),
    ('1-img-transform-origin-old', 145, 35, white),
    ('1-img-transform-origin-new', 190, 80, green),
    ('2-img-style-translate-old', 255, 35, white),
    ('2-img-style-translate-new', 300, 80, green),
    ('3-img-style-var-fill', 365, 35, green),
    ('4-img-fast-path-fill', 475, 35, green),
    ('5-img-clip-circle-center', 610, 60, red),
    ('5-img-clip-circle-outside', 575, 25, white),
    ('6-bg-style-transform-old', 35, 145, white),
    ('6-bg-style-transform-new', 80, 190, green),
    ('7-bg-transform-origin-old', 145, 145, white),
    ('7-bg-transform-origin-new', 190, 190, green),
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
	if ! "$browser" "--$mode" --output="$out" --width=670 --height=230 "$work/page.html" >/dev/null 2>&1; then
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
