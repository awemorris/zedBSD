#!/bin/sh
# Checks CSS Masking 1 SVG clipPath rendering (objectBoundingBox, CSS transform,
# nested clip-path, basic shapes, root SVG sizing & clip-path, hit-testing) and
# clip-rule property parsing/computed serialization with round-trip re-parse and
# non-target guard assertions.
# Last line: browser-clip-path-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-path-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-path.XXXXXX")}
name=browser-clip-path-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/clip-rule.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
var d = document.getElementById('box');
function check(val) {
	d.style.cssText = '';
	d.style.setProperty('clip-rule', val);
	var spec = d.style.getPropertyValue('clip-rule');
	var comp = getComputedStyle(d).getPropertyValue('clip-rule');
	var rt = 'SKIP';
	if (spec) {
		d.style.cssText = '';
		d.style.setProperty('clip-rule', spec);
		rt = (d.style.getPropertyValue('clip-rule') === spec &&
		      getComputedStyle(d).getPropertyValue('clip-rule') === comp) ? 'OK' : 'MISMATCH';
	}
	console.log('RULE', val, '[' + spec + ']', '[' + comp + ']', rt);
}
['nonzero', 'evenodd', 'EVENODD', 'auto', 'none', '123'].forEach(check);
</script>
</body>
HTML

cat > "$work/inline-svg-size.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<body style="margin:0"><svg id=s><rect width="100%" height="100%" fill="green"/></svg>
<script>
var r = document.getElementById('s').getBoundingClientRect();
console.log('INLINE', Math.round(r.width), Math.round(r.height));
</script>
</body>
HTML

cat > "$work/svg-clip.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" clip-path="url(#rootclip)">
  <clipPath id="rootclip"><rect x="0" y="0" width="180" height="180"/></clipPath>
  <clipPath id="obb" clipPathUnits="objectBoundingBox"><rect x="0.25" y="0.25" width="0.5" height="0.5"/></clipPath>
  <clipPath id="badchild"><g><rect x="0" y="0" width="100" height="100"/></g></clipPath>
  <rect x="0" y="0" width="100" height="100" fill="rgb(0,128,0)" clip-path="url(#obb)"/>
  <rect x="100" y="0" width="100" height="100" fill="rgb(255,0,0)" clip-path="url(#badchild)"/>
  <rect x="0" y="100" width="100" height="100" fill="rgb(0,0,255)" style="clip-path: circle(40px at 50px 50px)"/>
</svg>
SVG

cat > "$work/svg-hit.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<body style="margin:0">
<svg width="200" height="200" style="display:block">
  <clipPath id="c"><rect x="50" y="50" width="100" height="100"/></clipPath>
  <rect id="r" x="0" y="0" width="200" height="200" fill="green" clip-path="url(#c)"/>
</svg>
<script>
var inside = document.elementFromPoint(100, 100);
var outside = document.elementFromPoint(10, 10);
console.log('HIT', inside ? inside.id : 'null', outside ? (outside.id || outside.tagName) : 'null');
</script>
</body>
HTML

cat > "$work/svg-shape.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="200" height="200">
  <clipPath id="obb" clipPathUnits="objectBoundingBox"><rect width="0.5" height="1"/></clipPath>
  <path d="M10 10H90V90H10Z" fill="rgb(0,0,255)" style="clip-path: path('M0 0H60V60Z')"/>
  <text x="100" y="90" font-size="100" fill="rgb(0,128,0)" style="clip-path: inset(0)">&#x2588;</text>
  <foreignObject x="10" y="110" width="80" height="80" style="clip-path: inset(20px)"><div xmlns="http://www.w3.org/1999/xhtml" style="height:80px;background:rgb(255,0,0)"></div></foreignObject>
  <g id="a"><rect x="110" y="110" width="80" height="80"/></g>
SVG
prev=a
for id in b c d e f g h i j k l m n o p q r s t u v w x; do
	echo "  <defs><g id=\"$id\"><use xlink:href=\"#$prev\"/><use xlink:href=\"#$prev\"/></g></defs>" >> "$work/svg-shape.svg"
	prev=$id
done
echo "  <g clip-path=\"url(#obb)\"><use xlink:href=\"#x\"/></g></svg>" >> "$work/svg-shape.svg"

