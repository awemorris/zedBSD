#!/bin/sh
# Checks narrow-table percentage column distribution: single and multiple
# percentage columns, cumulative percentages exceeding 100%, mixed percentage/
# pixel/auto columns, border-spacing, colspan percentages, and percentage-only
# tables (CSS Tables 3 section 4.4).
# Last line: browser-table-percent-narrow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-percent-narrow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-percent-narrow}
name=browser-table-percent-narrow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table narrow percentage columns</title>
<style>*{font:16px/20px monospace;box-sizing:content-box}body{width:900px;margin:0}table{border-spacing:0}td{padding:0}</style>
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

/* Single percentage column bounded between its own minimum and what other columns leave. */
check('single-pct-partial',
	measure('<table style="width:200px"><tr><td style="width:50%">' + I(20) + '<td>' + I(140) + '</table>'),
	'TABLE0,200 TD0,60 TD60,140');

check('single-pct-exact-minimum',
	measure('<table style="width:200px"><tr><td style="width:50%">' + I(20) + '<td>' + I(180) + '</table>'),
	'TABLE0,200 TD0,20 TD20,180');

check('single-pct-narrower-than-minimums',
	measure('<table style="width:100px"><tr><td style="width:50%">' + I(40) + '<td>' + I(120) + '</table>'),
	'TABLE0,160 TD0,40 TD40,120');

check('zero-width-table-over-100-pct',
	measure('<table style="width:0px;border-spacing:7px 1px"><tr><td style="padding:1px"><td style="width:130%;padding:1px">' + I(10) + ' ' + I(10) + '<td style="width:90px;padding:1px">' + I(40) + '</table>'),
	'TABLE0,84 TD7,2 TD16,12 TD35,42');

/* Multiple percentage columns: growth above each column's minimum is scaled proportionally to (target - min). */
check('two-pct-equal-minimums',
	measure('<table style="width:200px"><tr><td style="width:30%">' + I(20) + '<td style="width:50%">' + I(20) + '<td>' + I(120) + '</table>'),
	'TABLE0,200 TD0,33 TD33,47 TD80,120');

check('two-pct-unequal-minimums',
	measure('<table style="width:200px"><tr><td style="width:30%">' + I(50) + '<td style="width:50%">' + I(10) + '<td>' + I(100) + '</table>'),
	'TABLE0,200 TD0,54 TD54,46 TD100,100');

check('two-pct-one-exceeds-target',
	measure('<table style="width:200px"><tr><td style="width:40%">' + I(100) + '<td style="width:40%">' + I(10) + '<td>' + I(50) + '</table>'),
	'TABLE0,200 TD0,100 TD100,50 TD150,50');

check('two-pct-wide-enough',
	measure('<table style="width:200px"><tr><td style="width:30%">' + I(50) + '<td style="width:50%">' + I(10) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,60 TD60,100 TD160,40');

/* Cumulative percentages exceeding 100% are capped left to right. */
check('sum-over-100-60-60',
	measure('<table style="width:200px"><tr><td style="width:60%">' + I(10) + '<td style="width:60%">' + I(10) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,108 TD108,72 TD180,20');

check('sum-over-100-80-60',
	measure('<table style="width:200px"><tr><td style="width:80%">' + I(10) + '<td style="width:60%">' + I(10) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,143 TD143,37 TD180,20');

check('sum-over-100-130-40',
	measure('<table style="width:200px"><tr><td style="width:130%">' + I(10) + '<td style="width:40%">' + I(10) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,170 TD170,10 TD180,20');

check('sum-over-100-three-pct-cols',
	measure('<table style="width:200px"><tr><td style="width:30%">' + I(10) + '<td style="width:50%">' + I(10) + '<td style="width:50%">' + I(10) + '<td>' + I(120) + '</table>'),
	'TABLE0,200 TD0,25 TD25,36 TD61,19 TD80,120');

/* Percentage-only tables. */
check('pct-only-80-60',
	measure('<table style="width:200px"><tr><td style="width:80%">' + I(10) + '<td style="width:60%">' + I(10) + '</table>'),
	'TABLE0,200 TD0,160 TD160,40');

check('pct-only-130-40',
	measure('<table style="width:200px"><tr><td style="width:130%">' + I(10) + '<td style="width:40%">' + I(10) + '</table>'),
	'TABLE0,200 TD0,190 TD190,10');

check('pct-only-one-exceeds-target',
	measure('<table style="width:150px"><tr><td style="width:40%">' + I(100) + '<td style="width:40%">' + I(10) + '</table>'),
	'TABLE0,150 TD0,100 TD100,50');

check('pct-only-under-100',
	measure('<table style="width:200px"><tr><td style="width:30%">' + I(20) + '<td style="width:30%">' + I(20) + '</table>'),
	'TABLE0,200 TD0,100 TD100,100');

/* Mixed percentage, pixel, and auto columns: percentage first, then pixel, then auto. */
check('mixed-pct-px-auto-tight',
	measure('<table style="width:200px"><tr><td style="width:50%">' + I(20) + '<td style="width:100px">' + I(20) + '<td>' + I(100) + ' ' + I(100) + '</table>'),
	'TABLE0,200 TD0,80 TD80,20 TD100,100');

check('mixed-pct-px-auto-medium',
	measure('<table style="width:200px"><tr><td style="width:40%">' + I(20) + '<td style="width:100px">' + I(20) + '<td>' + I(60) + ' ' + I(60) + '</table>'),
	'TABLE0,200 TD0,80 TD80,60 TD140,60');

check('mixed-pct-px-only-tight',
	measure('<table style="width:200px"><tr><td style="width:60%">' + I(20) + '<td style="width:150px">' + I(80) + '</table>'),
	'TABLE0,200 TD0,120 TD120,80');

/* Border-spacing and colspan percentages in narrow tables. */
check('two-pct-with-border-spacing',
	measure('<table style="width:200px;border-spacing:10px"><tr><td style="width:30%">' + I(20) + '<td style="width:50%">' + I(20) + '<td>' + I(100) + '</table>'),
	'TABLE0,200 TD10,26 TD46,34 TD90,100');

check('colspan-pct-narrow-equal',
	measure('<table style="width:200px"><tr><td colspan="2" style="width:80%">' + I(20) + '<td>' + I(120) + '<tr><td>' + I(20) + '<td>' + I(20) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,80 TD80,120 TD0,40 TD40,40 TD80,120');

check('colspan-pct-narrow-unbalanced',
	measure('<table style="width:200px"><tr><td colspan="2" style="width:80%">' + I(20) + '<td>' + I(120) + '<tr><td>' + I(10) + '<td>' + I(30) + '<td>' + I(20) + '</table>'),
	'TABLE0,200 TD0,80 TD80,120 TD0,20 TD20,60 TD80,120');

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
