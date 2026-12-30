#!/bin/sh
# Checks an <image> of an svg as a canvas's picture: drawImage at its own size
# and at a size, a pattern, an ImageBitmap, one without a source (nothing
# drawn), one that failed (InvalidStateError), and that another svg element is
# no picture.
# Last line: browser-canvas-svg-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-svg-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-svg-image}
name=browser-canvas-svg-image-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html>
<svg width="200" height="60"><image id="a" width="40" height="40"/><image id="b" width="40" height="40"/><image id="c" href="none.png" width="40" height="40"/><rect id="r" width="9" height="9"/></svg>
<script>
var picture = document.createElement('canvas');
picture.width = picture.height = 20;
picture.getContext('2d').fillStyle = '#00ff00';
picture.getContext('2d').fillRect(0, 0, 20, 20);
a.setAttribute('href', picture.toDataURL());
function tell(label, work) {
	var canvas = document.createElement('canvas'), context = canvas.getContext('2d'), said;
	try { work(context); said = [10, 24, 55].map(function (at) { return context.getImageData(at, at, 1, 1).data[1]; }).join(); } catch (e) { said = e.name; }
	console.log('RES ' + label + ' ' + said);
}
onload = async function () {
	var bitmap;
	tell('own', function (x) { x.drawImage(a, 5, 5); });
	tell('sized', function (x) { x.drawImage(a, 0, 0, 60, 60); });
	tell('pattern', function (x) { x.fillStyle = x.createPattern(a, 'repeat'); x.fillRect(0, 0, 60, 60); });
	tell('none', function (x) { x.drawImage(b, 0, 0); });
	tell('failed', function (x) { x.drawImage(c, 0, 0); });
	tell('rect', function (x) { x.drawImage(r, 0, 0); });
	bitmap = await createImageBitmap(a);
	console.log('RES bitmap ' + bitmap.width + 'x' + bitmap.height);
};
</script>
PAGE
cat > "$work/want.txt" <<'WANT'
RES own 255,255,0
RES sized 255,255,255
RES pattern 255,255,255
RES none 0,0,0
RES failed InvalidStateError
RES rect TypeError
RES bitmap 20x20
WANT

# Runs the page and compares what it told.
timeout 60 "$browser" --run --settle-ms=1500 "$work/page.html" 2>&1 | grep 'RES ' | sed 's/^.*RES /RES /' > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
