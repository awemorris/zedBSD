#!/bin/sh
# Checks that large column-count integer values clamp to 65535 at computed
# value time without overflowing to auto, while preserving declared values.
# Last line: browser-css-column-count-limit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-column-count-limit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-column-count-limit}
name=browser-css-column-count-limit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS column-count upper bound</title>
<div id="d1" style="column-count: 10000000"></div>
<div id="d2" style="column-count: 2147483647"></div>
<div id="d3" style="column-count: 4"></div>
<div id="d4" style="column-count: auto"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}

check('spec:10000000', d1.style.columnCount, '10000000');
check('comp:10000000', getComputedStyle(d1).columnCount, '65535');
check('comp:2147483647', getComputedStyle(d2).columnCount, '65535');
check('comp:4', getComputedStyle(d3).columnCount, '4');
check('comp:auto', getComputedStyle(d4).columnCount, 'auto');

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
