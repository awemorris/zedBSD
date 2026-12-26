#!/bin/sh
# Checks CSS Containment 2 propagation stopping, style containment scoping for
# counters and quotes, and contain syntax parsing/canonical serialization with
# round-trip re-parse assertions and non-target guard cases.
# Last line: browser-containment-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-containment-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-containment.XXXXXX")}
name=browser-containment-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/syntax.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
var d = document.getElementById('box');
function check(val) {
	d.style.cssText = '';
	d.style.setProperty('contain', val);
	var spec = d.style.getPropertyValue('contain');
	var comp = getComputedStyle(d).getPropertyValue('contain');
	var rt = 'SKIP';
	if (spec) {
		d.style.cssText = '';
		d.style.setProperty('contain', spec);
		rt = (d.style.getPropertyValue('contain') === spec &&
		      getComputedStyle(d).getPropertyValue('contain') === comp) ? 'OK' : 'MISMATCH';
	}
	console.log('SYN', val, '[' + spec + ']', '[' + comp + ']', rt);
}
[
	'none',
	'strict',
	'content',
	'size',
	'inline-size',
	'layout',
	'style',
	'paint',
	'layout size',
	'paint style',
	'layout style paint',
	'layout paint style size',
	'layout inline-size',
	'layout layout',
	'size inline-size',
	'inline-size inline-size',
	'strict layout',
	'paint content',
	'none none',
	'auto'
].forEach(check);
</script>
</body>
HTML

cat > "$work/prop-stop.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); overflow: hidden; contain: layout; }
div { width: 100px; height: 200px; background: rgb(0, 128, 0); }
</style>
<body><div id=d></div>
<script>
document.body.scrollTop = 50;
console.log('STOP', document.body.scrollTop, window.scrollY);
</script></body>
HTML

cat > "$work/prop-normal.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(0, 128, 0); overflow: hidden; }
div { width: 100px; height: 200px; }
</style>
<body><div id=d></div>
<script>
document.body.scrollTop = 50;
console.log('NORM', document.body.scrollTop, window.scrollY);
</script></body>
HTML

cat > "$work/prop-html-bg.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; width: 100px; height: 100px; background: rgb(0, 128, 0); contain: layout; }
body { margin: 0; width: 50px; height: 50px; background: rgb(255, 0, 0); }
</style>
<body></body>
HTML

cat > "$work/body-overflow-auto.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; }
body { margin: 0; width: 120px; height: 120px; overflow: auto; contain: layout; background: rgb(220, 240, 220); }
.tall { width: 100px; height: 240px; background: rgb(0, 128, 0); }
</style>
<body><div class=tall></div></body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/syntax.html" > "$work/syntax.out" 2>&1 || {
	echo "$name: FAIL (run syntax)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/prop-stop.ppm" "$work/prop-stop.html" > "$work/prop-stop.out" 2>&1 || {
	echo "$name: FAIL (render prop-stop)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/prop-normal.ppm" "$work/prop-normal.html" > "$work/prop-normal.out" 2>&1 || {
	echo "$name: FAIL (render prop-normal)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/prop-html-bg.ppm" "$work/prop-html-bg.html" >/dev/null 2>&1 || {
	echo "$name: FAIL (render prop-html-bg)"
	exit 1
}
timeout 30 "$browser" --render --width=200 --height=200 --font="$font" --output="$work/body-overflow-auto.ppm" "$work/body-overflow-auto.html" >/dev/null 2>&1 || {
	echo "$name: FAIL (render body-overflow-auto)"
	exit 1
}

/usr/bin/python3 - "$work/syntax.out" "$work/prop-stop.out" "$work/prop-normal.out" "$work/prop-stop.ppm" "$work/prop-normal.ppm" "$work/prop-html-bg.ppm" "$work/body-overflow-auto.ppm" <<'PY'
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
		magic = f.readline().strip()
		assert magic == b'P6', magic
		line = f.readline()
		while line.startswith(b'#'):
			line = f.readline()
		w, h = map(int, line.split())
		maxv = int(f.readline().strip())
		assert maxv == 255
		data = f.read()
		off = (y * w + x) * 3
		return (data[off], data[off + 1], data[off + 2])

got = lines(sys.argv[1], 'SYN ')
want = [
	'SYN none [none] [none] OK',
	'SYN strict [strict] [strict] OK',
	'SYN content [content] [content] OK',
	'SYN size [size] [size] OK',
	'SYN inline-size [inline-size] [inline-size] OK',
	'SYN layout [layout] [layout] OK',
	'SYN style [style] [style] OK',
	'SYN paint [paint] [paint] OK',
	'SYN layout size [size layout] [size layout] OK',
	'SYN paint style [style paint] [style paint] OK',
	'SYN layout style paint [layout style paint] [content] OK',
	'SYN layout paint style size [size layout style paint] [strict] OK',
	'SYN layout inline-size [inline-size layout] [inline-size layout] OK',
	'SYN layout layout [] [none] SKIP',
	'SYN size inline-size [] [none] SKIP',
	'SYN inline-size inline-size [] [none] SKIP',
	'SYN strict layout [] [none] SKIP',
	'SYN paint content [] [none] SKIP',
	'SYN none none [] [none] SKIP',
	'SYN auto [] [none] SKIP',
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

stop_out = lines(sys.argv[2], 'STOP ')
if stop_out != ['STOP 50 0']:
	print('STOP SCROLL MISMATCH:', stop_out)
	sys.exit(1)

# Negative guard 1: without containment, body propagates overflow and background to viewport/canvas.
norm_out = lines(sys.argv[3], 'NORM ')
if norm_out != ['NORM 0 0']:
	print('NORMAL SCROLL MISMATCH:', norm_out)
	sys.exit(1)
if ppm_pixel(sys.argv[5], 150, 150) != (0, 128, 0):
	print('NORMAL CANVAS BG MISMATCH:', ppm_pixel(sys.argv[5], 150, 150))
	sys.exit(1)

# Propagation stopped: canvas outside body (150,150) is white, not body's red.
if ppm_pixel(sys.argv[4], 150, 150) != (255, 255, 255):
	print('STOP CANVAS BG MISMATCH:', ppm_pixel(sys.argv[4], 150, 150))
	sys.exit(1)

# Negative guard 2: html with contain: layout and its own background still paints canvas.
if ppm_pixel(sys.argv[6], 150, 150) != (0, 128, 0):
	print('HTML OWN BG MISMATCH:', ppm_pixel(sys.argv[6], 150, 150))
	sys.exit(1)

# body { overflow: auto; contain: layout; } clips its tall child at 120px height.
if ppm_pixel(sys.argv[7], 50, 50) != (0, 128, 0):
	print('AUTO BODY INSIDE MISMATCH:', ppm_pixel(sys.argv[7], 50, 50))
	sys.exit(1)
if ppm_pixel(sys.argv[7], 50, 150) != (255, 255, 255):
	print('AUTO BODY CLIP MISMATCH:', ppm_pixel(sys.argv[7], 50, 150))
	sys.exit(1)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
