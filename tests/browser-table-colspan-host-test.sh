#!/bin/sh
# Checks proportional column width distribution for colspan cells (CSS Tables 3
# sections 4.1.2 and 4.1.3), verifies non-colspan tables are unchanged, and
# checks post-render dynamic colspan/width updates.
# Last line: browser-table-colspan-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-colspan-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-colspan}
name=browser-table-colspan-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table colspan</title>
<style>*{font:16px/20px monospace;letter-spacing:0}body{width:900px;margin:0}</style>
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
function measure(html) {
	w.innerHTML = html;
	var out = [];
	w.querySelectorAll('table,td,th').forEach(function(e) {
		var r = e.getBoundingClientRect();
		out.push(e.tagName + [r.left, r.top, r.width, r.height].map(Math.round));
	});
	return out.join(' ');
}

/* Spanning cell min-content absorbed by min-to-max slack before widening col0. */
check('colspan-slack-auto',
	measure('<table><tr><th><b style="display:inline-block;width:80px;height:9px"></b><td><b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b><tr><td colspan=2><b style="display:inline-block;width:180px;height:9px"></b></table>'),
	'TABLE0,0,317,50 TH2,2,82,22 TD86,2,229,22 TD2,26,313,22');

check('colspan-slack-300',
	measure('<table style="width:300px"><tr><th><b style="display:inline-block;width:80px;height:9px"></b><td><b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b> <b style="display:inline-block;width:20px;height:9px"></b><tr><td colspan=2><b style="display:inline-block;width:180px;height:9px"></b></table>'),
	'TABLE0,0,300,70 TH2,2,82,42 TD86,2,212,42 TD2,46,296,22');

/* Proportional distribution to auto columns by max-content width. */
check('colspan-prop-auto',
	measure('<table><tr><td><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:60px;height:9px"></b><tr><td colspan=2><b style="display:inline-block;width:250px;height:9px"></b></table>'),
	'TABLE0,0,256,50 TD2,2,85,22 TD89,2,165,22 TD2,26,252,22');

/* Fixed column stays fixed while auto column takes excess. */
check('colspan-fixed-auto',
	measure('<table><tr><td width=50><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:60px;height:9px"></b><tr><td colspan=2><b style="display:inline-block;width:250px;height:9px"></b></table>'),
	'TABLE0,0,256,50 TD2,2,52,22 TD56,2,198,22 TD2,26,252,22');

/* Percentage column + auto columns spanned by colspan=3. */
check('colspan-pct-auto',
	measure('<table><tr><td width="20%"><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:60px;height:9px"></b><td><b style="display:inline-block;width:10px;height:9px"></b><tr><td colspan=3><b style="display:inline-block;width:250px;height:9px"></b></table>'),
	'TABLE0,0,256,50 TD2,2,50,22 TD54,2,166,22 TD222,2,32,22 TD2,26,252,22');

/* Overlapping colspans. */
check('colspan-overlap',
	measure('<table><tr><td><b style="display:inline-block;width:10px;height:9px"></b><td><b style="display:inline-block;width:20px;height:9px"></b><td><b style="display:inline-block;width:30px;height:9px"></b><tr><td colspan=2><b style="display:inline-block;width:200px;height:9px"></b><td><b style="display:inline-block;width:5px;height:9px"></b><tr><td><b style="display:inline-block;width:7px;height:9px"></b><td colspan=2><b style="display:inline-block;width:150px;height:9px"></b></table>'),
	'TABLE0,0,240,74 TD2,2,71,22 TD75,2,129,22 TD206,2,32,22 TD2,26,202,22 TD206,26,32,22 TD2,50,71,22 TD75,50,163,22');

/* Spanning cell with width=200 and min-width:200px. */
check('colspan-width-200',
	measure('<table><tr><td colspan=2 width=200><b style="display:inline-block;width:20px;height:9px"></b><tr><td><b style="display:inline-block;width:10px;height:9px"></b><td><b style="display:inline-block;width:30px;height:9px"></b></table>'),
	'TABLE0,0,206,50 TD2,2,202,22 TD2,26,55,22 TD59,26,145,22');

