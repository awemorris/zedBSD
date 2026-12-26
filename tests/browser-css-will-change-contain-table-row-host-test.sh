#!/bin/sh
# Checks that will-change: contain establishes a fixed-position containing
# block on a regular block box, but does not on a table row (tr) where
# layout/paint containment does not apply.
# Last line: browser-css-will-change-contain-table-row-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-will-change-contain-table-row-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-will-change-contain-table-row}
name=browser-css-will-change-contain-table-row-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS will-change: contain on table row vs block</title>
<body style="margin: 0">
<table style="margin-top: 50px; border-collapse: collapse">
	<tr id="tr" style="will-change: contain">
		<td><div id="f-tr" style="position: fixed; top: 0; left: 0; width: 10px; height: 10px"></div></td>
	</tr>
</table>
<div id="blk" style="margin-top: 40px; will-change: contain">
	<div id="f-blk" style="position: fixed; top: 0; left: 0; width: 10px; height: 10px"></div>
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

var fTrTop = Math.round(document.getElementById('f-tr').getBoundingClientRect().top);
var trTop = Math.round(document.getElementById('tr').getBoundingClientRect().top);
var fBlkTop = Math.round(document.getElementById('f-blk').getBoundingClientRect().top);
var blkTop = Math.round(document.getElementById('blk').getBoundingClientRect().top);

check('tr:fixed-not-contained', fTrTop, 0);
check('tr:below-top', trTop >= 50, true);
check('block:fixed-contained', fBlkTop, blkTop);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
