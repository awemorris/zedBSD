#!/bin/sh
# Checks CSS marker-start/marker-mid/marker-end/marker properties, inheritance,
# and dynamic DOM and style mutations repainting markers.
# Last line: browser-svg-marker-style-repaint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-marker-style-repaint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-marker-style-repaint-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-marker-style-repaint.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-marker-style-repaint</title>
<style id="st">
body { margin: 0; background: white; }
svg { display: block; }
.shorthand { marker: url(#red); }
.inherited { marker-end: url(#red); }
.dyn { marker-end: url(#red); }
.dyn.switched { marker-end: url(#green); }
</style>
<svg width="160" height="140">
  <defs>
    <marker id="red" markerUnits="userSpaceOnUse" markerWidth="16" markerHeight="16" refX="8" refY="8">
      <rect id="mrect" x="0" y="0" width="16" height="16" fill="red"/>
    </marker>
    <marker id="green" markerUnits="userSpaceOnUse" markerWidth="16" markerHeight="16" refX="8" refY="8">
      <rect x="0" y="0" width="16" height="16" fill="green"/>
    </marker>
    <marker id="blue" markerUnits="userSpaceOnUse" markerWidth="16" markerHeight="16" refX="8" refY="8">
      <rect x="0" y="0" width="16" height="16" fill="blue"/>
    </marker>
  </defs>
  <!-- 1. CSS marker shorthand -->
  <polyline class="shorthand" points="20,20 70,20 120,20" fill="none" stroke="black" stroke-width="2"/>
  <!-- 2. Inherited marker-end from <g> -->
  <g class="inherited">
    <line x1="20" y1="60" x2="120" y2="60" stroke="black" stroke-width="2"/>
  </g>
  <!-- 3. Dynamic class switch + marker child DOM mutation -->
  <line id="l3" class="dyn" x1="20" y1="100" x2="120" y2="100" stroke="black" stroke-width="2"/>
  <line id="l4" x1="20" y1="125" x2="70" y2="125" stroke="black" stroke-width="2" marker-end="url(#red)"/>
</svg>
<script>
setTimeout(() => {
	document.getElementById('l3').classList.add('switched');
	document.getElementById('l4').setAttribute('marker-end', 'url(#blue)');
}, 60);
</script>
PAGE

"$browser" --render --settle-ms=300 --width=160 --height=140 --output="$work/out.ppm" "$work/page.html" >/dev/null 2>&1 || {
	echo "browser-svg-marker-style-repaint-host-test: FAIL (render)"
	exit 1
}

python3 - "$work/out.ppm" <<'PY' || { echo "browser-svg-marker-style-repaint-host-test: FAIL"; exit 1; }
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
# 1. CSS marker shorthand sets start, mid, end to red
assert px(20, 20) == (255, 0, 0), f'shorthand start: {px(20, 20)}'
assert px(70, 20) == (255, 0, 0), f'shorthand mid: {px(70, 20)}'
assert px(120, 20) == (255, 0, 0), f'shorthand end: {px(120, 20)}'
# 2. Inherited marker-end on <g> paints red at (120, 60)
assert px(120, 60) == (255, 0, 0), f'inherited end: {px(120, 60)}'
# 3. Dynamic class switch repainted l3 end to green
assert px(120, 100) == (0, 128, 0), f'class switch end: {px(120, 100)}'
# 4. Dynamic setAttribute repainted l4 end to blue
assert px(70, 125) == (0, 0, 255), f'attr change end: {px(70, 125)}'
PY
echo "browser-svg-marker-style-repaint-host-test: PASS"
