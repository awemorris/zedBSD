#!/bin/sh
# Checks clip-path, mask, transform-box, and hit-testing on nested <svg> and
# <use>-referenced <symbol>/<svg> viewports:
# 1. Own clip-path (userSpaceOnUse, objectBoundingBox, CSS basic shapes) and
#    mask (userSpaceOnUse with %, objectBoundingBox) on <symbol> and nested <svg>.
# 2. Viewport overflow does not clip when an own clip-path or mask is present.
# 3. Ancestor <g> clip-path/mask over nested <svg> and <use href="#symbol">.
# 4. transform-box: fill-box (with x/y, viewBox, rotate, % transform-origin, <g>).
# 5. Hit-testing (elementFromPoint) matches rendered positions for clipped
#    <symbol>, clipped nested <svg>, and transformed nested <svg>.
#
# Last line: browser-svg-viewport-effects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-viewport-effects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-viewport-effects.XXXXXX")}
name=browser-svg-viewport-effects-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/grid.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}svg.c{position:absolute;width:100px;height:100px}</style><body>
<svg class="c" style="left:0px;top:0px" width="100" height="100">
  <defs>
    <clipPath id="co0" clipPathUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5"/></clipPath>
    <symbol id="s0" viewBox="0 0 20 20" overflow="hidden" clip-path="url(#co0)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#s0"/>
</svg>
<svg class="c" style="left:100px;top:0px" width="100" height="100">
  <defs>
    <clipPath id="co1" clipPathUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5"/></clipPath>
  </defs>
  <svg x="20" y="20" width="40" height="40" viewBox="0 0 20 20" overflow="hidden" clip-path="url(#co1)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></svg>
</svg>
<svg class="c" style="left:200px;top:0px" width="100" height="100">
  <defs>
    <mask id="mo2" maskContentUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5" fill="white"/></mask>
    <symbol id="s2" viewBox="0 0 20 20" mask="url(#mo2)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#s2"/>
</svg>
<svg class="c" style="left:300px;top:0px" width="100" height="100">
  <defs>
    <mask id="mp3" maskUnits="userSpaceOnUse" x="25%" y="25%" width="50%" height="50%"><rect x="-50" y="-50" width="300" height="300" fill="white"/></mask>
    <symbol id="s3" viewBox="0 0 20 20" mask="url(#mp3)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#s3"/>
</svg>
<svg class="c" style="left:400px;top:0px" width="100" height="100">
  <defs>
    <clipPath id="cu4"><rect x="5" y="5" width="25" height="25"/></clipPath>
    <mask id="mo4" maskContentUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5" fill="white"/></mask>
    <symbol id="s4" viewBox="0 0 20 20" clip-path="url(#cu4)" mask="url(#mo4)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#s4"/>
</svg>
<svg class="c" style="left:500px;top:0px" width="100" height="100">
  <defs>
    <symbol id="s5" viewBox="0 0 20 20" style="clip-path:inset(25%)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#s5"/>
</svg>
<svg class="c" style="left:0px;top:100px" width="100" height="100">
  <defs>
    <symbol id="s6" viewBox="0 0 20 20"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <g style="clip-path:inset(25%)"><use x="20" y="20" width="40" height="40" href="#s6"/></g>
</svg>
<svg class="c" style="left:100px;top:100px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" style="transform-box:fill-box;transform-origin:center;transform:scale(.5)"><rect width="40" height="20" fill="green"/></svg>
</svg>
<svg class="c" style="left:200px;top:100px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" viewBox="0 0 80 40" style="transform-box:fill-box;transform-origin:center;transform:scale(.5)"><rect width="80" height="20" fill="green"/></svg>
</svg>
<svg class="c" style="left:300px;top:100px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" style="transform-box:fill-box;transform-origin:center;transform:rotate(90deg)"><rect width="40" height="20" fill="green"/></svg>
</svg>
<svg class="c" style="left:400px;top:100px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" style="transform-box:fill-box;transform-origin:25% 75%;transform:scale(.5)"><rect width="40" height="20" fill="green"/></svg>
</svg>
<svg class="c" style="left:500px;top:100px" width="100" height="100">
  <defs>
    <clipPath id="co11" clipPathUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5"/></clipPath>
    <mask id="mo11" maskContentUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5" fill="white"/></mask>
  </defs>
  <svg x="20" y="20" width="40" height="40" viewBox="0 0 20 20" clip-path="url(#co11)"><svg x="2" y="2" width="16" height="16" viewBox="0 0 8 8" mask="url(#mo11)"><rect width="8" height="8" fill="green"/></svg></svg>
</svg>
</body>
HTML

cat > "$work/hit.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}svg.c{position:absolute;width:100px;height:100px}</style><body>
<svg class="c" id="h0" style="left:0px;top:0px" width="100" height="100">
  <defs>
    <clipPath id="hc0" clipPathUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5"/></clipPath>
    <symbol id="hs0" viewBox="0 0 20 20" clip-path="url(#hc0)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></symbol>
  </defs>
  <use x="20" y="20" width="40" height="40" href="#hs0"/>
