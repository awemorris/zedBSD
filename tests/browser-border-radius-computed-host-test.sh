#!/bin/sh
# Checks the border-radius shorthand a computed style reports: the four
# corners in their shortest form, and the vertical radii after a slash.
# Last line: browser-border-radius-computed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-border-radius-computed-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-border-radius-computed}
name=browser-border-radius-computed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d></div>
<script>
var d = document.getElementById('d'), bad = 0;
[
	['', '0px'],
	['5px', '5px'],
	['1px 2px', '1px 2px'],
	['1px 2px 3px', '1px 2px 3px'],
	['1px 2px 3px 4px', '1px 2px 3px 4px'],
	['1px 2px 1px 2px', '1px 2px'],
	['50%', '50%'],
	['10px / 20px', '10px / 20px'],
	['1px 2px / 3px', '1px 2px / 3px'],
	['1px 2px 3px 4px / 5px 6px', '1px 2px 3px 4px / 5px 6px'],
	['calc(50% - 5px)', 'calc(50% - 5px)']
].forEach(function (c) {
	d.style.cssText = c[0] ? 'border-radius:' + c[0] : '';
	var cs = getComputedStyle(d);
	if (cs.borderRadius !== c[1] || cs.getPropertyValue('border-radius') !== c[1]) {
		bad++;
		console.log('BAD', c[0], '[' + cs.borderRadius + ']', 'wanted', c[1]);
	}
});
d.style.cssText = 'border-top-left-radius:3px 4px';
if (getComputedStyle(d).borderRadius !== '3px 0px 0px / 4px 0px 0px') {
	bad++;
	console.log('BAD corner', getComputedStyle(d).borderRadius);
}
console.log('RESULT bad=' + bad);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1
grep 'BAD' "$work/test.out"
if grep -q 'RESULT bad=0' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
