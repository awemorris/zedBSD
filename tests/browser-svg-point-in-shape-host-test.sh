#!/bin/sh
# Checks the hit testing of the SVG 2 shapes from script: isPointInFill()
# and isPointInStroke() of SVGGeometryElement.
# Last line: browser-svg-point-in-shape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-point-in-shape-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-point-in-shape}
name=browser-svg-point-in-shape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG hit testing</title>
<body>
<svg id="svg" width="300" height="200">
<path id="c1" d="M0 0H90V90H0ZM30 30H60V60H30Z" style="fill-rule:evenodd;stroke-width:10px"/>
<path id="open" d="M0 0H90V90"/>
<circle id="css" cx="50" cy="50" r="5" style="r: 30px"/>
<circle id="c0" cx="10" cy="10" r="0"/>
<path id="blank" d=""/>
<path id="dash" d="M0 0H100" stroke-width="10" stroke-dasharray="20 20"/>
<path id="paced" d="M0 0H100" pathLength="10" stroke-width="4" stroke-dasharray="1 1"/>
<g stroke-width="20"><path id="heir" d="M0 0H100"/></g>
<path id="zero" d="M0 0H100" stroke-width="0"/>
<path id="share" d="M0 0H100" stroke-width="10%"/>
<path id="square" d="M0 0H10" stroke-width="4" stroke-linecap="square"/>
<path id="butt" d="M0 0H10" stroke-width="4"/>
<path id="miter" d="M0 0H20V20" stroke-width="8"/>
<path id="bevel" d="M0 0H20V20" stroke-width="8" stroke-linejoin="bevel"/>
<path id="hollow" d="M0 0H90V90H0Z" stroke="none" fill="none" visibility="hidden" stroke-width="10"/>
<path id="around" d="M-10 -10H10V10H-10Z"/>
<path id="self" d="M0 0H90V90H0Z" style="display:none"/>
<g style="display:none"><path id="under" d="M0 0H90V90H0Z"/></g>
<g id="g"></g>
</svg>
<svg width="300" height="200" style="zoom:2">
<path id="z1" d="M0 0H90V90H0ZM30 30H60V60H30Z" style="fill-rule:evenodd;stroke-width:10px"/>
<path id="zdash" d="M0 0H100" stroke-width="10" stroke-dasharray="20 20"/>
</svg>
<div id="host"></div>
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
function el(id) { return document.getElementById(id); }
function fill(label, id, x, y, want) { check(label, el(id).isPointInFill({x: x, y: y}), want); }
function stroke(label, id, x, y, want) { check(label, el(id).isPointInStroke({x: x, y: y}), want); }
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}

/* The example, open shapes, CSS geometry and what is not drawn. */
fill('hole', 'c1', 45, 45, false);
fill('ring', 'c1', 10, 10, true);
fill('outside', 'c1', 95, 10, false);
stroke('near', 'c1', -4, 5, true);
stroke('far', 'c1', -6, 5, false);
fill('open', 'open', 60, 30, true);
fill('open-outside', 'open', 30, 60, false);
stroke('open-unclosed', 'open', 45, 45, false);
fill('css-radius', 'css', 75, 50, true);
fill('empty-radius', 'c0', 10, 10, false);
stroke('empty-radius-stroke', 'c0', 10, 10, false);
fill('empty-data', 'blank', 0, 0, false);
stroke('empty-data-stroke', 'blank', 0, 0, false);

/* The stroke's dashes, width, caps and joins. */
stroke('dash-on', 'dash', 10, 4, true);
stroke('dash-gap', 'dash', 30, 4, false);
stroke('dash-next', 'dash', 50, 4, true);
stroke('paced-on', 'paced', 5, 1, true);
stroke('paced-gap', 'paced', 15, 1, false);
stroke('inherited', 'heir', 50, 8, true);
stroke('inherited-far', 'heir', 50, 11, false);
stroke('no-width', 'zero', 50, 0, false);
stroke('percent-width', 'share', 50, 12, true);
stroke('percent-width-far', 'share', 50, 14, false);
stroke('square-cap', 'square', -1, 0, true);
stroke('butt-cap', 'butt', -1, 0, false);
stroke('miter-join', 'miter', 23, -3, true);
stroke('bevel-join', 'bevel', 23, -3, false);
fill('unpainted', 'hollow', 10, 10, true);
stroke('unpainted-stroke', 'hollow', 0, 5, true);

/* The argument. */
var around = el('around');
var p = el('svg').createSVGPoint();
p.x = 5;
p.y = 5;
check('svg-point', around.isPointInFill(p), true);
check('dom-point', around.isPointInFill(new DOMPoint(5, 5)), true);
check('dom-point-outside', around.isPointInFill(new DOMPoint(50, 5)), false);
check('no-argument', around.isPointInFill(), true);
check('undefined', around.isPointInFill(undefined), true);
check('null', around.isPointInFill(null), true);
check('empty', around.isPointInFill({}), true);
check('one-member', around.isPointInFill({y: 50}), false);
check('not-a-number', around.isPointInFill({x: NaN, y: 0}), false);
check('infinite', around.isPointInFill({x: 0, y: Infinity}), false);
check('huge', around.isPointInFill({x: 1e300, y: 0}), false);
var order = [];
around.isPointInFill({get y() { order.push('y'); return 0; }, get x() { order.push('x'); return 0; }});
check('order', order.join(), 'x,y');
var refused = ": The provided value is not of type 'DOMPointInit'.";
check('string', thrown(function () { around.isPointInFill('a'); }), "TypeError: Failed to execute 'isPointInFill' on 'SVGGeometryElement'" + refused);
check('number', thrown(function () { around.isPointInStroke(5); }), "TypeError: Failed to execute 'isPointInStroke' on 'SVGGeometryElement'" + refused);
var proto = SVGGeometryElement.prototype;
check('foreign-fill', thrown(function () { proto.isPointInFill.call(document.body, {}); }), 'TypeError: Illegal invocation');
check('foreign-stroke', thrown(function () { proto.isPointInStroke.call(el('g'), {}); }), 'TypeError: Illegal invocation');
check('lengths', proto.isPointInFill.length + ' ' + proto.isPointInStroke.length, '0 0');

/* Elements that are not shown, a zoomed one and one in a shadow tree. */
var ns = 'http://www.w3.org/2000/svg';
var free = document.createElementNS(ns, 'path');
free.setAttribute('d', 'M0 0H90V90H0Z');
check('detached', free.isPointInFill({x: 10, y: 10}), false);
check('detached-stroke', free.isPointInStroke({x: 10, y: 0}), false);
fill('not-displayed', 'self', 10, 10, false);
stroke('not-displayed-stroke', 'self', 10, 0, false);
fill('under-not-displayed', 'under', 10, 10, false);
stroke('under-not-displayed-stroke', 'under', 10, 0, false);
fill('zoomed-hole', 'z1', 45, 45, false);
fill('zoomed-ring', 'z1', 10, 10, true);
stroke('zoomed-near', 'z1', -4, 5, true);
stroke('zoomed-far', 'z1', -6, 5, false);
stroke('zoomed-dash-on', 'zdash', 10, 4, true);
stroke('zoomed-dash-gap', 'zdash', 30, 4, false);
var tree = el('host').attachShadow({mode: 'open'});
tree.innerHTML = '<svg width="100" height="100"><rect width="50" height="50"/></svg>';
check('shadow', tree.querySelector('rect').isPointInFill({x: 10, y: 10}), true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
