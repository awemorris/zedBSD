#!/bin/sh
# Checks device-pixel snapping of border-width, outline-width, and
# column-rule-width under zoom=1 and non-unit zoom, inheritance, dynamic zoom
# updates, and animations (CSS Backgrounds 3 section 3.3; CSS Values 4).
# Last line: browser-border-width-snap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-border-width-snap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-border-width-snap.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-border-width-snap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>border width snap</title>
<style>body{margin:0;font:16px/20px monospace}</style>
<body>
<div id="o"></div>
<script>
var o = document.getElementById('o');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function checkNum(label, got, want) {
	if (Math.abs(got - want) <= 0.1) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
		failed = 1;
	}
}

/* Target cases: zoom 1.5 with 1px, subpixel, fractional, keywords, column-rule, inherit, animation. */
o.innerHTML = '<div id="t" style="zoom:1.5;border:1px solid;outline:1px solid;width:40px;height:20px"></div>';
var c = getComputedStyle(document.getElementById('t'));
check('zoom 1.5 1px border', c.borderTopWidth, '0.666667px');
check('zoom 1.5 1px outline', c.outlineWidth, '0.666667px');
checkNum('zoom 1.5 1px rect width', document.getElementById('t').getBoundingClientRect().width, 62);

o.innerHTML = '<div id="t" style="border:0.4px solid;outline:1.9px solid"></div>';
c = getComputedStyle(document.getElementById('t'));
check('zoom 1 0.4px snaps to 1px', c.borderTopWidth, '1px');
check('zoom 1 1.9px floors to 1px', c.outlineWidth, '1px');

o.innerHTML = '<div id="t" style="border:2.5px solid"></div>';
check('zoom 1 2.5px floors to 2px', getComputedStyle(document.getElementById('t')).borderTopWidth, '2px');

o.innerHTML = '<div id="t" style="zoom:1.5;border:medium solid;outline:thick solid"></div>';
c = getComputedStyle(document.getElementById('t'));
check('zoom 1.5 medium', c.borderTopWidth, '2.66667px');
check('zoom 1.5 thick', c.outlineWidth, '4.66667px');

o.innerHTML = '<div id="t" style="zoom:1.5;column-rule:1px solid;columns:2;width:100px">a</div>';
check('zoom 1.5 column-rule', getComputedStyle(document.getElementById('t')).columnRuleWidth, '0.666667px');

o.innerHTML = '<div style="border:1px solid"><div id="t" style="zoom:1.5;border:inherit;width:40px;height:20px"></div></div>';
check('border inherit with zoom 1.5', getComputedStyle(document.getElementById('t')).borderTopWidth, '0.666667px');

o.innerHTML = '<style>@keyframes kb{from{border-top-width:0px;outline-width:0px}to{border-top-width:3px;outline-width:3px}}</style><div id="t" style="border:0 solid;outline:0 solid;animation:kb 1s linear paused both"></div>';
var e = document.getElementById('t');
var animGot = ['-0.1s', '-0.25s', '-0.5s', '-0.75s'].map(function(x) {
	e.style.animationDelay = x;
	var cs = getComputedStyle(e);
	return cs.borderTopWidth + ' ' + cs.outlineWidth;
}).join(' | ');
check('animation snap', animGot, '1px 1px | 1px 1px | 1px 1px | 2px 2px');

/* Negative/non-target case 1: zoom 2 with 1px stays 1px. */
o.innerHTML = '<div id="t" style="zoom:2;border:1px solid;outline:1px solid"></div>';
c = getComputedStyle(document.getElementById('t'));
check('zoom 2 1px unchanged', c.borderTopWidth + ' ' + c.outlineWidth, '1px 1px');

/* Negative/non-target case 2: 3px and 5px at zoom 1 stay unchanged. */
o.innerHTML = '<div id="t" style="border:3px solid;outline:5px solid"></div>';
c = getComputedStyle(document.getElementById('t'));
check('zoom 1 3px 5px unchanged', c.borderTopWidth + ' ' + c.outlineWidth, '3px 5px');

/* Negative/non-target case 3: border: 0 stays 0px (not snapped to 1px). */
o.innerHTML = '<div id="t" style="zoom:1.5;border:0 solid;outline:0 solid"></div>';
c = getComputedStyle(document.getElementById('t'));
check('zero width stays 0px', c.borderTopWidth + ' ' + c.outlineWidth, '0px 0px');

/* Negative/non-target case 4: border-style: none stays 0px. */
o.innerHTML = '<div id="t" style="zoom:1.5;border:1px none;outline:1px none"></div>';
c = getComputedStyle(document.getElementById('t'));
check('border-style none stays 0px', c.borderTopWidth + ' ' + c.outlineWidth, '0px 0.666667px');

/* Negative/non-target case 5: dynamic script zoom 1 -> 1.5 -> 1 updates and restores. */
o.innerHTML = '<div id="t" style="border:1px solid;width:40px;height:20px"></div>';
e = document.getElementById('t');
var z1 = getComputedStyle(e).borderTopWidth;
e.style.zoom = '1.5';
var z15 = getComputedStyle(e).borderTopWidth;
e.style.zoom = '1';
var zback = getComputedStyle(e).borderTopWidth;
check('script zoom 1 -> 1.5 -> 1', z1 + ' ' + z15 + ' ' + zback, '1px 0.666667px 1px');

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
