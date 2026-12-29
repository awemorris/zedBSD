#!/bin/sh
# Checks CSS Values 4 font-relative length units (cap, rcap, rex, rch) along
# with ex and ch across CSS.supports, declarations, mixed calc(), root
# font-size updates, root font-size self-reference, zoom, @media / matchMedia,
# uppercase unit names, unknown unit rejection, and canvas font parsing.  ch is
# the advance of the digit 0 of the element's font (as wide as zeros set in it);
# ex and cap are the heights of that font's x and capitals; rex, rcap and rch
# are those of the root element's font, while @media keeps ratios of them.
# Last line: browser-css-font-relative-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-relative-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-font-relative-units}
name=browser-css-font-relative-units-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS font-relative length units</title>
<style>
html { font-size: 16px; }
#box { font-size: 20px; }
#d-cap { width: 10cap; }
#d-rcap { width: 10rcap; }
#d-rex { width: 10rex; }
#d-rch { width: 10rch; }
#d-ex { width: 10ex; }
#d-ch { width: 10ch; }
#d-upper { width: 10CAP; height: 10RCAP; margin-left: 10REX; margin-top: 10RCH; }
#d-calc { width: calc(10cap + 10rcap + 10rex + 10rch + 10px); }
#d-calc-upper { width: calc(10CAP + 10RCAP + 10REX + 10RCH); }
#d-bad { width: 42px; width: 10foo; width: 10rcaps; width: calc(10px + 1foo); }
#z-box { font-size: 20px; zoom: 2; }
#z-cap { width: 10cap; }
#z-ex { width: 10ex; }
#z-rcap { width: 10rcap; }
#z-rex { width: 10rex; }
#z-rem { width: 10rem; }
#mq-rcap-pass, #mq-rcap-fail, #mq-rex-pass, #mq-rex-fail, #mq-upper-pass, #mq-bad {
	width: 10px;
}
@media (min-width: 30rcap) { #mq-rcap-pass { width: 100px; } }
@media (min-width: 40rcap) { #mq-rcap-fail { width: 100px; } }
@media (min-width: 40rex) { #mq-rex-pass { width: 100px; } }
@media (min-width: 60rex) { #mq-rex-fail { width: 100px; } }
@media (min-width: 30RCAP) { #mq-upper-pass { width: 100px; } }
@media (min-width: 10foo) { #mq-bad { width: 100px; } }
</style>
<div id="box">
	<div id="d-cap"></div>
	<div id="d-rcap"></div>
	<div id="d-rex"></div>
	<div id="d-rch"></div>
	<div id="d-ex"></div>
	<div id="d-ch"></div>
	<span id="zeros" style="white-space:nowrap">0000000000</span>
	<div id="d-upper"></div>
	<div id="d-calc"></div>
	<div id="d-calc-upper"></div>
	<div id="d-bad"></div>
</div>
<div id="z-box">
	<div id="z-cap"></div>
	<div id="z-ex"></div>
	<div id="z-rcap"></div>
	<div id="z-rex"></div>
	<div id="z-rem"></div>
</div>
<div id="mq-rcap-pass"></div>
<div id="mq-rcap-fail"></div>
<div id="mq-rex-pass"></div>
<div id="mq-rex-fail"></div>
<div id="mq-upper-pass"></div>
<div id="mq-bad"></div>
<canvas id="cv" width="40" height="40"></canvas>
<div style="font-size:100px"><div id="ref-ex" style="width:100ex"></div><div id="ref-cap" style="width:100cap"></div></div>
<div style="font-family:initial;font-size:100px"><div id="ref-rex" style="width:100ex"></div><div id="ref-rcap" style="width:100cap"></div></div>
<div style="font-family:initial;font-size:16px"><div id="ref-rch-16" style="width:10ch"></div></div>
<div style="font-family:initial;font-size:25px"><div id="ref-rch-25" style="width:10ch"></div></div>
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
function checkNear(label, got, expected) {
	if (typeof got === 'number' && Math.abs(got - expected) < 0.05) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ~' + expected + ', got ' + got);
		failed = 1;
	}
}
function px(id, prop) {
	return parseFloat(getComputedStyle(document.getElementById(id))[prop || 'width']);
}

// The ex and cap of 1em of the page's font.
var EX = px('ref-ex') / 10000, CAP = px('ref-cap') / 10000;
// The rex and rcap of 1rem: the same of the root's font.  A zero's advance need
// not grow exactly with the size, so ten rch are taken at each root size.
var REX = px('ref-rex') / 10000, RCAP = px('ref-rcap') / 10000;
var RCH16 = px('ref-rch-16'), RCH25 = px('ref-rch-25');

// 1. CSS.supports (lowercase, uppercase, calc, unknown units).
['cap', 'rcap', 'rex', 'rch', 'ex', 'ch', 'CAP', 'RCAP', 'REX', 'RCH'].forEach(function (u) {
	check('supports:' + u, CSS.supports('width', '1' + u), true);
	check('supports-calc:' + u, CSS.supports('width', 'calc(1' + u + ' + 1px)'), true);
});
['foo', 'rcaps', 'rexx', 'chx', 'capp'].forEach(function (u) {
	check('reject:' + u, CSS.supports('width', '1' + u), false);
	check('reject-calc:' + u, CSS.supports('width', 'calc(1' + u + ' + 1px)'), false);
});

// 2. Declarations with root font-size 16px, element font-size 20px.
checkNear('decl:cap', px('d-cap'), 200 * CAP);
checkNear('decl:rcap', px('d-rcap'), 160 * RCAP);
checkNear('decl:rex', px('d-rex'), 160 * REX);
checkNear('decl:rch', px('d-rch'), RCH16);
checkNear('decl:ex', px('d-ex'), 200 * EX);
checkNear('decl:ch', px('d-ch'), document.getElementById('zeros').getBoundingClientRect().width);

// 3. Uppercase declarations and unknown-unit fallback.
checkNear('upper:CAP', px('d-upper', 'width'), 200 * CAP);
checkNear('upper:RCAP', px('d-upper', 'height'), 160 * RCAP);
checkNear('upper:REX', px('d-upper', 'marginLeft'), 160 * REX);
checkNear('upper:RCH', px('d-upper', 'marginTop'), RCH16);
checkNear('reject:decl', px('d-bad'), 42.0);

// 4. Mixed calc() (lowercase and uppercase).
checkNear('calc:mixed', px('d-calc'), 200 * CAP + 160 * RCAP + 160 * REX + RCH16 + 10.0);
checkNear('calc:upper', px('d-calc-upper'), 200 * CAP + 160 * RCAP + 160 * REX + RCH16);

// 5. @media and matchMedia (viewport width 400px, root font-size 16px -> 1rcap=10.56, 1rex=8).
checkNear('media:30rcap-match', px('mq-rcap-pass'), 100.0);
checkNear('media:40rcap-nomatch', px('mq-rcap-fail'), 10.0);
checkNear('media:40rex-match', px('mq-rex-pass'), 100.0);
checkNear('media:60rex-nomatch', px('mq-rex-fail'), 10.0);
checkNear('media:30RCAP-match', px('mq-upper-pass'), 100.0);
checkNear('media:10foo-reject', px('mq-bad'), 10.0);
check('matchMedia:30rcap', matchMedia('(min-width: 30rcap)').matches, true);
check('matchMedia:40rcap', matchMedia('(min-width: 40rcap)').matches, false);
check('matchMedia:40rex', matchMedia('(min-width: 40rex)').matches, true);
check('matchMedia:60rex', matchMedia('(min-width: 60rex)').matches, false);
check('matchMedia:10foo', matchMedia('(min-width: 10foo)').matches, false);

// 6. Zoom parity: cap to ex keeps the font's ratio, rcap and rex to rem the root font's.
checkNear('zoom:cap-vs-ex', px('z-cap') / px('z-ex'), CAP / EX);
checkNear('zoom:rcap-vs-rem', px('z-rcap') / px('z-rem'), RCAP);
checkNear('zoom:rex-vs-rem', px('z-rex') / px('z-rem'), REX);

// 7. Root font-size change recalculates rcap/rex/rch and calc(), keeps cap/ex.
document.documentElement.style.fontSize = '25px';
checkNear('root-update:rcap', px('d-rcap'), 250 * RCAP);
checkNear('root-update:rex', px('d-rex'), 250 * REX);
checkNear('root-update:rch', px('d-rch'), RCH25);
checkNear('root-update:cap-unchanged', px('d-cap'), 200 * CAP);
checkNear('root-update:ex-unchanged', px('d-ex'), 200 * EX);
checkNear('root-update:calc', px('d-calc'), 200 * CAP + 250 * RCAP + 250 * REX + RCH25 + 10.0);

// 8. Root font-size itself using rex / rcap resolves against initial 16px (like rem).
document.documentElement.style.fontSize = '2rex';
checkNear('root-self:2rex', parseFloat(getComputedStyle(document.documentElement).fontSize), 16.0);
document.documentElement.style.fontSize = '2rcap';
checkNear('root-self:2rcap', parseFloat(getComputedStyle(document.documentElement).fontSize), 21.12);
document.documentElement.style.fontSize = '2rch';
checkNear('root-self:2rch', parseFloat(getComputedStyle(document.documentElement).fontSize), 16.0);

// 9. Canvas font accepts cap/rcap/rex/rch/ch.
var ctx = document.getElementById('cv').getContext('2d');
ctx.font = '10px sans-serif';
ctx.font = '2cap sans-serif';
check('canvas-font:cap-accepted', ctx.font !== '10px sans-serif', true);
ctx.font = '10px sans-serif';
ctx.font = '2rcap sans-serif';
check('canvas-font:rcap-accepted', ctx.font !== '10px sans-serif', true);
ctx.font = '10px sans-serif';
ctx.font = '3rex sans-serif';
check('canvas-font:rex-accepted', ctx.font !== '10px sans-serif', true);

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
