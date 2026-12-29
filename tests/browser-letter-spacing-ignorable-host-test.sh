#!/bin/sh
# Checks on the Linux host that letter-spacing follows no character drawn as
# nothing with no width (a soft hyphen, a zero width space, the direction
# marks and others): widths, Range widths, the hyphen of a broken word and the
# picture are those of the text without it.
# Last line: browser-letter-spacing-ignorable-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-letter-spacing-ignorable-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-letter-spacing-ignorable-host-test
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-letter-spacing-ignorable.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# A monospace character is 12.04px at 20px, and takes 17.04px with 5px of letter-spacing.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>letter-spacing ignorable</title>
<style>
body{margin:0;font:20px/20px monospace;letter-spacing:5px}
</style>
<div><span id="plain">aabb</span></div>
<div><span id="visible">aacbb</span></div>
<div id="each"></div>
<div id="range">aa&shy;bb</div>
<div style="width:80px"><span id="broken">aaa&shy;bbb</span></div>
<script>
addEventListener("load", function () {
	var checks = 0, failed = 0;
	function check(label, got, want) {
		var good = Math.abs(got - want) <= 0.5;
		checks++;
		if (!good)
			failed++;
		console.log((good ? 'PASS ' : 'FAIL ') + label + ': ' + got.toFixed(2) + (good ? '' : ', expected ' + want));
	}
	function element(id) { return document.getElementById(id); }
	check('plain', element('plain').getBoundingClientRect().width, 68.2);
	check('3 visible', element('visible').getBoundingClientRect().width, 85.2);
	['00AD', '200B', '200E', '200F', '2060', '202A', '2066', 'FEFF', '180E', '200C', '200D', '034F'].forEach(function (hex) {
		var span = document.createElement('span');
		span.textContent = 'aa' + String.fromCharCode(parseInt(hex, 16)) + 'bb';
		element('each').appendChild(span);
		element('each').appendChild(document.createElement('br'));
		check('1 U+' + hex, span.getBoundingClientRect().width, 68.2);
	});
	var text = element('range').firstChild, widths = [0, 17.0, 34.1, 34.1, 51.1, 68.2];
	for (var end = 0; end <= 5; end++) {
		var range = document.createRange();
		range.setStart(text, 0);
		range.setEnd(text, end);
		check('4 range to ' + end, range.getBoundingClientRect().width, widths[end]);
	}
	var rects = element('broken').getClientRects();
	check('5 lines', rects.length, 2);
	check('5 first line', rects[0].width, 63.2);
	console.log('DONE ' + checks + ' ' + failed);
});
</script>
PAGE

failures=0
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -E '(PASS|FAIL) ' "$work/out"
grep -q 'DONE 22 0' "$work/out" || failures=1

# The picture of a text with a soft hyphen is that of the text without it, left to right and right to left.
draw() {
	printf '%s' '<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff;font:20px/30px monospace;letter-spacing:5px}</style>' "$2" > "$work/$1.html"
	timeout 60 "$browser" --render --width=200 --height=60 --output="$work/$1.ppm" "$work/$1.html" > "$work/$1.log" 2>&1 || failures=1
}
alike() {
	if /usr/bin/python3 -I - "$work/$2.ppm" "$work/$3.ppm" <<'PY'
import sys
one, other = (open(path, 'rb').read() for path in sys.argv[1:3])
# The same pixels, and something drawn at all.
sys.exit(0 if one == other and any(byte != 255 for byte in one[-200 * 60 * 3:]) else 1)
PY
	then
		echo "PASS $1"
	else
		echo "FAIL $1"
		failures=1
	fi
}
draw shy '<div>aa&shy;bb</div>'
draw plain '<div>aabb</div>'
draw shy-rtl '<div><bdo dir="rtl">aa&shy;bb</bdo></div>'
draw plain-rtl '<div><bdo dir="rtl">aabb</bdo></div>'
alike "6 the picture" shy plain
alike "right-to-left picture" shy-rtl plain-rtl

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
