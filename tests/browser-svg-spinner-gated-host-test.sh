#!/bin/sh
# Verifies that an animating inline SVG spinner keeps layout gated (layout.count=1)
# alongside <use> sprites, static gradient consumers, and plain SVGs, and that
# animated mask/gradient definitions inside a visible SVG still update external
# consumers.
# Last line: browser-svg-spinner-gated-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-spinner-gated-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-spinner-gated-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-svg-spinner-gated.XXXXXX") || exit 1
failures=0

/usr/bin/python3 -I - "$work" <<'PY' || { echo "$name: FAIL (pages)"; exit 1; }
import sys
work = sys.argv[1]
head = '<!doctype html><style>@keyframes r{to{transform:rotate(360deg)}}.s{animation:r 1s linear infinite}svg{width:48px;height:48px}</style>'
spin = '<svg viewBox="0 0 24 24"><g class=s><path d="M2 2h20v10h-20z"/></g></svg>'

open(work + '/use-spin.html', 'w').write(
    head +
    '<svg style="display:none"><symbol id=i viewBox="0 0 24 24"><path d="M2 2L20 4 12 20zM5 5h9v9h-9z"/></symbol></svg>' +
    spin +
    '<svg viewBox="0 0 24 24"><use href="#i"/></svg>' * 100
)
open(work + '/grad-spin.html', 'w').write(
    head +
    '<svg width=0 height=0 style="position:absolute"><defs><linearGradient id=g><stop offset=0 stop-color=red /><stop offset=1 stop-color=blue /></linearGradient></defs></svg>' +
    spin +
    '<svg viewBox="0 0 24 24"><circle cx=12 cy=12 r=10 fill="url(#g)"/></svg>' * 100
)
open(work + '/plain-spin.html', 'w').write(
    head +
    spin +
    '<svg viewBox="0 0 24 24"><path d="M2 2L20 4 12 20z"/></svg>' * 100
)
open(work + '/vis-defs.html', 'w').write('''<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: #fff; }
@keyframes fade { from { opacity: 0.2; } to { opacity: 1; } }
@keyframes stopc { from { stop-color: rgb(255, 0, 0); } to { stop-color: rgb(0, 0, 255); } }
#mr { animation: fade 0.5s linear forwards; }
#gs { animation: stopc 0.5s linear forwards; }
</style>
<svg width="100" height="40" style="display:block">
  <defs>
    <mask id="m"><rect id="mr" width="100" height="40" fill="white"/></mask>
    <linearGradient id="g"><stop id="gs" offset="0%"/><stop offset="100%" stop-color="rgb(0,0,255)"/></linearGradient>
  </defs>
  <rect width="100" height="40" fill="green"/>
</svg>
<div style="width:100px;height:40px;background:red;mask:url(#m)"></div>
<svg width="100" height="40" style="display:block"><rect width="100" height="40" fill="url(#g)"/></svg>
''')
PY

# 1. Spinner pages must stay gated: layout.count == 1 and layout.gated.count >= 20.
for p in use-spin grad-spin plain-spin; do
	stats=$(timeout 30 "$browser" --run --stats --settle-ms=2000 "$work/$p.html" 2>&1)
	lcount=$(printf '%s\n' "$stats" | sed -n 's/.*layout\.count=\([0-9]*\).*/\1/p' | tail -n 1)
	gcount=$(printf '%s\n' "$stats" | sed -n 's/.*layout\.gated\.count=\([0-9]*\).*/\1/p' | tail -n 1)
	if [ -n "$lcount" ] && [ -n "$gcount" ] && [ "$lcount" -eq 1 ] && [ "$gcount" -ge 20 ]; then
		echo "PASS $p layout.count=$lcount layout.gated.count=$gcount"
	else
		echo "FAIL $p layout.count=$lcount layout.gated.count=$gcount"
		failures=$((failures + 1))
	fi
done

# 2. Animated mask + gradient inside a visible SVG still update external consumers.
timeout 30 "$browser" --render --settle-ms=0 --width=100 --height=120 --output="$work/v0.ppm" "$work/vis-defs.html" > "$work/v0.log" 2>&1 || failures=$((failures + 1))
timeout 30 "$browser" --render --settle-ms=700 --width=100 --height=120 --output="$work/v700.ppm" "$work/vis-defs.html" > "$work/v700.log" 2>&1 || failures=$((failures + 1))
/usr/bin/python3 -I - "$work/v0.ppm" "$work/v700.ppm" <<'PY' || failures=$((failures + 1))
import sys
def load(path):
    d = open(path, 'rb').read()[-100 * 120 * 3:]
    return lambda x, y: (d[(y * 100 + x) * 3], d[(y * 100 + x) * 3 + 1], d[(y * 100 + x) * 3 + 2])
p0, p1 = load(sys.argv[1]), load(sys.argv[2])
bad = 0
m0, m1 = p0(50, 60), p1(50, 60)
if m0[1] > 150 and m1[0] > 240 and m1[1] < 10 and m1[2] < 10:
    print(f'PASS visible-svg mask animated t0={m0} t700={m1}')
else:
    print(f'FAIL visible-svg mask animated t0={m0} t700={m1}')
    bad += 1
g0, g1 = p0(5, 100), p1(5, 100)
if g0[0] > 200 and g1[2] > 240 and g1[0] < 10:
    print(f'PASS visible-svg gradient animated t0={g0} t700={g1}')
else:
    print(f'FAIL visible-svg gradient animated t0={g0} t700={g1}')
    bad += 1
sys.exit(1 if bad else 0)
PY

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
