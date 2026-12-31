#!/bin/sh
# Checks reading the transform lists of SVG 2 from script:
# SVGGraphicsElement.transform, patternTransform, gradientTransform and
# clipPath's transform as SVGAnimatedTransformList, whose baseVal and animVal
# are lists read by length, indices, getItem and iteration.
# Last line: browser-svg-transform-list-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-transform-list-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-transform-list}
name=browser-svg-transform-list-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG transform lists</title>
<body>
<svg id="root" width="100" height="100">
<g id="g" transform="translate(10,5) rotate(90)"></g>
<g id="absent"></g>
<g id="more" transform="rotate(30 5 6) translate(3) scale(2) skewX(45) matrix(1,2,3,4,5,6)"></g>
<pattern id="pp" patternTransform="translate(1,2)"></pattern>
<linearGradient id="lg" gradientTransform="scale(3)"></linearGradient>
<clipPath id="cp" transform="rotate(90)"></clipPath>
<text id="tx">a</text>
<g id="trap" transform="translate(7,8) scale(2,3)"></g>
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
function el(id) { return document.getElementById(id); }
function T(t) {
	var m = t.matrix;
	return 't' + t.type + ' ' + t.angle + ' ' + [m.a, m.b, m.c, m.d, m.e, m.f];
}
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}
var turn = '6.123233995736766e-17,1,-1,6.123233995736766e-17,0,0';

/* The example of a list of two transforms. */
var g = el('g');
var animated = g.transform;
var list = animated.baseVal;
check('animated-kind', String(animated), '[object SVGAnimatedTransformList]');
check('animated-same', g.transform === animated, true);
check('base-same', g.transform.baseVal === list, true);
check('anim-other', animated.animVal !== list, true);
check('length', list.length + ' ' + list.numberOfItems, '2 2');
check('anim-length', animated.animVal.length, 2);
check('item-0', T(list[0]), 't2 0 1,0,0,1,10,5');
check('item-1', T(list.getItem(1)), 't4 90 ' + turn);
var first = list[0];
g.setAttribute('transform', 'scale(2)');
check('changed-length', list.length, 1);
check('changed-type', list[0].type, 3);
check('old-item-kept', T(first), 't2 0 1,0,0,1,10,5');

/* A list that is missing or not valid is empty. */
var a = el('absent');
check('empty-missing', a.transform.baseVal.length, 0);
var bad = ['', 'translate(1 x', 'translate(3px, 4px)', 'Translate(3)', 'translate(1),'];
var lengths = [];
for (var i = 0; i < bad.length; i++) {
	a.setAttribute('transform', bad[i]);
	lengths.push(a.transform.baseVal.length);
}
check('empty-invalid', lengths.join(), '0,0,0,0,0');
a.setAttribute('transform', 'scale(2)');
check('empty-then-one', a.transform.baseVal.length, 1);

/* Indices, getItem and the rest of a list. */
g.setAttribute('transform', 'translate(10,5) rotate(90)');
var where = "Failed to execute 'getItem' on 'SVGTransformList': ";
check('get-none', thrown(function () { list.getItem(); }), 'TypeError: ' + where + '1 argument required, but only 0 present.');
check('get-equal', thrown(function () { list.getItem(2); }),
	'IndexSizeError: ' + where + 'The index provided (2) is greater than or equal to the maximum bound (2).');
check('get-past', thrown(function () { list.getItem(9); }),
	'IndexSizeError: ' + where + 'The index provided (9) is greater than the maximum bound (2).');
check('get-negative', thrown(function () { list.getItem(-1); }),
	'IndexSizeError: ' + where + 'The index provided (4294967295) is greater than the maximum bound (2).');
check('get-string', list.getItem('1').type, 4);
check('index-past', [list[9], list['-1'], list['01']].join(), ',,');
check('index-past-type', typeof list[9] + ' ' + typeof list['-1'] + ' ' + typeof list['01'], 'undefined undefined undefined');
check('in', (9 in list) + ' ' + (0 in list), 'false true');
check('keys', JSON.stringify(Object.keys(list)), '["0","1"]');
var d = Object.getOwnPropertyDescriptor(list, '0');
check('descriptor', [d.writable, d.enumerable, d.configurable].join(), 'true,true,true');
check('delete', (delete list[0]) + ' ' + (delete list[9]), 'false true');
list.foo = 3;
check('expando', list.foo, 3);
check('index-write-type', thrown(function () { list[0] = 'x'; }),
	"TypeError: Failed to set an indexed property [0] on 'SVGTransformList': parameter 2 is not of type 'SVGTransform'.");
check('index-write-kept', list[0].type, 2);
check('spread', [...list].length, 2);
var seen = [];
for (var item of list) seen.push(item.type);
check('for-of', seen.join(), '2,4');
check('iterator', SVGTransformList.prototype[Symbol.iterator] === Array.prototype[Symbol.iterator], true);
check('string', String(list), '[object SVGTransformList]');
check('freeze', thrown(function () { Object.freeze(list); }).split(':')[0], 'TypeError');
var zero = list[0];
check('same-item', list[0] === zero && list.getItem(0) === zero, true);
g.setAttribute('transform', 'translate(10,5) rotate(90)');
check('same-item-rewritten', list[0] === zero, true);

/* The transform functions and the lists of other elements. */
var more = el('more').transform.baseVal;
check('rotate-center', T(more[0]),
	't4 30 0.8660254037844387,0.49999999999999994,-0.49999999999999994,0.8660254037844387,3.669872981077806,-1.696152422706632');
check('translate-one', T(more[1]), 't2 0 1,0,0,1,3,0');
check('scale-one', T(more[2]), 't3 0 2,0,0,2,0,0');
check('skew-x', T(more[3]), 't5 45 1,0,0.9999999999999999,1,0,0');
check('matrix', T(more[4]), 't1 0 1,2,3,4,5,6');
check('pattern', T(el('pp').patternTransform.baseVal[0]), 't2 0 1,0,0,1,1,2');
check('gradient', T(el('lg').gradientTransform.baseVal[0]), 't3 0 3,0,0,3,0,0');
check('clip-path', T(el('cp').transform.baseVal[0]), 't4 90 ' + turn);
check('text', el('tx').transform.baseVal.length, 0);
check('svg-element', el('root').transform.baseVal.length, 0);
var getter = Object.getOwnPropertyDescriptor(SVGGraphicsElement.prototype, 'transform');
check('getter-only', [typeof getter.get, typeof getter.set, getter.enumerable, getter.configurable].join(),
	'function,undefined,true,true');

/* Receivers that are not lists, and a page's setter on Array.prototype. */
check('foreign-get-item', thrown(function () { SVGTransformList.prototype.getItem.call({}, 0); }), 'TypeError: Illegal invocation');
check('foreign-transform', thrown(function () { getter.get.call(document.body); }), 'TypeError: Illegal invocation');
var called = 0;
Object.defineProperty(Array.prototype, '0', { set: function () { called++; }, configurable: true });
var trapped = el('trap').transform.baseVal;
var values = trapped.length + ' ' + T(trapped[0]) + ' ' + T(trapped[1]) + ' ' + Object.keys(trapped).length;
delete Array.prototype[0];
check('array-setter', called + ' ' + values, '0 2 t2 0 1,0,0,1,7,8 t3 0 2,0,0,3,0,0 2');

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
