#!/bin/sh
# Checks that a foreignObject cuts what it holds at its box unless its overflow
# is visible, by a style or by the attribute, and that getComputedStyle tells
# the overflow: hidden when nothing sets it.
# Last line: browser-foreign-overflow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-foreign-overflow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-foreign-overflow-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

# Four svgs below each other, each with a foreignObject 60 by 40 at (20, 20) that holds a box 150 by 60.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; } svg { display: block; width: 100px; height: 100px; overflow: visible; } div { width: 150px; height: 60px; background: #f00; }</style>
<svg><foreignObject x="20" y="20" width="60" height="40"><div></div></foreignObject></svg>
<svg><foreignObject x="20" y="20" width="60" height="40" style="overflow: visible"><div></div></foreignObject></svg>
<svg><foreignObject x="20" y="20" width="60" height="40" overflow="visible"><div></div></foreignObject></svg>
<svg style="overflow: hidden"><foreignObject x="20" y="20" width="60" height="40" style="overflow: visible"><div></div></foreignObject></svg>
<script>console.log('CHK', ...[...document.querySelectorAll('foreignObject')].map(f => getComputedStyle(f).overflow));</script>
HTML
echo 'CHK hidden visible visible visible' > "$work/want"
status=0
timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" > "$work/page.out" 2>&1 || status=1
grep -o 'CHK .*' "$work/page.out" > "$work/got"
diff "$work/want" "$work/got" || status=1
timeout 60 "$browser" --render --output="$work/page.ppm" --width=240 --height=420 "$work/page.html" > "$work/render.out" 2>&1 || status=1
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || status=1
import sys
magic, size, top, data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(size.split()[0])
RED, WHITE = (255, 0, 0), (255, 255, 255)
# In each svg: inside the foreignObject, below it, right of it in the svg, and right of the svg.
POINTS = ((50, 40), (50, 70), (90, 40), (150, 40))
WANT = ((RED, WHITE, WHITE, WHITE), (RED, RED, RED, RED), (RED, RED, RED, RED), (RED, RED, RED, WHITE))
failed = 0
for row, wanted in enumerate(WANT):
    for (x, y), want in zip(POINTS, wanted):
        at = ((row * 100 + y) * width + x) * 3
        got = tuple(data[at:at + 3])
        if got != want:
            print('svg', row, 'at', x, y, 'is', got, 'not', want)
            failed = 1
sys.exit(failed)
PY
[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
