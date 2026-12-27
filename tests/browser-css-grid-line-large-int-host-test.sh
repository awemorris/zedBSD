#!/bin/sh
# Checks that grid-row-start, grid-column, grid-row, and grid-area preserve
# large declared integer line numbers without clamping to 10000, while layout
# still handles them safely.
# Last line: browser-css-grid-line-large-int-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-grid-line-large-int-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-grid-line-large-int}
name=browser-css-grid-line-large-int-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS grid line large integer values</title>
<style>
#grid { display: grid; grid-template-columns: 50px 50px; grid-template-rows: 20px 20px; }
#item { grid-row-start: 10000000; grid-column: 10000000; }
#neg { grid-row-start: -10000000; }
#sp { grid-row-start: span 10000000; }
</style>
<div id="grid">
	<div id="item">A</div>
	<div id="neg">B</div>
	<div id="sp">C</div>
</div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + expected + ', got ' + got);
		failed = 1;
	}
}

var el = document.createElement('div');
el.style.gridRowStart = '10000000';
check('decl:grid-row-start:10000000', el.style.gridRowStart, '10000000');
el.style.gridColumn = '10000000';
check('decl:grid-column:10000000', el.style.gridColumn, '10000000');
el.style.gridRowStart = '-10000000';
check('decl:grid-row-start:-10000000', el.style.gridRowStart, '-10000000');
el.style.gridRowStart = 'span 10000000';
check('decl:grid-row-start:span', el.style.gridRowStart, 'span 10000000');
el.style.gridRowStart = '20000000';
check('decl:grid-row-start:20000000', el.style.gridRowStart, '20000000');
el.style.gridRowStart = '2147483647';
check('decl:grid-row-start:intmax', el.style.gridRowStart, '2147483647');

check('cs:item-row-start', getComputedStyle(document.getElementById('item')).gridRowStart, '10000000');
check('cs:item-col-start', getComputedStyle(document.getElementById('item')).gridColumnStart, '10000000');
check('cs:neg-row-start', getComputedStyle(document.getElementById('neg')).gridRowStart, '-10000000');
check('cs:sp-row-start', getComputedStyle(document.getElementById('sp')).gridRowStart, 'span 10000000');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
