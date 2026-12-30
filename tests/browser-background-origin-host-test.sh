#!/bin/sh
# Checks background-origin: the box each layer's image is placed in, from the
# longhand and from the shorthand (whose one box is the clip as well), and what
# the page reads back of it (CSS Backgrounds 3 section 3.8).
# Last line: browser-background-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-background-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-background-origin}
name=browser-background-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Boxes of borders 8, padding 10 and content 64 by 34 (100 by 70 in all), each with a tile of 20 by 20.
cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; background: #fff; }
div { position: absolute; left: 0; box-sizing: border-box; width: 100px; height: 70px; border: 8px solid transparent; padding: 10px;
    background: linear-gradient(#f00, #f00) 0 0 / 20px 20px no-repeat; }
</style>
<div style="top:0"></div>
<div style="top:80px;background-origin:border-box"></div>
<div style="top:160px;background-origin:content-box"></div>
<div style="top:240px;background-origin:content-box;background-position:100% 100%"></div>
<div style="top:320px;background-origin:content-box;background-size:50% 50%"></div>
<div style="top:400px;background-origin:content-box;background-attachment:local;overflow:auto"></div>
<div style="top:480px;background:linear-gradient(#f00,#f00) no-repeat content-box"></div>
<div style="top:560px;background:linear-gradient(#fff,#fff) padding-box,linear-gradient(#f00,#f00) no-repeat border-box"></div>
<div style="top:640px;background-origin:inherit"></div>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=140 --height=720 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = (int(field) for field in data.split(None, 4)[1:3])
pixels = data[-width * height * 3:]
failed = 0

def check(label, top, want):
	"""The box around the red of the 80 rows from a top: left, top, right and bottom, from the box's corner."""
	global failed
	red = [(x, y - top) for y in range(top, min(top + 80, height)) for x in range(width)
	    if pixels[(y * width + x) * 3:(y * width + x) * 3 + 3] == b'\xff\0\0']
	got = None
	if red:
		got = (min(x for x, y in red), min(y for x, y in red), max(x for x, y in red) + 1, max(y for x, y in red) + 1)
	print(('PASS ' if got == want else 'FAIL ') + label + ('' if got == want else f': {got}, not {want}'))
	if got != want:
		failed = 1

check('padding', 0, (8, 8, 28, 28))
check('border', 80, (0, 0, 20, 20))
check('content', 160, (18, 18, 38, 38))
check('content-end', 240, (62, 32, 82, 52))
check('content-size', 320, (18, 18, 50, 35))
check('content-local', 400, (18, 18, 38, 38))
check('shorthand-content', 480, (18, 18, 82, 52))
check('shorthand-frame', 560, (0, 0, 100, 70))
check('inherit', 640, (8, 8, 28, 28))
sys.exit(failed)
PY
painted=$?

# What the page reads back; one line for each value, the name first.
cat > "$work/read.html" <<'HTML'
<!doctype html>
<div id=d></div>
<script>
var d = document.getElementById('d');
var said = [];
function read(name, text) {
	d.style.cssText = text;
	said.push(name + ' ' + d.style.backgroundOrigin + ' / ' + d.style.backgroundClip + ' / ' + getComputedStyle(d).backgroundOrigin);
}
read('one', 'background: red border-box');
read('two', 'background: red content-box padding-box');
read('none', 'background: red');
read('layers', 'background: url(a) content-box, red border-box');
read('text', 'background: red text content-box');
read('list', 'background-image: none, none; background-origin: content-box, border-box');
read('webkit', '-webkit-background-origin: border-box');
read('bad', 'background-origin: text');
console.log(said.join('; '));
</script>
HTML
want='one border-box / border-box / border-box; two content-box / padding-box / content-box; none initial / initial / padding-box; layers content-box, border-box / content-box, border-box / content-box, border-box; text content-box / text / content-box; list content-box, border-box /  / content-box, border-box; webkit border-box /  / border-box; bad  /  / padding-box'
got=$(timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/read.html" 2>&1)
read_back=0
case "$got" in
*"$want"*) echo "PASS read" ;;
*) echo "FAIL read: $got"; read_back=1 ;;
esac
if [ "$painted" -eq 0 ] && [ "$read_back" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
