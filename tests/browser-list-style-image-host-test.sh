#!/bin/sh
# Checks list-style-image: the computed value and the shorthand, and the markers drawn as pictures (a PNG at its own
# size, a gradient and an SVG without a size as 1em squares), in outside, inside and inline list items, with the
# list-style-type's marker when the picture cannot be had.
# Last line: browser-list-style-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-style-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-list-style-image-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-list-style-image.XXXXXX") || exit 1
fi

# A red picture 10 px wide and 20 px tall, and a blue one with no size of its own.
/usr/bin/python3 -I - "$work" <<'PY'
import struct, sys, zlib
def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
rows = b''.join(b'\x00' + b'\xff\x00\x00' * 10 for _ in range(20))
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 10, 20, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b'')
open(sys.argv[1] + '/red.png', 'wb').write(png)
open(sys.argv[1] + '/blue.svg', 'w').write('<svg xmlns="http://www.w3.org/2000/svg"><rect width="100%" height="100%" fill="#0000ff"/></svg>')
PY

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>list-style-image</title>
<style>
body{margin:0;font:20px/20px monospace;color:#000;background:#fff}
ul{margin:0;padding:0 0 0 40px;height:30px}
.r{list-style-image:url(red.png)}
.i{display:inline list-item}
</style>
<ul class="r"><li id="one">ab</li></ul>
<ul><li id="missing" style="list-style:square url(missing.png)">ab</li></ul>
<ul><li id="none" style="list-style:none url(red.png)">ab</li></ul>
<ul><li id="gradient" style="list-style-image:linear-gradient(#00ff00,#00ff00)">ab</li></ul>
<ul class="r"><li style="list-style-position:inside"><span id="inside">ab</span></li></ul>
<ul><span class="i r" id="inline">ab</span></ul>
<ul><li style="list-style:inside url(blue.svg)"><span id="svg">ab</span></li></ul>
<div id="bg" style="background-image:url(red.png);height:0"></div>
<ol style="display:none"><li id="shorthand" style="list-style:inside">x</li></ol>
<p id="specified"></p>
<script>
const $ = id => document.getElementById(id);
const rect = id => $(id).getBoundingClientRect();
const computed = id => getComputedStyle($(id));
window.onload = () => {
	const url = computed('bg').backgroundImage;
	console.log('LS inherited ' + (computed('one').listStyleImage === url));
	console.log('LS shorthand-computed ' + (computed('one').listStyle === 'outside ' + url + ' disc'));
	console.log('LS gradient ' + computed('gradient').listStyleImage.startsWith('linear-gradient('));
	console.log('LS initial ' + computed('bg').listStyleImage);
	console.log('LS reset ' + computed('shorthand').listStyleType + ' ' + computed('shorthand').listStyleImage);
	const s = $('specified').style;
	s.listStyle = 'url(red.png)';
	console.log('LS set ' + s.listStyle + ' ' + s.listStyleImage);
	s.listStyle = 'none';
	console.log('LS set-none ' + s.listStyle + ' ' + s.listStyleImage + ' ' + s.listStyleType);
	s.listStyle = 'circle inside none';
	console.log('LS set-circle ' + s.listStyle);
	console.log('LS supports ' + [['list-style-image', 'url(a.png), url(b.png)'], ['list-style', 'square url(a.png) inside'],
		['list-style', 'disc circle'], ['list-style-image', 'image-set(url(a.png) 2x)']].map(p => CSS.supports(p[0], p[1])).join(' '));
	// A 20 px tall picture stands on the baseline and grows the line over it.
	console.log('LS grown ' + rect('one').height);
	console.log('LS inside-x ' + rect('inside').left);
	console.log('LS inline-width ' + rect('inline').width);
	console.log('LS svg-x ' + rect('svg').left);
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=600 --width=300 --height=300 "$work/page.html" > "$work/out" 2>&1
grep -o 'LS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
LS inherited true
LS shorthand-computed true
LS gradient true
LS initial none
LS reset disc none
LS set url("red.png") url("red.png")
LS set-none none none none
LS set-circle inside none circle
LS supports false true false true
LS grown 24
LS inside-x 62
LS inline-width 46
LS svg-x 72
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# The missing picture's item keeps its square.
timeout 60 "$browser" --dump=layout --width=300 --height=300 "$work/page.html" > "$work/layout" 2>&1
grep -q '"▪"' "$work/layout" || { echo "no square marker for the missing picture"; failed=1; }

# The pictures, where the markers stand: a space's width (12 px) before the content at x 40.
timeout 60 "$browser" --render --settle-ms=600 --output="$work/page.ppm" --width=300 --height=300 "$work/page.html" > /dev/null 2>&1
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || failed=1
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
def color(box, want):
    found = sum(1 for x in range(box[0], box[2]) for y in range(box[1], box[3]) if image.getpixel((x, y)) == want)
    return found, (box[2] - box[0]) * (box[3] - box[1])
checks = [
    ('one', (18, 0, 28, 20), (255, 0, 0)),
    ('none', (18, 60, 28, 80), (255, 0, 0)),
    ('gradient', (8, 90, 28, 110), (0, 255, 0)),
    ('inside', (40, 120, 50, 140), (255, 0, 0)),
    ('inline', (40, 150, 50, 170), (255, 0, 0)),
    ('svg', (40, 180, 60, 200), (0, 0, 255)),
]
failed = 0
for name, box, want in checks:
    found, area = color(box, want)
    if found != area:
        print('pixels %s: %d of %d' % (name, found, area))
        failed = 1
sys.exit(failed)
PY

if [ $failed -eq 0 ]; then
	echo "browser-list-style-image-host-test: PASS"
	exit 0
fi
echo "browser-list-style-image-host-test: FAIL"
exit 1
