#!/bin/sh
# Checks on the Linux host that the letters the sans-serif font lacks (Polish, Czech, Turkish, Greek, Cyrillic,
# Vietnamese) are as wide as the desktop's font of those letters makes them, not as the monospaced font does, that a
# letter the sans-serif font has keeps its own, and that the monospace family keeps one width.
# Last line: browser-latin-letters-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-latin-letters-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-latin-letters}
name=browser-latin-letters-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>span{font-size:100px}</style><div id=d></div>
<script>
// The code points, each measured in the two generic families and bold.
var points = [0x142, 0x105, 0x131, 0x159, 0x151, 0x11f, 0x3b9, 0x416, 0x1ebf, 0xa3, 0x161, 0x73];
function width(point, family, weight) {
	var span = document.createElement('span');
	span.style.fontFamily = family;
	span.style.fontWeight = weight;
	span.textContent = String.fromCodePoint(point).repeat(10);
	document.getElementById('d').appendChild(span);
	var measured = span.getBoundingClientRect().width / 10;
	span.remove();
	return measured.toFixed(1);
}
points.forEach(function (point) {
	console.log('AT ' + point.toString(16) + ' ' + width(point, 'sans-serif', 400) + ' ' + width(point, 'sans-serif', 700) + ' ' + width(point, 'monospace', 400));
});
var context = document.createElement('canvas').getContext('2d');
context.font = '100px sans-serif';
console.log('AT canvas ' + context.measureText('\u0142').width.toFixed(1));
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" 2>&1 | sed -n 's/.*AT /AT /p' > "$work/said"

# The advances in the files of the fonts, in hundredths of the size.
cat > "$work/wanted" <<'WANTED'
AT 142 25.8 25.8 60.0
AT 105 56.1 56.1 60.0
AT 131 25.8 25.8 60.0
AT 159 41.3 41.3 60.0
AT 151 60.5 60.5 60.0
AT 11f 61.5 61.5 60.0
AT 3b9 33.2 33.2 60.0
AT 416 90.5 90.5 60.0
AT 1ebf 56.4 56.4 60.0
AT a3 57.2 57.2 60.0
AT 161 47.3 47.3 60.0
AT 73 47.3 47.3 60.0
AT canvas 25.8
WANTED
if diff "$work/wanted" "$work/said"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
