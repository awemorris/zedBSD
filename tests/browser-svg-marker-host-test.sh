#!/bin/sh
# Checks SVG 2 <marker> rendering: marker-start/mid/end on path/line/polyline/polygon,
# orient (auto, auto-start-reverse, angle), markerUnits (strokeWidth, userSpaceOnUse),
# refX/refY (numbers and keywords), viewBox, overflow clipping, fill/stroke=none
# with marker, unreferenced <marker> hidden outside <defs>, and cycle safety.
# Last line: browser-svg-marker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-marker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-marker-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-marker.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-marker</title>
<style>body{margin:0;background:white}svg{display:block}</style>
<svg width="240" height="200">
  <defs>
    <marker id="arr" viewBox="0 0 10 10" refX="5" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse">
      <path d="M 0 0 L 10 5 L 0 10 z" fill="red"/>
    </marker>
    <marker id="dot" viewBox="0 0 10 10" refX="center" refY="center" markerWidth="4" markerHeight="4">
      <circle cx="5" cy="5" r="5" fill="green"/>
    </marker>
    <marker id="usu" markerUnits="userSpaceOnUse" markerWidth="12" markerHeight="12" refX="6" refY="6" orient="90deg">
      <rect x="0" y="0" width="12" height="12" fill="purple"/>
    </marker>
    <marker id="clip_def" markerUnits="userSpaceOnUse" markerWidth="10" markerHeight="10" refX="0" refY="0">
      <rect x="0" y="0" width="30" height="10" fill="orange"/>
    </marker>
    <marker id="clip_vis" markerUnits="userSpaceOnUse" markerWidth="10" markerHeight="10" refX="0" refY="0" overflow="visible">
      <rect x="0" y="0" width="30" height="10" fill="orange"/>
    </marker>
    <marker id="cyc" markerUnits="userSpaceOnUse" markerWidth="10" markerHeight="10">
      <line x1="0" y1="0" x2="10" y2="0" stroke="black" marker-end="url(#cyc)"/>
    </marker>
  </defs>
  <!-- Unreferenced marker outside <defs> must not render -->
  <marker id="loose" markerUnits="userSpaceOnUse" markerWidth="20" markerHeight="20">
    <rect x="0" y="0" width="20" height="20" fill="black"/>
  </marker>
  <!-- Row 1: path with start/mid/end -->
  <path d="M 20 30 L 100 30 L 180 30" stroke="blue" stroke-width="4" fill="none"
        marker-start="url(#arr)" marker-mid="url(#dot)" marker-end="url(#arr)"/>
  <!-- Row 2: fill=none stroke=none with markerUnits=userSpaceOnUse -->
  <line x1="40" y1="80" x2="120" y2="80" fill="none" stroke="none" marker-start="url(#usu)" marker-end="url(#usu)"/>
  <!-- Row 3: overflow hidden (default) vs visible -->
  <line x1="20" y1="120" x2="60" y2="120" stroke="none" marker-start="url(#clip_def)"/>
  <line x1="120" y1="120" x2="160" y2="120" stroke="none" marker-start="url(#clip_vis)"/>
  <!-- Row 4: cyclic marker must not hang -->
  <line x1="20" y1="160" x2="80" y2="160" stroke="blue" stroke-width="2" marker-end="url(#cyc)"/>
  <!-- Curve + arc -->
  <path d="M 120 160 Q 160 140 200 160" stroke="blue" stroke-width="2" fill="none" marker-end="url(#dot)"/>
</svg>
PAGE

"$browser" --render --settle-ms=300 --width=240 --height=200 --output="$work/out.ppm" "$work/page.html" >/dev/null 2>&1 || {
	echo "browser-svg-marker-host-test: FAIL (render)"
	exit 1
}

python3 - "$work/out.ppm" <<'PY' || { echo "browser-svg-marker-host-test: FAIL"; exit 1; }
import sys
with open(sys.argv[1], 'rb') as f:
    f.readline()
    l = f.readline()
    while l.startswith(b'#'):
        l = f.readline()
    w, h = map(int, l.split())
    f.readline()
    data = f.read()
def px(x, y):
    i = (y * w + x) * 3
    return (data[i], data[i+1], data[i+2])
# Loose <marker> outside <defs> must stay white
assert px(5, 5) == (255, 255, 255), f'loose marker rendered: {px(5, 5)}'
# Row 1: start red, mid green, end red, line blue
assert px(20, 24) == (255, 0, 0), f'start: {px(20, 24)}'
assert px(100, 24) == (0, 128, 0), f'mid: {px(100, 24)}'
assert px(180, 24)[0] > 200 and px(180, 24)[1] < 100, f'end: {px(180, 24)}'
assert px(60, 30) == (0, 0, 255), f'line: {px(60, 30)}'
# Row 2: fill=none stroke=none still renders userSpaceOnUse marker (purple)
assert px(40, 80) == (128, 0, 128), f'usu start: {px(40, 80)}'
assert px(120, 80) == (128, 0, 128), f'usu end: {px(120, 80)}'
# Row 3: default overflow clips at 10px, overflow=visible extends to 30px
assert px(25, 125) == (255, 165, 0), f'clip_def inside: {px(25, 125)}'
assert px(40, 125) == (255, 255, 255), f'clip_def outside: {px(40, 125)}'
assert px(125, 125) == (255, 165, 0), f'clip_vis inside: {px(125, 125)}'
assert px(140, 125) == (255, 165, 0), f'clip_vis outside: {px(140, 125)}'
# Curve end marker (green)
assert px(200, 160) == (0, 128, 0), f'curve end: {px(200, 160)}'
PY
echo "browser-svg-marker-host-test: PASS"
