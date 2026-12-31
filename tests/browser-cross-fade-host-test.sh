#!/bin/sh
# Checks -webkit-cross-fade(): read and computed, and drawn as the two pictures mixed, at a size between theirs, in a
# background, a mask, content and a list-style-image; its URLs are taken from the sheet's place, or the page's in a style
# attribute.
# Last line: browser-cross-fade-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cross-fade-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-cross-fade-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cross-fade.XXXXXX") || exit 1
fi

# A red picture 10 by 20, a green one 20 by 10, an opaque one and a clear one 10 by 10.
/usr/bin/python3 -I - "$work" <<'PY'
import struct, sys, zlib
def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
def png(name, width, height, pixel):
    rows = b''.join(b'\x00' + bytes(pixel) * width for _ in range(height))
    data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0))
    data += chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b'')
    open(sys.argv[1] + '/' + name, 'wb').write(data)
png('red.png', 10, 20, (255, 0, 0, 255))
png('green.png', 20, 10, (0, 255, 0, 255))
png('opaque.png', 10, 10, (0, 0, 0, 255))
png('clear.png', 10, 10, (0, 0, 0, 0))
PY

mkdir -p "$work/sheet"
echo '#linked{height:20px;background:-webkit-cross-fade(url(../red.png), url("../green.png"), 0.5) no-repeat, url(../red.png) 100px 0 no-repeat}' > "$work/sheet/sheet.css"

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>cross-fade</title>
<link rel="stylesheet" href="sheet/sheet.css">
<style>
body{margin:0;font:20px/20px monospace;background:#fff}
div{height:30px}
#background{background:-webkit-cross-fade(url(red.png), url(green.png), 50%) no-repeat}
#mask{width:10px;height:10px;background:#000;mask-image:-webkit-cross-fade(url(opaque.png), url(clear.png), 0.5)}
#content::before{content:-webkit-cross-fade(url(red.png), url(green.png), 0.5)}
#item{margin:0;padding:0 0 0 40px;list-style-image:-webkit-cross-fade(url(red.png), url(green.png), 0.5)}
</style>
<div id="background"></div>
<div style="height:30px"><div id="mask"></div></div>
<div id="content"></div>
<ul id="item"><li>ab</li></ul>
<div id="linked"></div>
<div id="attribute" style="background-image:-webkit-cross-fade(url(red.png), url(#x), 0.25)"></div>
<script>
window.onload = () => {
	console.log('CF computed ' + getComputedStyle(document.getElementById('background')).backgroundImage);
	console.log('CF linked ' + getComputedStyle(document.getElementById('linked')).backgroundImage);
	console.log('CF attribute ' + getComputedStyle(document.getElementById('attribute')).backgroundImage);
	console.log('CF supports ' + ['-webkit-cross-fade(url(a.png), url(b.png), 25%)', '-webkit-cross-fade(url(a.png), url(b.png))',
		'-webkit-cross-fade(url(a.png), url(b.png), 1, 2)', '-webkit-cross-fade(url(a.png), red, 0.5)'].map(v => CSS.supports('background-image', v)).join(' '));
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=600 --width=300 --height=200 "$work/page.html" > "$work/out" 2>&1
place=$(cd "$work" && pwd)
grep -o 'CF .*' "$work/out" | sed "s|file://$place/|DIR/|g" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
CF computed -webkit-cross-fade(url("DIR/red.png"), url("DIR/green.png"), 0.5)
CF linked -webkit-cross-fade(url("DIR/red.png"), url("DIR/green.png"), 0.5), url("DIR/red.png")
CF attribute -webkit-cross-fade(url("DIR/red.png"), url("#x"), 0.25)
CF supports true false false false
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# Half red and half green, 15 by 15; the mask half clear over white; the list marker at 13..28 before the content.
timeout 60 "$browser" --render --settle-ms=600 --output="$work/page.ppm" --width=300 --height=200 "$work/page.html" > /dev/null 2>&1
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || failed=1
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
def near(point, want):
    got = image.getpixel(point)
    return all(abs(g - w) <= 2 for g, w in zip(got, want))
checks = [
    ('background', (7, 7), (128, 128, 0)),
    ('background edge', (16, 7), (255, 255, 255)),
    ('mask', (5, 35), (128, 128, 128)),
    ('content', (7, 72), (128, 128, 0)),
    ('marker', (20, 100), (128, 128, 0)),
    ('linked', (7, 117), (128, 128, 0)),
]
failed = 0
for name, point, want in checks:
    if not near(point, want):
        print('%s %s: %s, want %s' % (name, point, image.getpixel(point), want))
        failed = 1
sys.exit(failed)
PY

if [ $failed -eq 0 ]; then
	echo "browser-cross-fade-host-test: PASS"
	exit 0
fi
echo "browser-cross-fade-host-test: FAIL"
exit 1
