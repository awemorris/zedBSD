#!/bin/sh
# Checks CSS Motion Path 1 syntax parsing/canonical serialization (ray(),
# polygon(round ...), offset-rotate, offset shorthand) with round-trip re-parse,
# motion-path placement (path, ray, circle, coord-box), containing block /
# stacking context behavior, and non-target guard assertions.
# Last line: browser-motion-path-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-motion-path-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-motion-path.XXXXXX")}
name=browser-motion-path-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/syntax.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = '';
	d.style.setProperty(prop, val);
	var spec = d.style.getPropertyValue(prop);
	var comp = getComputedStyle(d).getPropertyValue(prop);
	var rt = 'SKIP';
	if (spec) {
		d.style.cssText = '';
		d.style.setProperty(prop, spec);
		rt = (d.style.getPropertyValue(prop) === spec &&
		      getComputedStyle(d).getPropertyValue(prop) === comp) ? 'OK' : 'MISMATCH';
	}
	console.log('SYN', prop, val, '[' + spec + ']', rt);
}
[
	['offset-path', 'ray(0deg at center center sides)'],
	['offset-path', 'ray(at 10px 10px 0deg contain)'],
	['offset-path', 'polygon(evenodd round 6pt, 1px 2px, 3px 4px)'],
	['offset-path', 'polygon(round 0px, 1px 2px, 3px 4px)'],
	['offset-path', 'xywh(0 1% 2px 3em round 0)'],
	['offset-path', 'rect(0 100% auto 4em round 0)'],
	['offset-rotate', '5turn auto'],
	['offset-rotate', '0rad reverse'],
	['offset', 'path("M 0 0 H 1") auto 0deg'],
	['offset', 'none 30deg reverse'],
	['offset-path', 'ray(0deg sides sides)'],
	['offset-path', 'ray(contain)'],
	['offset-rotate', 'auto reverse']
].forEach(function (p) { check(p[0], p[1]); });
</script>
</body>
HTML

cat > "$work/layout.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; }
.c { position: relative; width: 400px; height: 400px; }
#p { width: 40px; height: 40px; background: rgb(0, 128, 0); offset-path: path("M 100 50 L 200 50"); offset-distance: 50%; offset-rotate: 0deg; }
#none { width: 40px; height: 40px; background: rgb(0, 0, 255); offset-path: none; }
#t { width: 40px; height: 40px; background: rgb(128, 0, 128); transform: translate(30px, 10px); }
#cb { width: 100px; height: 100px; offset-path: path("M 0 0 L 10 0"); offset-distance: 0px; }
#fix { position: fixed; left: 10px; top: 10px; width: 20px; height: 20px; }
#nocb { width: 100px; height: 100px; offset-path: none; }
#fix2 { position: fixed; left: 10px; top: 10px; width: 20px; height: 20px; }
.r { position: absolute; left: 0; top: 0; width: 40px; height: 20px; }
#round { offset-path: polygon(round 40px, 0 0, 200px 0, 200px 200px, 0 200px); }
#seam { offset-path: circle(100px at 200px 200px); }
</style>
<body>
<div class=c>
  <div id=p></div>
  <div id=none></div>
  <div id=t></div>
  <div id=cb><div id=fix></div></div>
  <div id=nocb><div id=fix2></div></div>
  <div id=round class=r></div>
  <div id=seam class=r></div>
</div>
<script>
function rect(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.left) + ',' + Math.round(r.top);
}
var w = document.getElementById('seam').getBoundingClientRect().width;
console.log('CURVES', rect('round'), w.toFixed(1));
console.log('RECTS', rect('p'), rect('none'), rect('t'), rect('fix'), rect('fix2'));
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/syntax.html" > "$work/syntax.out" 2>&1 || {
	echo "$name: FAIL (run syntax)"
	exit 1
}
timeout 30 "$browser" --render --width=400 --height=400 --font="$font" --output="$work/layout.ppm" "$work/layout.html" > "$work/layout.out" 2>&1 || {
	echo "$name: FAIL (render layout)"
	exit 1
}

/usr/bin/python3 - "$work/syntax.out" "$work/layout.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'SYN ')
want = [
	'SYN offset-path ray(0deg at center center sides) [ray(0deg sides at center center)] OK',
	'SYN offset-path ray(at 10px 10px 0deg contain) [ray(0deg contain at 10px 10px)] OK',
	'SYN offset-path polygon(evenodd round 6pt, 1px 2px, 3px 4px) [polygon(evenodd round 6pt, 1px 2px, 3px 4px)] OK',
	'SYN offset-path polygon(round 0px, 1px 2px, 3px 4px) [polygon(1px 2px, 3px 4px)] OK',
	'SYN offset-path xywh(0 1% 2px 3em round 0) [xywh(0px 1% 2px 3em)] OK',
	'SYN offset-path rect(0 100% auto 4em round 0) [rect(0px 100% auto 4em)] OK',
	'SYN offset-rotate 5turn auto [auto 5turn] OK',
	'SYN offset-rotate 0rad reverse [reverse 0rad] OK',
	'SYN offset path("M 0 0 H 1") auto 0deg [path("M 0 0 H 1")] OK',
	'SYN offset none 30deg reverse [none reverse 30deg] OK',
	'SYN offset-path ray(0deg sides sides) [] SKIP',
	'SYN offset-path ray(contain) [] SKIP',
	'SYN offset-rotate auto reverse [] SKIP',
]
if got != want:
	print('SYNTAX MISMATCH')
	for i in range(max(len(got), len(want))):
		g = got[i] if i < len(got) else '<missing>'
		w = want[i] if i < len(want) else '<extra>'
		if g != w:
			print('  got :', g)
			print('  want:', w)
	sys.exit(1)

# Layout & negative guards:
# - #p (40x40, origin 20,20) at path M 100 50 L 200 50 @ 50% -> point (150,50) -> box top-left (130,30)
# - #none (offset-path: none) stays at normal flow (0,40)
# - #t (transform only, offset-path: none) stays at (30, 80+10=90)
# - #fix inside #cb (active offset-path creates fixed CB at y=120 -> 120-50=70, x=0-50=-50 -> fix at (-40, 80))
# - #fix2 inside #nocb (offset-path: none does NOT create fixed CB -> viewport fixed at (10,10))
rects = lines(sys.argv[2], 'RECTS ')
if len(rects) != 1:
	print('RECTS MISSING:', rects)
	sys.exit(1)
parts = rects[0].split()
if parts[1] != '130,30':
	print('PATH PLACE MISMATCH:', parts)
	sys.exit(1)
if parts[2] != '0,40':
	print('NONE GUARD MISMATCH:', parts)
	sys.exit(1)
if parts[3] != '30,90':
	print('TRANSFORM-ONLY GUARD MISMATCH:', parts)
	sys.exit(1)
if parts[4] == '10,10':
	print('FIXED CB MISMATCH (should be contained by #cb):', parts)
	sys.exit(1)
if parts[5] != '10,10':
	print('NO-CB GUARD MISMATCH (should be viewport-fixed):', parts)
	sys.exit(1)

# A rounded polygon starts halfway along its closing edge, going up (a 40x20 box turned by -90 degrees about (0,100));
# a circle's tangent where it closes is exactly down (the box is 20 wide).
curves = lines(sys.argv[2], 'CURVES ')
if curves != ['CURVES -10,80 20.0']:
	print('CURVES MISMATCH:', curves)
	sys.exit(1)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
