#!/bin/sh
# Checks text-orientation: upright in a vertical line: every character stands, the narrow letters of Latin text too,
# and advances by an em (measured and drawn alike), with its letter-spacing; mixed and sideways stay as they were.
# Last line: browser-text-orientation-upright-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-orientation-upright-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-text-orientation-upright-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-text-orientation-upright.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>upright</title>
<style>
body{margin:0}
div{writing-mode:vertical-rl;font:40px/50px sans-serif;height:600px}
.u{text-orientation:upright}
</style>
<div><span id="mixed">iiiABC</span></div>
<div class="u"><span id="upright">iiiABC</span></div>
<div class="u"><span id="cjk">あいう</span></div>
<div class="u" style="letter-spacing:10px"><span id="spaced">iiiABC</span></div>
<div class="u"><span id="space">i i</span></div>
<div style="text-orientation:sideways"><span id="sideways">iiiABC</span></div>
<div class="u" style="writing-mode:sideways-rl"><span id="sideways-rl">iiiABC</span></div>
<div class="u" style="writing-mode:horizontal-tb;height:auto"><span id="horizontal">iiiABC</span></div>
<script>
const length = id => document.getElementById(id).getClientRects()[0].height;
const mixed = length('mixed');
console.log('UP upright ' + Math.round(length('upright')));
console.log('UP cjk ' + Math.round(length('cjk')));
console.log('UP spaced ' + Math.round(length('spaced')));
console.log('UP space ' + Math.round(length('space')));
console.log('UP mixed-narrow ' + (mixed < 200));
console.log('UP sideways-as-mixed ' + (length('sideways') === mixed));
console.log('UP sideways-rl-as-mixed ' + (length('sideways-rl') === mixed));
console.log('UP horizontal-narrow ' + (document.getElementById('horizontal').getClientRects()[0].width < 200));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'UP .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
UP upright 240
UP cjk 120
UP spaced 300
UP space 120
UP mixed-narrow true
UP sideways-as-mixed true
UP sideways-rl-as-mixed true
UP horizontal-narrow true
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# The drawn letter stands: the ink of an upright capital I is taller than wide, of a turned one wider than tall,
# and two upright letters do not overlap.
for orientation in upright mixed; do
	cat > "$work/$orientation.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}
div{writing-mode:vertical-rl;text-orientation:$orientation;font:100px/120px sans-serif;color:#000;height:300px;width:120px}</style>
<div>II</div>
PAGE
	timeout 60 "$browser" --render --output="$work/$orientation.ppm" --width=160 --height=300 "$work/$orientation.html" \
	    > "$work/render-$orientation" 2>&1 || { cat "$work/render-$orientation"; failed=1; }
done
/usr/bin/python3 -I - "$work/upright.ppm" "$work/mixed.ppm" <<'PY' || failed=1
import sys
def ink(path):
    data = open(path, "rb").read()
    fields = []
    at = 0
    while len(fields) < 4:
        while data[at] in b" \t\r\n":
            at += 1
        start = at
        while data[at] not in b" \t\r\n":
            at += 1
        fields.append(data[start:at])
    at += 1
    width = int(fields[1])
    height = int(fields[2])
    return width, height, [[data[at + (y * width + x) * 3] < 128 for x in range(width)] for y in range(height)]
def runs(flags):
    found = []
    for index, flag in enumerate(flags):
        if flag and (not found or found[-1][1] != index):
            found.append([index, index + 1])
        elif flag:
            found[-1][1] = index + 1
    return found
failed = 0
for path, standing in ((sys.argv[1], True), (sys.argv[2], False)):
    width, height, dark = ink(path)
    rows = runs([any(row) for row in dark])
    columns = runs([any(dark[y][x] for y in range(height)) for x in range(width)])
    name = "upright" if standing else "mixed"
    if not rows or not columns:
        print("%s: no ink" % name)
        failed = 1
        continue
    wide = columns[-1][1] - columns[0][0]
    tall = rows[0][1] - rows[0][0]
    good = (len(rows) == 2 and tall > wide) if standing else wide > tall
    print("%s ink rows=%d first-tall=%d wide=%d %s" % (name, len(rows), tall, wide, "ok" if good else "FAIL"))
    if not good:
        failed = 1
sys.exit(failed)
PY

if [ $failed -eq 0 ]; then
	echo "browser-text-orientation-upright-host-test: PASS"
	exit 0
fi
echo "browser-text-orientation-upright-host-test: FAIL"
exit 1