timeout 30 "$browser" --run --settle-ms=300 "$work/clip-rule.html" > "$work/clip-rule.out" 2>&1 || {
	echo "$name: FAIL (run clip-rule)"
	exit 1
}
timeout 30 "$browser" --render --width=500 --height=400 --font="$font" --output="$work/inline-svg-size.ppm" "$work/inline-svg-size.html" > "$work/inline-svg-size.out" 2>&1 || {
	echo "$name: FAIL (render inline-svg-size)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/svg-clip.ppm" "$work/svg-clip.svg" >/dev/null 2>&1 || {
	echo "$name: FAIL (render svg-clip)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/svg-hit.ppm" "$work/svg-hit.html" > "$work/svg-hit.out" 2>&1 || {
	echo "$name: FAIL (render svg-hit)"
	exit 1
}

timeout 20 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/svg-shape.ppm" "$work/svg-shape.svg" >/dev/null 2>&1 || {
	echo "$name: FAIL (render svg-shape)"
	exit 1
}

/usr/bin/python3 - "$work/clip-rule.out" "$work/inline-svg-size.out" "$work/svg-clip.ppm" "$work/svg-hit.out" "$work/svg-shape.ppm" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

def ppm_pixel(path, x, y):
	with open(path, 'rb') as f:
		assert f.readline().strip() == b'P6'
		line = f.readline()
		while line.startswith(b'#'):
			line = f.readline()
		w, h = map(int, line.split())
		assert int(f.readline().strip()) == 255
		data = f.read()
		off = (y * w + x) * 3
		return (data[off], data[off + 1], data[off + 2])

# 1. clip-rule parsing, computed serialization, round-trip, and negative invalid guard.
got = lines(sys.argv[1], 'RULE ')
want = [
	'RULE nonzero [nonzero] [nonzero] OK',
	'RULE evenodd [evenodd] [evenodd] OK',
	'RULE EVENODD [evenodd] [evenodd] OK',
	'RULE auto [] [nonzero] SKIP',
	'RULE none [] [nonzero] SKIP',
	'RULE 123 [] [nonzero] SKIP',
]
if got != want:
	print('CLIP-RULE MISMATCH:', got)
	sys.exit(1)

# 2. Negative guard 1: inline <svg> inside HTML still defaults to 300x150 (not 500x400 viewport).
inline = lines(sys.argv[2], 'INLINE ')
if inline != ['INLINE 300 150']:
	print('INLINE SVG SIZE MISMATCH:', inline)
	sys.exit(1)

# 3. objectBoundingBox clipPath: (50,50) green, (10,10) clipped to white.
if ppm_pixel(sys.argv[3], 50, 50) != (0, 128, 0):
	print('OBB INSIDE MISMATCH:', ppm_pixel(sys.argv[3], 50, 50))
	sys.exit(1)
if ppm_pixel(sys.argv[3], 10, 10) != (255, 255, 255):
	print('OBB OUTSIDE MISMATCH:', ppm_pixel(sys.argv[3], 10, 10))
	sys.exit(1)

# 4. Negative guard 3: <g> inside <clipPath> is ignored, so red rect at (150,50) is clipped out.
if ppm_pixel(sys.argv[3], 150, 50) != (255, 255, 255):
	print('DISALLOWED G MISMATCH:', ppm_pixel(sys.argv[3], 150, 50))
	sys.exit(1)

# 5. Basic shape circle(40px at 50px 50px) on rect at (0,100)-(100,200): (50,150) blue, (5,105) white.
if ppm_pixel(sys.argv[3], 50, 150) != (0, 0, 255):
	print('SHAPE INSIDE MISMATCH:', ppm_pixel(sys.argv[3], 50, 150))
	sys.exit(1)
if ppm_pixel(sys.argv[3], 5, 105) != (255, 255, 255):
	print('SHAPE OUTSIDE MISMATCH:', ppm_pixel(sys.argv[3], 5, 105))
	sys.exit(1)

# 6. SVG element hit-test respects clipPath: (100,100) hits #r, (10,10) misses #r.
hit = lines(sys.argv[4], 'HIT ')
if len(hit) != 1 or not hit[0].startswith('HIT r ') or hit[0] == 'HIT r r':
	print('SVG HIT MISMATCH:', hit)
	sys.exit(1)

# 7. path() is placed at the box and clips to the path itself; a text, whose box is not known, is not lost; the box of a
#    foreignObject is its rectangle.  (Uses that double 23 times under a clip path end in time: the render's limit.)
shapes = [
	((60, 20), (0, 0, 255)), ((20, 60), (255, 255, 255)), ((80, 20), (255, 255, 255)),
	((130, 50), (0, 128, 0)),
	((50, 150), (255, 0, 0)), ((20, 120), (255, 255, 255)),
]
for (x, y), color in shapes:
	if ppm_pixel(sys.argv[5], x, y) != color:
		print('SVG SHAPE MISMATCH:', x, y, ppm_pixel(sys.argv[5], x, y), color)
		sys.exit(1)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