</svg>
<svg class="c" id="h1" style="left:100px;top:0px" width="100" height="100">
  <defs>
    <clipPath id="hc1" clipPathUnits="objectBoundingBox"><rect x=".25" y=".25" width=".5" height=".5"/></clipPath>
  </defs>
  <svg x="20" y="20" width="40" height="40" viewBox="0 0 20 20" clip-path="url(#hc1)"><rect x="-10" y="-10" width="50" height="50" fill="green"/></svg>
</svg>
<svg class="c" id="h2" style="left:200px;top:0px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" style="transform-box:fill-box;transform-origin:center;transform:scale(.5)"><rect width="40" height="20" fill="green"/></svg>
</svg>
<svg class="c" id="h3" style="left:300px;top:0px" width="100" height="100">
  <svg x="20" y="20" width="40" height="40" viewBox="0 0 80 40" style="transform-box:fill-box;transform-origin:center;transform:scale(.5)"><rect width="80" height="20" fill="green"/></svg>
</svg>
<script>
addEventListener("load", function() {
  function hit(id, x, y) {
    var c = document.getElementById(id);
    var r = c.getBoundingClientRect();
    var e = document.elementFromPoint(r.left + x, r.top + y);
    return (e && e !== c && c.contains(e)) ? 1 : 0;
  }
  var checks = [
    ["sym-obb-in",     hit("h0", 50, 50), 1],
    ["sym-obb-out1",   hit("h0", 10, 10), 0],
    ["sym-obb-out2",   hit("h0", 85, 85), 0],
    ["svg-obb-in",     hit("h1", 50, 50), 1],
    ["svg-obb-out1",   hit("h1", 10, 10), 0],
    ["svg-obb-out2",   hit("h1", 85, 85), 0],
    ["tr-fill-in",     hit("h2", 30, 20), 1],
    ["tr-fill-out-old",hit("h2", 45, 30), 0],
    ["tr-vb-in",       hit("h3", 40, 22), 1],
    ["tr-vb-out-old",  hit("h3", 40, 35), 0]
  ];
  var bad = [];
  for (var i = 0; i < checks.length; i++) {
    if (checks[i][1] !== checks[i][2])
      bad.push(checks[i][0] + "=" + checks[i][1]);
  }
  console.log("HIT_RESULT:" + (bad.length ? "FAIL:" + bad.join(",") : "PASS"));
});
</script>
</body>
HTML

timeout 30 "$browser" --render --width=600 --height=200 --settle-ms=300 --output="$work/grid.ppm" "$work/grid.html" >/dev/null 2>&1 || { echo "$name: FAIL (render)"; exit 1; }
timeout 30 "$browser" --render --threads --width=600 --height=200 --settle-ms=300 --output="$work/grid-th.ppm" "$work/grid.html" >/dev/null 2>&1 || { echo "$name: FAIL (render threads)"; exit 1; }
cmp -s "$work/grid.ppm" "$work/grid-th.ppm" || { echo "$name: FAIL (threads mismatch)"; exit 1; }
timeout 30 "$browser" --run --width=400 --height=100 --settle-ms=300 "$work/hit.html" > "$work/hit.out" 2>&1 || { echo "$name: FAIL (run hit)"; exit 1; }
grep -q "HIT_RESULT:PASS" "$work/hit.out" || { cat "$work/hit.out"; echo "$name: FAIL (hit)"; exit 1; }

/usr/bin/python3 - "$work/grid.ppm" <<'PY' || { echo "$name: FAIL (pixels)"; exit 1; }
import sys

with open(sys.argv[1], "rb") as f:
    assert f.readline().strip() == b"P6"
    line = f.readline()
    while line.startswith(b"#"):
        line = f.readline()
    w, h = map(int, line.split())
    int(f.readline().strip())
    data = f.read()

expected = [
    ("sym-co-vb-hid",  0, 0,   (25, 25, 75, 75)),
    ("svg-co-vb-hid",  100, 0, (25, 25, 75, 75)),
    ("sym-mo-vb",      200, 0, (25, 25, 75, 75)),
    ("sym-mp-vb",      300, 0, (70, 70, 100, 100)),
    ("sym-cu-mo-vb",   400, 0, (30, 30, 75, 75)),
    ("sym-inset-vb",   500, 0, (25, 25, 75, 75)),
    ("g-inset-vb-sym", 0, 100, (25, 25, 60, 60)),
    ("tr-fill-box",    100, 100, (20, 15, 40, 25)),
    ("tr-vb-80x40",    200, 100, (30, 20, 50, 25)),
    ("tr-rotate90",    300, 100, (0, 10, 10, 50)),
    ("tr-origin-pct",  400, 100, (15, 17, 35, 28)),
    ("nested-both",    500, 100, (32, 32, 48, 48)),
]

fail = 0
for label, cx, cy, exp in expected:
    minx, miny, maxx, maxy = 100, 100, -1, -1
    for y in range(100):
        for x in range(100):
            off = ((cy + y) * w + (cx + x)) * 3
            r, g, b = data[off], data[off + 1], data[off + 2]
            if g > r + 20 and g > b + 20:
                if x < minx: minx = x
                if y < miny: miny = y
                if x > maxx: maxx = x
                if y > maxy: maxy = y
    got = None if maxx < 0 else (minx, miny, maxx + 1, maxy + 1)
    if got != exp:
        print(f"FAIL {label}: got={got} expected={exp}")
        fail += 1
if fail:
    sys.exit(1)
PY

echo "$name: PASS"