check('colspan-min-width-200',
	measure('<table><tr><td colspan=2 style="min-width:200px"><b style="display:inline-block;width:20px;height:9px"></b><tr><td><b style="display:inline-block;width:10px;height:9px"></b><td><b style="display:inline-block;width:30px;height:9px"></b></table>'),
	'TABLE0,0,206,50 TD2,2,202,22 TD2,26,55,22 TD59,26,145,22');

/* Spanning cell with percentage width. */
check('colspan-pct-50',
	measure('<table style="width:300px"><tr><td colspan=2 width="50%"><b style="display:inline-block;width:20px;height:9px"></b><td><b style="display:inline-block;width:10px;height:9px"></b><tr><td><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:10px;height:9px"></b><td><b style="display:inline-block;width:40px;height:9px"></b></table>'),
	'TABLE0,0,300,50 TD2,2,148,22 TD152,2,146,22 TD2,26,106,22 TD110,26,40,22 TD152,26,146,22');

/* Empty column spanned with content column. */
check('colspan-empty-col',
	measure('<table><tr><td><b style="display:inline-block;width:10px;height:9px"></b><td><tr><td colspan=2><b style="display:inline-block;width:100px;height:9px"></b></table>'),
	'TABLE0,0,106,50 TD2,2,86,22 TD90,2,14,22 TD2,26,102,22');

/* Non-colspan tables: must remain unchanged. */
check('non-colspan-auto',
	measure('<table><tr><td><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,100,26 TD2,2,32,22 TD36,2,62,22');

check('non-colspan-300',
	measure('<table style="width:300px"><tr><td><b style="display:inline-block;width:30px;height:9px"></b><td><b style="display:inline-block;width:60px;height:9px"></b></table>'),
	'TABLE0,0,300,26 TD2,2,100,22 TD104,2,194,22');

check('non-colspan-fixed-pct',
	measure('<table style="width:400px"><tr><td width=80><b style="display:inline-block;width:20px;height:9px"></b><td width="30%"><b style="display:inline-block;width:20px;height:9px"></b><td><b style="display:inline-block;width:40px;height:9px"></b></table>'),
	'TABLE0,0,400,26 TD2,2,82,22 TD86,2,118,22 TD206,2,192,22');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table colspan dynamic</title>
<style>*{font:16px/20px monospace;letter-spacing:0}body{width:900px;margin:0}</style>
<body>
<table>
	<tr>
		<td id="c0"><b style="display:inline-block;width:30px;height:9px"></b></td>
		<td id="c1"><b style="display:inline-block;width:60px;height:9px"></b></td>
	</tr>
	<tr>
		<td id="sp" colspan="2"><b style="display:inline-block;width:20px;height:9px"></b></td>
	</tr>
</table>
<script>
requestAnimationFrame(function() {
	requestAnimationFrame(function() {
		var sp = document.getElementById('sp');
		sp.style.minWidth = '250px';
		requestAnimationFrame(function() {
			var r0 = Math.round(document.getElementById('c0').getBoundingClientRect().width);
			var r1 = Math.round(document.getElementById('c1').getBoundingClientRect().width);
			if (r0 === 85 && r1 === 165) {
				console.log('PASS dynamic-min-width');
				console.log('DONE PASS');
			} else {
				console.log('FAIL dynamic-min-width: got ' + r0 + ',' + r1 + ', want 85,165');
				console.log('DONE FAIL');
			}
		});
	});
});
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=600 "$work/static.html" > "$work/static.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/static.out"
if ! grep -q '^DONE PASS$' "$work/static.out"; then
	echo "$name: FAIL"
	exit 1
fi

timeout 60 "$browser" --run --settle-ms=300 --width=900 --height=600 "$work/dynamic.html" > "$work/dynamic.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/dynamic.out"
if ! grep -q '^DONE PASS$' "$work/dynamic.out"; then
	echo "$name: FAIL"
	exit 1
fi

echo "$name: PASS"
exit 0
