#!/bin/sh
# Verifies CSS animations and transitions inside non-drawing SVG definition
# containers (mask, clipPath, linearGradient, pattern), including rendered
# pixel progression and frame-loop shutdown after animation end or removal.
# Last line: browser-svg-defs-animation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-defs-animation-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-defs-animation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-svg-defs-anim.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/render.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: #fff; }
@keyframes fade { from { opacity: 0.2; } to { opacity: 1; } }
@keyframes slide { from { transform: translateX(0px); } to { transform: translateX(50px); } }
@keyframes stopc { from { stop-color: rgb(255, 0, 0); } to { stop-color: rgb(0, 0, 255); } }
#mr { animation: fade 0.5s linear forwards; }
#cr { animation: slide 0.5s linear forwards; }
#gs { animation: stopc 0.5s linear forwards; }
#pr { animation: fade 0.5s linear forwards; }
</style>
<svg width="0" height="0" style="display:block"><mask id="m"><rect id="mr" width="100" height="50" fill="white"/></mask></svg>
<svg width="0" height="0" style="display:block"><clipPath id="c"><rect id="cr" width="50" height="50"/></clipPath></svg>
<svg width="0" height="0" style="display:block"><defs><linearGradient id="g"><stop id="gs" offset="0%"/><stop offset="100%" stop-color="rgb(0,0,255)"/></linearGradient></defs></svg>
<svg width="0" height="0" style="display:block"><defs><pattern id="p" width="20" height="20" patternUnits="userSpaceOnUse"><rect id="pr" width="20" height="20" fill="green"/></pattern></defs></svg>
<div style="width:100px;height:50px;background:red;mask:url(#m)"></div>
<div style="width:100px;height:50px;background:blue;clip-path:url(#c)"></div>
<svg width="100" height="50" style="display:block"><rect width="100" height="50" fill="url(#g)"/></svg>
<svg width="100" height="50" style="display:block"><rect width="100" height="50" fill="url(#p)"/></svg>
HTML

cat <<'HTML' > "$work/trans.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: #fff; }
#mr { opacity: 0.2; transition: opacity 0.4s linear; }
</style>
<svg width="0" height="0" style="display:block"><mask id="m"><rect id="mr" width="100" height="100" fill="white"/></mask></svg>
<div style="width:100px;height:100px;background:red;mask:url(#m)"></div>
<script>
setTimeout(function() {
  document.getElementById('mr').style.opacity = '1';
}, 50);
setTimeout(function() {
  console.log('MID=' + getComputedStyle(document.getElementById('mr')).opacity);
}, 250);
setTimeout(function() {
  console.log('END=' + getComputedStyle(document.getElementById('mr')).opacity);
}, 600);
</script>
HTML

cat <<'HTML' > "$work/stop-end.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
@keyframes fade { from { opacity: 0.2; } to { opacity: 1; } }
#mr { animation: fade 0.2s linear forwards; }
</style>
<svg width="0" height="0"><mask id="m"><rect id="mr" width="50" height="50" fill="white"/></mask></svg>
<div style="width:50px;height:50px;background:red;mask:url(#m)"></div>
HTML

cat <<'HTML' > "$work/stop-rm.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
@keyframes fade { from { opacity: 0.2; } to { opacity: 1; } }
#mr { animation: fade 0.5s linear infinite; }
</style>
<svg width="0" height="0" id="s"><mask id="m"><rect id="mr" width="50" height="50" fill="white"/></mask></svg>
<div style="width:50px;height:50px;background:red;mask:url(#m)"></div>
<script>
setTimeout(function() { document.getElementById('s').remove(); }, 150);
</script>
HTML

# 1. Rendered pixel progression for mask, clipPath, linearGradient, pattern.
timeout 30 "$browser" --render --settle-ms=0 --width=100 --height=200 --output="$work/t0.ppm" "$work/render.html" > "$work/r0.log" 2>&1 || failures=$((failures + 1))
timeout 30 "$browser" --render --settle-ms=700 --width=100 --height=200 --output="$work/t700.ppm" "$work/render.html" > "$work/r700.log" 2>&1 || failures=$((failures + 1))

