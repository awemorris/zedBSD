#!/bin/sh
# Checks table cell max-width bounds on column min-content and preferred widths:
# content-box and border-box, border/padding floor, unbreakable words, wrapping
# text, min-width beating max-width, border-collapse, colspan, table-layout:
# fixed ignoring row-1 max-width, percentage/calc max-width, wide tables,
# nested tables, huge limits and later changes (CSS 2.2 section
# 10.4, CSS Sizing 3 section 5.2, CSS Tables 3 section 4.2).
# Last line: browser-table-td-max-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-td-max-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-td-max-width}
name=browser-table-td-max-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table cell max-width</title>
<style>*{font:16px/20px monospace;box-sizing:content-box}body{width:900px;margin:0}table{border-spacing:0}td{padding:1px}</style>
<body><div id="w"></div>
<script>
var failed = 0;
function I(n) {
	return '<b style="display:inline-block;width:' + n + 'px;height:9px"></b>';
}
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
	w.querySelectorAll('table,td').forEach(function(e) {
		var r = e.getBoundingClientRect();
		out.push(e.tagName + [r.left, r.width].map(Math.round));
	});
	return out.join(' ');
}

/* Explicit px width clamped by max-width (content-box and border-box). */
check('px-width-clamped-content-box',
	measure('<div style="width:500px"><table><tr><td style="width:90px;max-width:60px;border:3px solid;padding:4px">' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,106 TD0,74 TD74,32');

check('px-width-clamped-border-box',
	measure('<div style="width:500px"><table><tr><td style="width:90px;max-width:60px;border:3px solid;padding:4px;box-sizing:border-box">' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,92 TD0,60 TD60,32');

/* Border-box max-width never shrinks below cell frame; content-box adds frame. */
check('max-width-below-frame-border-box',
	measure('<div style="width:500px"><table><tr><td style="max-width:10px;border:5px solid;padding:10px;box-sizing:border-box">' + I(180) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,62 TD0,30 TD30,32');

check('max-width-below-frame-content-box',
	measure('<div style="width:500px"><table><tr><td style="max-width:10px;border:5px solid;padding:10px">' + I(180) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,72 TD0,40 TD40,32');

/* Unbreakable content bounded in auto, max-content and min-content containers. */
check('unbreakable-auto',
	measure('<div style="width:500px"><table><tr><td style="max-width:60px">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,104 TD0,62 TD62,42');

check('unbreakable-max-content',
	measure('<div style="width:max-content"><table><tr><td style="max-width:60px">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,104 TD0,62 TD62,42');

check('unbreakable-min-content',
	measure('<div style="width:min-content"><table><tr><td style="max-width:60px">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,104 TD0,62 TD62,42');

check('max-width-zero-unbreakable',
	measure('<div style="width:500px"><table><tr><td style="max-width:0px">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,44 TD0,2 TD2,42');

/* Wrappable content: max-content clamps to max-width, min-content stays at widest word. */
check('wrappable-max-content',
	measure('<div style="width:500px"><table><tr><td style="max-width:60px">' + I(30) + ' ' + I(48) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,84 TD0,62 TD62,22');

check('wrappable-min-content',
	measure('<div style="width:min-content"><table><tr><td style="max-width:60px">' + I(30) + ' ' + I(48) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,72 TD0,50 TD50,22');

/* min-width beats max-width. */
check('min-width-beats-max-unbreakable',
	measure('<div style="width:500px"><table><tr><td style="min-width:80px;max-width:30px">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,124 TD0,82 TD82,42');

check('min-width-beats-max-short',
	measure('<div style="width:500px"><table><tr><td style="min-width:80px;max-width:30px">' + I(20) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,124 TD0,82 TD82,42');

check('min-width-beats-max-with-px-width',
	measure('<div style="width:500px"><table><tr><td style="width:120px;min-width:80px;max-width:30px">' + I(20) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,124 TD0,82 TD82,42');

/* Collapsed borders: frame uses half-borders. */
check('border-collapse-content-box',
	measure('<div style="width:500px"><table style="border-collapse:collapse"><tr><td style="max-width:60px;border:4px solid;padding:5px">' + I(180) + '<td style="border:4px solid">' + I(20) + '</table></div>'),
	'TABLE0,104 TD2,74 TD76,26');

check('border-collapse-border-box',
	measure('<div style="width:500px"><table style="border-collapse:collapse"><tr><td style="max-width:60px;border:4px solid;padding:5px;box-sizing:border-box">' + I(180) + '<td style="border:4px solid">' + I(20) + '</table></div>'),
	'TABLE0,90 TD2,60 TD62,26');

/* Colspan cell max-width bounds distributed width. */
check('colspan-max-width',
	measure('<div style="width:500px"><table><tr><td colspan="2" style="max-width:60px">' + I(180) + '<tr><td>' + I(10) + '<td>' + I(10) + '</table></div>'),
	'TABLE0,62 TD0,62 TD0,31 TD31,31');

/* Fixed table layout: row-1 td max-width does not fix column width. */
check('fixed-layout-ignores-row1-max-width',
	measure('<div style="width:500px"><table style="width:300px;table-layout:fixed"><tr><td style="max-width:60px">' + I(20) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,300 TD0,150 TD150,150');

/* Percentage and calc max-width on cells are ignored during intrinsic sizing. */
check('pct-max-width-auto-table',
	measure('<div style="width:500px"><table><tr><td style="max-width:20%">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,224 TD0,182 TD182,42');

check('pct-max-width-indefinite-float',
	measure('<div style="float:left"><table><tr><td style="max-width:20%">' + I(180) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,224 TD0,182 TD182,42');

check('calc-max-width-definite-table',
	measure('<div style="width:500px"><table style="width:300px"><tr><td style="width:200px;max-width:calc(10% + 20px)">' + I(20) + '<td>' + I(40) + '</table></div>'),
	'TABLE0,300 TD0,202 TD202,98');

/* Wide table: max-width does not prevent column from growing when extra room exists. */
check('wide-table-still-grows',
	measure('<div style="width:500px"><table style="width:400px"><tr><td style="max-width:60px">' + I(20) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,400 TD0,200 TD200,200');

/* Multi-row interaction: max-width with vs without explicit px width. */
check('two-rows-max-width-no-px-width',
	measure('<div style="width:500px"><table><tr><td style="max-width:60px">' + I(180) + '<td>' + I(20) + '<tr><td>' + I(120) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,144 TD0,122 TD122,22 TD0,122 TD122,22');

check('two-rows-max-width-with-px-width',
	measure('<div style="width:500px"><table><tr><td style="width:120px;max-width:60px">' + I(20) + '<td>' + I(20) + '<tr><td>' + I(50) + ' ' + I(50) + ' ' + I(50) + '<td>' + I(20) + '</table></div>'),
	'TABLE0,84 TD0,62 TD62,22 TD0,62 TD62,22');

/* Nested table inside td max-width: outer cell is bounded while inner table keeps its own minimum. */
check('nested-table-in-td-max-width',
	measure('<div style="width:500px"><table><tr><td style="max-width:60px"><table><tr><td>' + I(180) + '</table><td>' + I(20) + '</table></div>'),
	'TABLE0,84 TD0,62 TABLE1,182 TD1,182 TD62,22');

/* A max-width past the largest length bounds nothing. */
check('huge-max-width',
	measure('<div style="width:500px"><table><tr><td style="max-width:99999999px">' + I(180) + '<td style="max-width:1e30px">' + I(40) + '</table></div>'),
	'TABLE0,224 TD0,182 TD182,42');

/* A max-width set and removed after the first layout moves the columns each time. */
function columns() {
	var out = [];
	w.querySelectorAll('td').forEach(function(e) {
		out.push(Math.round(e.getBoundingClientRect().width));
	});
	return out.join(' ');
}
measure('<div style="width:500px"><table><tr><td>' + I(180) + '<td>' + I(40) + '</table></div>');
var target = w.querySelector('td');
target.style.maxWidth = '60px';
check('max-width-set-later', columns(), '62 42');
target.style.minWidth = '80px';
check('min-width-set-later', columns(), '82 42');
target.style.minWidth = '';
target.style.maxWidth = '';
check('max-width-removed-later', columns(), '182 42');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

out=$(BROWSER_LAYOUT_MEMO_VERIFY=1 "$browser" --run --width=800 --height=600 "$work/static.html" 2>&1)
rc=$?
printf '%s\n' "$out" | grep -E '^(PASS|FAIL|DONE) '
if [ "$rc" -ne 0 ]; then
	echo "$name: FAIL (exit $rc)"
	exit 1
fi
if printf '%s\n' "$out" | grep -q '^DONE PASS$'; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
