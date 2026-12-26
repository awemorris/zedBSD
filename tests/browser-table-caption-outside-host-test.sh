#!/bin/sh
# Checks table caption placement outside border and padding at full table
# border-box width (CSS Tables 3 section 3.1), table grid-box decoration
# painting (border, background, box-shadow, border-radius exclude caption;
# outline includes caption), hit testing, overflow:hidden, and post-render
# dynamic caption-side updates.
# Last line: browser-table-caption-outside-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-caption-outside-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-caption-outside}
name=browser-table-caption-outside-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/geom.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table caption geom</title>
<style>*{font:16px/20px monospace;letter-spacing:0}body{width:900px;margin:0}</style>
<body><div id="w"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
		failed = 1;
	}
}
function measure(html) {
	w.innerHTML = html;
	var out = [];
	w.querySelectorAll('table,caption,td').forEach(function(e) {
		var r = e.getBoundingClientRect();
		out.push(e.tagName + [r.left, r.top, r.width, r.height].map(Math.round));
	});
	return out.join(' ');
}

check('cap-top',
	measure('<table style="border:3px solid;padding:5px"><caption><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,82,62 CAPTION0,0,82,20 TD10,30,62,22');

check('cap-bottom',
	measure('<table style="border:3px solid;padding:5px"><caption style="caption-side:bottom"><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,82,62 CAPTION0,42,82,20 TD10,10,62,22');

check('cap-margin',
	measure('<table style="border:3px solid;padding:5px"><caption style="margin:4px"><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,82,70 CAPTION4,4,74,20 TD10,38,62,22');

check('cap-collapse',
	measure('<table style="border:3px solid;border-collapse:collapse"><caption><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,68,48 CAPTION0,0,68,20 TD2,22,65,25');

check('cap-height-90',
	measure('<table style="border:3px solid;height:90px"><caption><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,72,110 CAPTION0,0,72,20 TD5,25,62,80');

check('cap-both',
	measure('<table border=1><caption><b style="display:inline-block;width:20px;height:9px"></b><caption style="caption-side:bottom"><b style="display:inline-block;width:30px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,70,70 CAPTION0,0,70,20 CAPTION0,50,70,20 TD3,23,64,24');

check('cap-flex-wide',
	measure('<div style="display:flex"><table style="border:3px solid"><caption><b style="display:inline-block;width:150px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table></div>'),
	'TABLE0,0,150,52 CAPTION0,0,150,20 TD5,25,140,22');

/* Table without caption must remain unchanged. */
check('no-caption',
	measure('<table style="border:3px solid;padding:5px"><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,82,42 TD10,10,62,22');

/* getComputedStyle(table).height includes caption. */
w.innerHTML = '<table id="th" style="border:3px solid;padding:5px;height:90px"><caption><b style="display:inline-block;width:40px;height:9px"></b></caption><tr><td><b style="display:inline-block;width:60px;height:9px"></b></table>';
check('computed-height', getComputedStyle(document.getElementById('th')).height, '110px');

/* Hit testing with overflow:hidden and narrow caption. */
w.innerHTML = '<table id="t1" style="border:3px solid;padding:5px;width:200px;overflow:hidden"><caption id="c1" style="width:40px;height:20px"></caption><tr><td id="d1" style="height:20px"></td></tr></table>';
check('hit-caption', document.elementFromPoint(10, 10).id, 'c1');
check('hit-beside-caption', document.elementFromPoint(100, 10).id, 't1');
check('hit-border', document.elementFromPoint(100, 25).id, 't1');
check('hit-cell', document.elementFromPoint(100, 35).id, 'd1');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table caption paint</title>
<style>body{margin:20px;background:white;font:16px/20px monospace}</style>
<body>
<table style="border:3px solid rgb(0,0,255);padding:5px;background:rgb(255,255,0);outline:4px solid rgb(255,0,0);box-shadow:0 0 0 2px rgb(0,128,0);width:120px">
	<caption style="background:rgb(0,255,0);height:20px"></caption>
	<tr><td style="height:20px"></td></tr>
</table>
</body>
HTML

cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table caption dynamic</title>
<style>*{font:16px/20px monospace;letter-spacing:0}body{margin:0;background:white}</style>
<body>
<table id="t" style="border:3px solid rgb(0,0,255);padding:5px">
	<caption id="c" style="background:rgb(0,255,0)"><b style="display:inline-block;width:40px;height:9px"></b></caption>
	<tr><td><b style="display:inline-block;width:60px;height:9px"></b></td></tr>
</table>
<script>
requestAnimationFrame(function() {
	requestAnimationFrame(function() {
		document.getElementById('c').style.captionSide = 'bottom';
		requestAnimationFrame(function() {
			var r = document.getElementById('c').getBoundingClientRect();
			var got = [r.left, r.top, r.width, r.height].map(Math.round).join(',');
			if (got === '0,42,82,20') {
				console.log('PASS dynamic-caption-side');
				console.log('DONE PASS');
			} else {
				console.log('FAIL dynamic-caption-side: got ' + got + ', want 0,42,82,20');
				console.log('DONE FAIL');
			}
		});
	});
});
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=600 "$work/geom.html" > "$work/geom.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/geom.out"
if ! grep -q '^DONE PASS$' "$work/geom.out"; then
	echo "$name: FAIL"
	exit 1
fi

timeout 60 "$browser" --render --output="$work/paint.ppm" --width=200 --height=120 --settle-ms=300 "$work/paint.html" > "$work/paint.out" 2>&1
/usr/bin/python3 - "$work/paint.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
# Caption is at y=20..39, x=20..139 (lime).
# Table grid border is at y=40..81 (blue at x=21).
# Outline is 4px red around wrapper box y=16..85 (red at x=17).
reds = [y for y in range(10, 100) if im.getpixel((17, y)) == (255, 0, 0)]
blues = [y for y in range(10, 100) if im.getpixel((21, y)) == (0, 0, 255)]
limes = [y for y in range(10, 100) if im.getpixel((30, y)) == (0, 255, 0)]
ok = True
if not reds or min(reds) != 16 or max(reds) < 84:
    print("FAIL outline y-range:", min(reds) if reds else None, max(reds) if reds else None)
    ok = False
else:
    print("PASS paint-outline")
if not blues or min(blues) != 40:
    print("FAIL border y-start:", min(blues) if blues else None)
    ok = False
else:
    print("PASS paint-border-below-caption")
if not limes or min(limes) != 20 or max(limes) != 39:
    print("FAIL caption y-range:", min(limes) if limes else None, max(limes) if limes else None)
    ok = False
else:
    print("PASS paint-caption-area")
# Verify table yellow background does not bleed into caption row (y=25, x=21 should be lime, not blue or yellow).
if im.getpixel((21, 25)) != (0, 255, 0):
    print("FAIL caption-edge-not-bordered:", im.getpixel((21, 25)))
    ok = False
else:
    print("PASS paint-caption-edge")
sys.exit(0 if ok else 1)
PY

# What overflow cuts of a table: hidden and clip do (at the rounded corners too), auto and scroll do not.
cat > "$work/overflow.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}table{width:200px;height:40px;border-spacing:0;margin:0 0 10px 0}td{padding:0;background:rgb(0,255,0)}b{position:relative;left:150px;display:block;width:100px;height:10px;background:rgb(0,0,255)}caption{height:20px;background:rgb(255,0,0)}</style>
<table style="overflow:hidden;border-radius:20px"><td><b></b></table>
<table style="overflow:clip"><td><b></b></table>
<table style="overflow:auto"><td><b></b></table>
<table style="overflow:scroll"><td><b></b></table>
<table style="overflow:hidden;border-radius:20px"><caption></caption><td><b></b></table>
HTML
timeout 60 "$browser" --render --output="$work/overflow.ppm" --width=300 --height=300 --settle-ms=300 "$work/overflow.html" > "$work/overflow.out" 2>&1
/usr/bin/python3 -I - "$work/overflow.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys
pixels = open(sys.argv[1], 'rb').read()[-300 * 300 * 3:]
def at(x, y):
    return pixels[(y * 300 + x) * 3:(y * 300 + x) * 3 + 3].hex()
got = [at(1, 1), at(100, 20), at(225, 20), at(225, 70), at(225, 120), at(225, 170), at(1, 201), at(100, 205), at(225, 240)]
want = ['ffffff', '00ff00', 'ffffff', 'ffffff', '0000ff', '0000ff', 'ffffff', 'ff0000', 'ffffff']
if got != want:
    print("FAIL table-overflow: got", got, "want", want)
    sys.exit(1)
print("PASS table-overflow")
PY

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/dynamic.html" > "$work/dynamic.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/dynamic.out"
if ! grep -q '^DONE PASS$' "$work/dynamic.out"; then
	echo "$name: FAIL"
	exit 1
fi

echo "$name: PASS"
exit 0