/usr/bin/python3 -I - "$work/t0.ppm" "$work/t700.ppm" <<'PY' || failures=$((failures + 1))
import sys

def load(path):
    data = open(path, 'rb').read()[-100 * 200 * 3:]
    return lambda x, y: (data[(y * 100 + x) * 3], data[(y * 100 + x) * 3 + 1], data[(y * 100 + x) * 3 + 2])

p0 = load(sys.argv[1])
p1 = load(sys.argv[2])
bad = 0

def check(label, cond, detail):
    global bad
    if cond:
        print('PASS', label, detail)
    else:
        print('FAIL', label, detail)
        bad += 1

m0, m1 = p0(50, 25), p1(50, 25)
check('mask opacity animated', m0[1] > 150 and m1[0] > 240 and m1[1] < 10 and m1[2] < 10, f't0={m0} t700={m1}')

cl0, cr0 = p0(25, 75), p0(75, 75)
cl1, cr1 = p1(25, 75), p1(75, 75)
check('clipPath transform animated', cl0[2] > 240 and cr0[0] > 240 and cl1[0] > 240 and cr1[2] > 240 and cr1[0] < 10,
      f't0=({cl0},{cr0}) t700=({cl1},{cr1})')

g0, g1 = p0(5, 125), p1(5, 125)
check('gradient stop-color animated', g0[0] > 200 and g1[2] > 240 and g1[0] < 10, f't0={g0} t700={g1}')

pt0, pt1 = p0(50, 175), p1(50, 175)
check('pattern child opacity animated', pt0[0] > 150 and pt1[0] < 10 and pt1[1] > 100 and pt1[2] < 10, f't0={pt0} t700={pt1}')

sys.exit(1 if bad else 0)
PY

# 2. CSS transition inside a mask-only SVG.
timeout 30 "$browser" --run --settle-ms=800 "$work/trans.html" > "$work/trans.log" 2>&1 || failures=$((failures + 1))
/usr/bin/python3 -I - "$work/trans.log" <<'PY' || failures=$((failures + 1))
import re, sys
text = open(sys.argv[1]).read()
m_mid = re.search(r'MID=([0-9.]+)', text)
m_end = re.search(r'END=([0-9.]+)', text)
mid = float(m_mid.group(1)) if m_mid else -1.0
end = float(m_end.group(1)) if m_end else -1.0
if 0.35 < mid < 0.85 and abs(end - 1.0) < 0.01:
    print(f'PASS mask transition mid={mid} end={end}')
    sys.exit(0)
print(f'FAIL mask transition mid={mid} end={end}')
sys.exit(1)
PY

# 3. Frame generation stops after animation ends or element is removed.
c_end_1=$(timeout 30 "$browser" --run --settle-ms=600 --stats "$work/stop-end.html" 2>&1 | sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' | tail -n 1)
c_end_2=$(timeout 30 "$browser" --run --settle-ms=1400 --stats "$work/stop-end.html" 2>&1 | sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' | tail -n 1)
if [ -n "$c_end_1" ] && [ -n "$c_end_2" ] && [ "$c_end_2" -le $((c_end_1 + 1)) ]; then
	echo "PASS frames stop after end ($c_end_1 -> $c_end_2)"
else
	echo "FAIL frames stop after end ($c_end_1 -> $c_end_2)"
	failures=$((failures + 1))
fi

c_rm_1=$(timeout 30 "$browser" --run --settle-ms=600 --stats "$work/stop-rm.html" 2>&1 | sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' | tail -n 1)
c_rm_2=$(timeout 30 "$browser" --run --settle-ms=1400 --stats "$work/stop-rm.html" 2>&1 | sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' | tail -n 1)
if [ -n "$c_rm_1" ] && [ -n "$c_rm_2" ] && [ "$c_rm_2" -le $((c_rm_1 + 1)) ]; then
	echo "PASS frames stop after removal ($c_rm_1 -> $c_rm_2)"
else
	echo "FAIL frames stop after removal ($c_rm_1 -> $c_rm_2)"
	failures=$((failures + 1))
fi

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
