#!/bin/sh
# Checks table min-width (px, %, calc, border-box, min-width > max-width,
# border-collapse, caption, rtl, margin:auto, shrink-to-fit parents, indefinite
# percentage min-width, nested tables, flex/grid) and explicit-width tables with
# pixel-width cells (CSS Sizing 3 section 5.2, CSS Tables 3 section 4.2).
# Last line: browser-table-min-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-min-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-min-width}
name=browser-table-min-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table min-width and cell width</title>
<style>*{font:16px/20px monospace;box-sizing:content-box}body{width:900px;margin:0}table{border-spacing:2px;border:3px solid;padding:5px}td{padding:1px}</style>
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
	w.querySelectorAll('table,caption,td').forEach(function(e) {
		var r = e.getBoundingClientRect();
		out.push(e.tagName + [r.left, r.top, r.width, r.height].map(Math.round));
	});
	return out.join(' ');
}

/* Table min-width: px, %, calc, border-box, min-width > max-width. */
check('min-width-px',
	measure('<div style="width:600px"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

check('min-width-pct',
	measure('<div style="width:600px"><table style="min-width:50%"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,316,42 TD10,10,136,22 TD148,10,158,22');

check('min-width-calc',
	measure('<div style="width:600px"><table style="min-width:calc(100px + 10%)"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,176,42 TD10,10,71,22 TD83,10,83,22');

check('min-width-border-box',
	measure('<div style="width:600px"><table style="min-width:200px;box-sizing:border-box"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,200,42 TD10,10,83,22 TD95,10,95,22');

check('min-width-over-max-width',
	measure('<div style="width:600px"><table style="min-width:300px;max-width:100px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,316,42 TD10,10,136,22 TD148,10,158,22');

check('min-width-auto-fixed-layout',
	measure('<div style="width:600px"><table style="width:auto;table-layout:fixed;min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

/* Shrink-to-fit parents and indefinite percentage min-width. */
check('min-width-in-float',
	measure('<div style="float:left"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

check('min-width-pct-in-float-indefinite',
	measure('<div style="float:left"><table style="min-width:50%"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,156,42 TD10,10,62,22 TD74,10,72,22');

check('min-width-in-inline-block',
	measure('<div style="display:inline-block"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

check('min-width-in-absolute',
	measure('<div style="position:absolute"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

check('min-width-in-min-content',
	measure('<div style="width:min-content"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

check('min-width-in-narrow-parent',
	measure('<div style="width:50px"><table style="min-width:200px"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,90,22 TD102,10,104,22');

/* Caption, margin:auto, border-collapse, direction:rtl. */
check('min-width-margin-auto-caption',
	measure('<div style="width:600px"><table style="min-width:200px;margin:auto"><caption>' + I(20) + '</caption><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE192,0,216,62 CAPTION192,0,216,20 TD202,30,90,22 TD294,30,104,22');

check('min-width-collapse-caption',
	measure('<div style="width:600px"><table style="min-width:200px;border-collapse:collapse"><caption>' + I(20) + '</caption><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,203,48 CAPTION0,0,203,20 TD2,22,93,25 TD94,22,107,25');

check('min-width-collapse-border-box',
	measure('<div style="width:600px"><table style="min-width:200px;box-sizing:border-box;border-collapse:collapse"><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,200,28 TD2,2,92,25 TD93,2,105,25');

check('min-width-rtl-caption',
	measure('<div style="width:600px"><table style="min-width:50%;direction:rtl"><caption>' + I(20) + '</caption><tr><td>' + I(60) + '<td>' + I(30) + ' ' + I(30) + '</table></div>'),
	'TABLE0,0,316,62 CAPTION0,0,316,20 TD170,30,136,22 TD10,30,158,22');

/* Explicit-width table must not expand to td pixel width (lower bound is content min-width). */
check('explicit-width-200-td-300',
	measure('<div style="width:600px"><table style="width:200px"><tr><td style="width:300px">' + I(20) + ' ' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,0,216,42 TD10,10,162,22 TD174,10,32,22');

check('explicit-width-100-td-80',
	measure('<div style="width:600px"><table style="width:100px"><tr><td style="width:80px">' + I(20) + ' ' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,0,116,42 TD10,10,62,22 TD74,10,32,22');

check('explicit-width-100-td-300',
	measure('<div style="width:600px"><table style="width:100px"><tr><td style="width:300px">' + I(20) + ' ' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,0,116,42 TD10,10,62,22 TD74,10,32,22');

check('explicit-width-100-td-border-box',
	measure('<div style="width:600px"><table style="width:100px"><tr><td style="width:80px;box-sizing:border-box;padding:10px">' + I(20) + ' ' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,0,116,80 TD10,10,62,60 TD74,10,32,60');

check('explicit-width-100-td-min-width-120',
	measure('<div style="width:600px"><table style="width:100px"><tr><td style="min-width:120px">' + I(20) + ' ' + I(20) + '<td>' + I(30) + '</table></div>'),
	'TABLE0,0,176,42 TD10,10,122,22 TD134,10,32,22');

/* Between the least and the preferred: the columns with a width of their own are served before the others. */
check('fixed-column-before-auto',
	measure('<div style="width:600px"><table style="width:200px"><tr><td style="width:100px">' + I(20) + '<td>' + I(60) + ' ' + I(60) + ' ' + I(60) + '</table></div>'),
	'TABLE0,0,216,82 TD10,10,102,62 TD114,10,92,62');

check('fixed-column-short-of-width',
	measure('<div style="width:600px"><table style="width:200px"><tr><td style="width:180px">' + I(20) + '<td>' + I(60) + ' ' + I(60) + '</table></div>'),
	'TABLE0,0,216,62 TD10,10,132,42 TD144,10,62,42');

check('fixed-columns-and-percentage',
	measure('<div style="width:600px"><table style="width:300px"><tr><td style="width:90px">' + I(20) + '<td style="width:25%">' + I(20) + '<td>' + I(60) + ' ' + I(60) + ' ' + I(60) + '</table></div>'),
	'TABLE0,0,316,82 TD10,10,92,62 TD104,10,73,62 TD179,10,127,62');

/* Nested table and flex/grid containers. */
check('nested-inner-min-width',
	measure('<div style="width:600px"><table><tr><td><table style="min-width:220px"><tr><td>' + I(40) + '<td>' + I(40) + '</table></td><td>' + I(30) + '</td></tr></table></div>'),
	'TABLE0,0,292,64 TD10,10,238,44 TABLE11,11,236,42 TD21,21,107,22 TD130,21,107,22 TD250,10,32,44');

check('flex-min-width-table',
	measure('<div style="display:flex;width:600px"><table style="min-width:250px"><tr><td>' + I(50) + '<td>' + I(40) + '</table><div style="flex:1">x</div></div>'),
	'TABLE0,0,266,42 TD10,10,135,22 TD147,10,109,22');

check('grid-min-width-table',
	measure('<div style="display:grid;grid-template-columns:auto 1fr;width:600px"><table style="min-width:240px"><tr><td>' + I(50) + '<td>' + I(40) + '</table><div>x</div></div>'),
	'TABLE0,0,256,42 TD10,10,129,22 TD141,10,105,22');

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
