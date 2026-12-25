#!/bin/sh
# Checks legacy table border numeric parsing, cellspacing integer parsing,
# table-only bordercolor, <img border> presentational hints (HTML Living
# Standard sections 15.3.3 and 15.3.9), and post-render dynamic table
# attribute updates propagating to cells.
# Last line: browser-table-legacy-border-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-legacy-border-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-legacy-border}
name=browser-table-legacy-border-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table legacy border</title>
<style>*{font:16px/20px monospace}body{width:900px;margin:0}</style>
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
function describe(html) {
	w.innerHTML = html;
	var out = [];
	w.querySelectorAll('table,td,img').forEach(function(e) {
		var c = getComputedStyle(e);
		out.push(e.tagName + ':' + c.borderWidth + '/' + c.borderStyle + '/' + c.borderColor + '/' + c.borderSpacing);
	});
	return out.join(' ; ');
}

/* Table border numeric parsing. */
check('border-space-0',
	describe('<table border=" 0"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/2px ; TD:0px/none/rgb(0, 0, 0)/2px');
check('border-plus-0',
	describe('<table border="+0"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/2px ; TD:0px/none/rgb(0, 0, 0)/2px');
check('border-007',
	describe('<table border="007"><tr><td>x</td></tr></table>'),
	'TABLE:7px/outset/rgb(0, 0, 0)/2px ; TD:1px/inset/rgb(0, 0, 0)/2px');
check('border-plus-4',
	describe('<table border="+4"><tr><td>x</td></tr></table>'),
	'TABLE:4px/outset/rgb(0, 0, 0)/2px ; TD:1px/inset/rgb(0, 0, 0)/2px');
check('border-2.7',
	describe('<table border="2.7"><tr><td>x</td></tr></table>'),
	'TABLE:2px/outset/rgb(0, 0, 0)/2px ; TD:1px/inset/rgb(0, 0, 0)/2px');
check('border-empty',
	describe('<table border=""><tr><td>x</td></tr></table>'),
	'TABLE:1px/outset/rgb(0, 0, 0)/2px ; TD:1px/inset/rgb(0, 0, 0)/2px');

/* Cellspacing rejects fractions, signs, and units. */
check('cellspacing-2.7',
	describe('<table cellspacing="2.7"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/2px ; TD:0px/none/rgb(0, 0, 0)/2px');
check('cellspacing-007',
	describe('<table cellspacing="007"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/7px ; TD:0px/none/rgb(0, 0, 0)/7px');

/* Table bordercolor applies only on table, propagates to cells when bordered. */
check('bordercolor-with-border',
	describe('<table border="2" bordercolor="red"><tr><td>x</td></tr></table>'),
	'TABLE:2px/solid/rgb(255, 0, 0)/2px ; TD:1px/solid/rgb(255, 0, 0)/2px');
check('bordercolor-without-border',
	describe('<table bordercolor="red"><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(255, 0, 0)/2px ; TD:0px/none/rgb(0, 0, 0)/2px');
check('bordercolor-on-td-ignored',
	describe('<table border="1"><tr><td bordercolor="red">x</td></tr></table>'),
	'TABLE:1px/outset/rgb(0, 0, 0)/2px ; TD:1px/inset/rgb(0, 0, 0)/2px');

/* <img border> sets solid border and pixel width (0px when empty/invalid). */
check('img-border-empty',
	describe('<img width="20" height="10" border="">'),
	'IMG:0px/solid/rgb(0, 0, 0)/0px');
check('img-border-007',
	describe('<img width="20" height="10" border="007">'),
	'IMG:7px/solid/rgb(0, 0, 0)/0px');
check('img-border-2.7',
	describe('<img width="20" height="10" border="2.7">'),
	'IMG:2px/solid/rgb(0, 0, 0)/0px');

/* Plain table without legacy attributes stays unchanged. */
check('plain-table',
	describe('<table><tr><td>x</td></tr></table>'),
	'TABLE:0px/none/rgb(0, 0, 0)/2px ; TD:0px/none/rgb(0, 0, 0)/2px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table legacy border dynamic</title>
<body>
<table id="t" border="0"><tr><td id="c">x</td></tr></table>
<script>
requestAnimationFrame(function() {
	requestAnimationFrame(function() {
		document.getElementById('t').setAttribute('border', '+4');
		requestAnimationFrame(function() {
			var ct = getComputedStyle(document.getElementById('t'));
			var cc = getComputedStyle(document.getElementById('c'));
			var got = ct.borderWidth + '/' + ct.borderStyle + ' ' + cc.borderWidth + '/' + cc.borderStyle;
			if (got === '4px/outset 1px/inset') {
				console.log('PASS dynamic-table-border');
				console.log('DONE PASS');
			} else {
				console.log('FAIL dynamic-table-border: got ' + got + ', want 4px/outset 1px/inset');
				console.log('DONE FAIL');
			}
		});
	});
});
</script>
</body>
HTML

cat > "$work/dynamic2.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table bordercolor dynamic</title>
<body>
<table id="t" border="2"><tr><td id="c">x</td></tr></table>
<script>
requestAnimationFrame(function() {
	requestAnimationFrame(function() {
		document.getElementById('t').setAttribute('bordercolor', 'red');
		requestAnimationFrame(function() {
			var cc = getComputedStyle(document.getElementById('c'));
			var got = cc.borderWidth + '/' + cc.borderStyle + '/' + cc.borderColor;
			if (got === '1px/solid/rgb(255, 0, 0)') {
				console.log('PASS dynamic-table-bordercolor');
				console.log('DONE PASS');
			} else {
				console.log('FAIL dynamic-table-bordercolor: got ' + got + ', want 1px/solid/rgb(255, 0, 0)');
				console.log('DONE FAIL');
			}
		});
	});
});
</script>
</body>
HTML

for page in static dynamic dynamic2; do
	timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=400 "$work/$page.html" > "$work/$page.out" 2>&1
	grep -E '^(PASS|FAIL|DONE) ' "$work/$page.out"
	if ! grep -q '^DONE PASS$' "$work/$page.out"; then
		echo "$name: FAIL"
		exit 1
	fi
done

echo "$name: PASS"
exit 0
