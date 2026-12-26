#!/bin/sh
# Checks CSS zoom calc() validation and evaluation: mixed length+percentage
# rejected, length/length ratio accepted and evaluated, negative calc()
# clamped to 1 while bare negative stays invalid (CSS Values 4 sections 10.5,
# 10.9; CSS Viewport).
# Last line: browser-zoom-calc-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-zoom-calc-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-zoom-calc}
name=browser-zoom-calc-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>zoom calc</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

var cases = [
	['max(0.5, 2)', 'calc(2)', '2', true],
	['calc(50% + 1em)', '', '1', false],
	['calc(50% + 1)', '', '1', false],
	['calc(50%)', 'calc(50%)', '0.5', true],
	['calc(1 + 1)', 'calc(2)', '2', true],
	['calc(1px)', '', '1', false],
	['calc(1em / 1px)', 'calc(1em / 1px)', '16', true],
	['min(50%, 1)', '', '1', false],
	['-1', '', '1', false],
	['calc(-1)', 'calc(-1)', '1', true],
	['0', '0', '1', true],
	['calc(0)', 'calc(0)', '1', true],
	['normal', 'normal', '1', true],
	['reset', '', '1', false],
	['calc(100% * 2)', 'calc(200%)', '2', true]
];
for (var i = 0; i < cases.length; i++) {
	var e = document.createElement('p');
	document.body.append(e);
	e.style.zoom = cases[i][0];
	var got = e.style.zoom + ' | ' + getComputedStyle(e).zoom + ' | ' + CSS.supports('zoom', cases[i][0]);
	var want = cases[i][1] + ' | ' + cases[i][2] + ' | ' + cases[i][3];
	check(cases[i][0], got, want);
}

/* A length over a length is a number: no length property takes it, alone or in a max() with a length. */
check('width ratio', CSS.supports('width', 'calc(1em / 1px)'), false);
check('width max of a ratio', CSS.supports('width', 'max(1em / 1px, 2px)'), false);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
