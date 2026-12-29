#!/bin/sh
# Checks the lengths of the SVG 2 shapes from script: getTotalLength(),
# getPointAtLength() and pathLength of SVGGeometryElement.
# Last line: browser-svg-length-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-length-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-length}
name=browser-svg-length-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG lengths</title>
<body>
<svg id="svg" width="300" height="200">
<path id="p" d="M10 10H110V60" pathLength="50"/>
<circle id="c" cx="50" cy="50" r="20"/>
<rect id="rc" x="1" y="2" width="10" height="20"/>
<rect id="rr" width="40" height="20" rx="5"/>
<path id="cu" d="M0 0C0 100 100 100 100 0"/>
<path id="two" d="M0 0H10M50 50H70Z"/>
<line id="ln" x1="3" y1="4" x2="6" y2="8"/>
<polygon id="pg" points="0,0 10,0 10,10"/>
<ellipse id="el" rx="20" ry="10"/>
<polyline id="pl" points="0,0 10,0 10,10 5"/>
<path id="nod"/>
<path id="blank" d=""/>
<path id="nomove" d="L5 5"/>
<path id="one" d="M5 6"/>
<path id="half" d="M0 0H10 X"/>
<path id="zl" d="M0 0H10V10Zl5 0"/>
<circle id="c0" r="0"/>
<rect id="neg" width="-5" height="5"/>
<path id="hidden" style="display:none" d="M0 0H8"/>
<circle id="css" r="5" style="r: 30px"/>
<line id="pct" x2="50%"/>
<path id="big"/>
<g id="g"></g>
<text id="tx">a</text>
</svg>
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
function near(label, got, want, tolerance) {
	if (typeof got === 'number' && Math.abs(got - want) <= tolerance) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
		failed = 1;
	}
}
function el(id) { return document.getElementById(id); }
function length(label, e, want, tolerance) { near(label, e.getTotalLength(), want, tolerance || 0.01); }
function point(label, e, at, x, y, tolerance) {
	var p = e.getPointAtLength(at);
	near(label + '-x', p.x, x, tolerance || 0.01);
	near(label + '-y', p.y, y, tolerance || 0.01);
}
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}

/* The example. */
var p = el('p');
length('example-length', p, 150);
var at = p.getPointAtLength(30);
check('example-kind', at instanceof SVGPoint, true);
point('example-30', p, 30, 40, 10);
point('example-before', p, -5, 10, 10);
point('example-past', p, 1e9, 110, 60);
check('path-length', p.pathLength.baseVal, 50);
check('path-length-same', p.pathLength === p.pathLength, true);
p.pathLength.baseVal = 7;
check('path-length-set', p.getAttribute('pathLength'), '7');
check('path-length-absent', el('c').pathLength.baseVal, 0);

/* The shapes. */
length('circle', el('c'), 125.66, 1.25);
point('circle-0', el('c'), 0, 70, 50);
point('circle-end', el('c'), 1e9, 70, 50);
var turned = el('c').getPointAtLength(30);
check('circle-30', turned.x < 70 && turned.y > 50, true);
length('rect', el('rc'), 60);
point('rect-0', el('rc'), 0, 1, 2);
point('rect-30', el('rc'), 30, 11, 22);
length('round', el('rr'), 111.4, 1.1);
point('round-0', el('rr'), 0, 5, 0);
point('round-30', el('rr'), 30, 35, 0);
length('curve', el('cu'), 200, 0.1);
point('curve-30', el('cu'), 30, 3.45, 29.72, 0.1);
length('moves', el('two'), 50);
point('moves-30', el('two'), 30, 70, 50);
point('moves-end', el('two'), 1e9, 50, 50);
length('line', el('ln'), 5);
point('line-30', el('ln'), 30, 6, 8);
length('polygon', el('pg'), 34.142, 0.001);
point('polygon-30', el('pg'), 30, 2.93, 2.93);
length('ellipse', el('el'), 96.9, 0.97);
point('ellipse-0', el('el'), 0, 20, 0);
length('polyline-odd', el('pl'), 20);

/* Nothing to measure, errors in the data and elements that are not shown. */
var empty = "InvalidStateError: Failed to execute 'getPointAtLength' on 'SVGGeometryElement': The element's path is empty.";
var nothing = ['nod', 'blank', 'nomove', 'c0', 'neg'];
for (var i = 0; i < nothing.length; i++) {
	(function (id) {
		length('empty-' + id, el(id), 0);
		check('empty-point-' + id, thrown(function () { el(id).getPointAtLength(1); }), empty);
	})(nothing[i]);
}
length('one', el('one'), 0);
point('one-0', el('one'), 0, 5, 6);
point('one-past', el('one'), 99, 5, 6);
length('half', el('half'), 10);
length('close-line', el('zl'), 39.142, 0.001);
point('close-line-end', el('zl'), 1e9, 5, 0);
length('hidden', el('hidden'), 8);
var ns = 'http://www.w3.org/2000/svg';
var free = document.createElementNS(ns, 'path');
free.setAttribute('d', 'M0 0H12');
length('detached-path', free, 12);
point('detached-point', free, 6, 6, 0);
var ball = document.createElementNS(ns, 'circle');
ball.setAttribute('r', '10');
length('detached-circle', ball, 62.83, 0.63);
length('css-radius', el('css'), 188.5, 1.9);
length('percent', el('pct'), 150);

/* The errors and the members. */
var get = "Failed to execute 'getPointAtLength' on 'SVGGeometryElement': ";
check('no-argument', thrown(function () { p.getPointAtLength(); }), 'TypeError: ' + get + '1 argument required, but only 0 present.');
check('not-finite', thrown(function () { p.getPointAtLength(NaN); }), 'TypeError: ' + get + 'The provided float value is non-finite.');
check('not-finite-first', thrown(function () { el('nod').getPointAtLength(Infinity); }), 'TypeError: ' + get + 'The provided float value is non-finite.');
var proto = SVGGeometryElement.prototype;
check('foreign-total', thrown(function () { proto.getTotalLength.call(document.body); }), 'TypeError: Illegal invocation');
check('foreign-point', thrown(function () { proto.getPointAtLength.call(el('g'), 1); }), 'TypeError: Illegal invocation');
check('foreign-path-length', thrown(function () { Object.getOwnPropertyDescriptor(proto, 'pathLength').get.call(el('g')); }), 'TypeError: Illegal invocation');
check('group', ('getTotalLength' in el('g')) + ' ' + typeof el('g').getPointAtLength, 'false undefined');
check('text', typeof el('tx').getTotalLength, 'undefined');
check('members', ['pathLength', 'getPointAtLength', 'getTotalLength'].every(function (n) { return n in proto; }), true);
check('lengths', proto.getPointAtLength.length + ' ' + proto.getTotalLength.length, '1 0');

/* A long path is measured in less than a second. */
var steps = 'M0 0' + new Array(25001).join('l1 1');
el('big').setAttribute('d', steps);
var before = Date.now();
var total = el('big').getTotalLength();
var took = Date.now() - before;
near('big-length', total, 25000 * Math.SQRT2, 2);
check('big-time', took < 1000, true);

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
