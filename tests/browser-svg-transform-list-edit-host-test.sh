#!/bin/sh
# Checks changing the transform lists of SVG 2 from script: the list's methods
# and indices, the set methods of SVGTransform and the setters of its matrix,
# each writing the attribute's text, and the read-only animVal.
# Last line: browser-svg-transform-list-edit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-transform-list-edit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-transform-list-edit}
name=browser-svg-transform-list-edit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG transform list changes</title>
<body>
<svg id="root" width="200" height="100">
<g id="g" transform="translate(10,5) rotate(90)"></g>
<g id="h"></g>
<g id="k"></g>
<pattern id="pp"></pattern>
<linearGradient id="lg"></linearGradient>
<clipPath id="cp"></clipPath>
<rect id="r" width="10" height="10" transform="translate(0 0)"></rect>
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
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}
function el(id) { return document.getElementById(id); }
var svg = el('root');
var g = el('g'), h = el('h'), k = el('k');
var l = g.transform.baseVal, m = h.transform.baseVal, n = k.transform.baseVal;
function T() { return g.getAttribute('transform'); }
function A(e) { return e.getAttribute('transform'); }
function move(x, y) { var t = svg.createSVGTransform(); t.setTranslate(x, y); return t; }
function size(x, y) { var t = svg.createSVGTransform(); t.setScale(x, y); return t; }
function set(text) { g.setAttribute('transform', text); }

/* The example of a list changed. */
var t = move(3, 0);
var r = l.appendItem(t);
check('append', T(), 'translate(10 5) rotate(90) translate(3 0)');
check('append-same', r === t && l[2] === t, true);
t.setScale(2, 2);
check('item-written', T(), 'translate(10 5) rotate(90) scale(2 2)');
var first = l[0];
r = l.removeItem(0);
check('remove', T(), 'rotate(90) scale(2 2)');
check('remove-same', r === first, true);
first.setTranslate(1, 1);
check('removed-detached', T(), 'rotate(90) scale(2 2)');
var c = l.consolidate();
check('consolidate', c.type + ' ' + l.length + ' ' + (l[0] === c), '1 1 true');
var words = T().slice(7, -1).split(' ');
check('consolidate-text', T().slice(0, 7) + words[1] + ' ' + words[2], 'matrix(2 -2');

/* The other methods of a list. */
set('translate(1 2) scale(3 4)');
var old = l[0];
t = move(7, 8);
r = l.initialize(t);
check('initialize', T() + '|' + (r === t) + '|' + l.length, 'translate(7 8)|true|1');
old.setTranslate(5, 5);
check('initialize-detached', T(), 'translate(7 8)');
set('scale(2 2)');
t = move(1, 1);
r = l.insertItemBefore(t, 0);
check('insert-0', T() + '|' + (r === t), 'translate(1 1) scale(2 2)|true');
l.insertItemBefore(move(2, 2), 99);
check('insert-past', T(), 'translate(1 1) scale(2 2) translate(2 2)');
l.insertItemBefore(move(3, 3), -1);
check('insert-negative', T(), 'translate(1 1) scale(2 2) translate(2 2) translate(3 3)');
l.insertItemBefore(move(4, 4), 1);
check('insert-middle', T(), 'translate(1 1) translate(4 4) scale(2 2) translate(2 2) translate(3 3)');
set('scale(1 1) scale(2 2)');
old = l[1];
t = move(5, 5);
r = l.replaceItem(t, 1);
check('replace', T() + '|' + (r === t) + '|' + (l[1] === t), 'scale(1 1) translate(5 5)|true|true');
old.setScale(9, 9);
check('replace-detached', T(), 'scale(1 1) translate(5 5)');
set('scale(1 1) scale(2 2) scale(3 3)');
old = l[1];
r = l.removeItem(1);
check('remove-middle', T() + '|' + (r === old) + '|' + l.length, 'scale(1 1) scale(3 3)|true|2');
r = l.clear();
check('clear', String(r) + '|' + l.length + '|' + T() + '|' + g.hasAttribute('transform'), 'undefined|0|null|false');
set('');
l.clear();
check('clear-empty-text', T(), null);
set('scale(2 2)');
l.removeItem(0);
check('remove-last', l.length + '|' + T(), '0|null');
set('translate(1 x');
l.appendItem(move(1, 2));
check('append-invalid', T() + '|' + l.length, 'translate(1 2)|1');
g.removeAttribute('transform');
check('consolidate-none', String(l.consolidate()) + '|' + T(), 'null|null');
set('');
check('consolidate-empty', String(l.consolidate()) + '|' + T(), 'null|');
set('translate(1 2)');
var matrix = svg.createSVGMatrix().translate(4, 5);
r = l.createSVGTransformFromMatrix(matrix);
check('from-matrix', r.type + ' ' + r.matrix.e + ' ' + r.matrix.f + '|' + T() + '|' + l.length, '1 4 5|translate(1 2)|1');
r.setTranslate(9, 9);
check('from-matrix-detached', T(), 'translate(1 2)');

/* Transforms that are in a list already are copied. */
set('translate(1 2)');
h.setAttribute('transform', 'scale(2)');
var theirs = l[0];
r = m.appendItem(theirs);
check('other-list', A(h) + '|' + (r !== theirs) + '|' + T(), 'scale(2 2) translate(1 2)|true|translate(1 2)');
r.setTranslate(8, 8);
check('other-list-copy', A(h) + '|' + T(), 'scale(2 2) translate(8 8)|translate(1 2)');
r = l.appendItem(l[0]);
check('same-list', T() + '|' + (r !== l[0]) + '|' + l.length, 'translate(1 2) translate(1 2)|true|2');
r.setScale(3, 3);
check('same-list-copy', T(), 'translate(1 2) scale(3 3)');
r = l.replaceItem(l[0], 1);
check('same-list-replace', T() + '|' + (r !== l[0]), 'translate(1 2) translate(1 2)|true');
theirs = l[0];
set('scale(7)');
h.setAttribute('transform', 'scale(2)');
r = m.appendItem(theirs);
check('rewritten-list', A(h) + '|' + (r === theirs) + '|' + T(), 'scale(2 2) translate(1 2)|true|scale(7)');
var pp = el('pp'), lg = el('lg'), cp = el('cp');
pp.patternTransform.baseVal.appendItem(move(1, 2));
lg.gradientTransform.baseVal.appendItem(size(3, 4));
cp.transform.baseVal.appendItem(move(5, 6));
check('pattern', pp.getAttribute('patternTransform'), 'translate(1 2)');
check('gradient', lg.getAttribute('gradientTransform'), 'scale(3 4)');
check('clip-path', cp.getAttribute('transform'), 'translate(5 6)');

/* The errors of the methods. */
var on = "' on 'SVGTransformList': ";
function no(method) { return "Failed to execute '" + method + on; }
set('scale(1 1) scale(2 2)');
t = move(1, 1);
check('replace-past', thrown(function () { l.replaceItem(t, 9); }),
	'IndexSizeError: ' + no('replaceItem') + 'The index provided (9) is greater than the maximum bound (2).');
check('replace-equal', thrown(function () { l.replaceItem(t, 2); }),
	'IndexSizeError: ' + no('replaceItem') + 'The index provided (2) is greater than or equal to the maximum bound (2).');
check('remove-past', thrown(function () { l.removeItem(9); }),
	'IndexSizeError: ' + no('removeItem') + 'The index provided (9) is greater than the maximum bound (2).');
check('remove-equal', thrown(function () { l.removeItem(2); }),
	'IndexSizeError: ' + no('removeItem') + 'The index provided (2) is greater than or equal to the maximum bound (2).');
check('append-none', thrown(function () { l.appendItem(); }),
	'TypeError: ' + no('appendItem') + '1 argument required, but only 0 present.');
check('insert-one', thrown(function () { l.insertItemBefore(t); }),
	'TypeError: ' + no('insertItemBefore') + '2 arguments required, but only 1 present.');
check('replace-one', thrown(function () { l.replaceItem(t); }),
	'TypeError: ' + no('replaceItem') + '2 arguments required, but only 1 present.');
var kinds = ['appendItem', 'initialize'];
for (var i = 0; i < kinds.length; i++) {
	check(kinds[i] + '-type', thrown(function () { l[kinds[i]](5); }),
		'TypeError: ' + no(kinds[i]) + "parameter 1 is not of type 'SVGTransform'.");
}
check('insert-type', thrown(function () { l.insertItemBefore(5, 0); }),
	'TypeError: ' + no('insertItemBefore') + "parameter 1 is not of type 'SVGTransform'.");
check('replace-type', thrown(function () { l.replaceItem(5, 0); }),
	'TypeError: ' + no('replaceItem') + "parameter 1 is not of type 'SVGTransform'.");
check('from-matrix-type', thrown(function () { l.createSVGTransformFromMatrix(5); }),
	'TypeError: ' + no('createSVGTransformFromMatrix') + "parameter 1 is not of type 'SVGMatrix'.");
check('foreign-append', thrown(function () { SVGTransformList.prototype.appendItem.call({}, t); }),
	'TypeError: Illegal invocation');
check('unchanged', T(), 'scale(1 1) scale(2 2)');

/* Writing and defining indices. */
t = move(4, 4);
l[0] = t;
check('index-write', T() + '|' + (l[0] === t), 'translate(4 4) scale(2 2)|true');
var at = "Failed to set an indexed property [";
check('index-equal', thrown(function () { l[2] = t; }),
	'IndexSizeError: ' + at + "2] on 'SVGTransformList': The index provided (2) is greater than or equal to the maximum bound (2).");
check('index-past', thrown(function () { l[9] = t; }),
	'IndexSizeError: ' + at + "9] on 'SVGTransformList': The index provided (9) is greater than the maximum bound (2).");
check('index-type', thrown(function () { l[0] = 5; }),
	'TypeError: ' + at + "0] on 'SVGTransformList': parameter 2 is not of type 'SVGTransform'.");
Object.defineProperty(l, '1', { value: move(6, 6) });
check('define-index', T(), 'translate(4 4) translate(6 6)');
check('define-type', thrown(function () { Object.defineProperty(l, '0', { value: 5 }); }),
	'TypeError: ' + at + "0] on 'SVGTransformList': parameter 2 is not of type 'SVGTransform'.");
check('define-getter', thrown(function () { Object.defineProperty(l, '0', { get: function () { return 1; } }); }).split(':')[0],
	'TypeError');

/* animVal cannot be changed. */
set('scale(1 1) scale(2 2)');
var still = g.transform.animVal;
var readonly = 'This object is read-only.';
var calls = [['appendItem', [t]], ['clear', []], ['consolidate', []], ['initialize', [t]], ['insertItemBefore', [t, 0]],
	['removeItem', [0]], ['replaceItem', [t, 0]]];
for (var j = 0; j < calls.length; j++) {
	check('anim-' + calls[j][0], thrown(function () { still[calls[j][0]].apply(still, calls[j][1]); }),
		'NoModificationAllowedError: ' + no(calls[j][0]) + readonly);
}
check('anim-type-first', thrown(function () { still.appendItem(5); }),
	'TypeError: ' + no('appendItem') + "parameter 1 is not of type 'SVGTransform'.");
check('anim-from-matrix', still.createSVGTransformFromMatrix(svg.createSVGMatrix()).type, 1);
check('anim-set', thrown(function () { still[0].setTranslate(1, 2); }),
	"NoModificationAllowedError: Failed to execute 'setTranslate' on 'SVGTransform': " + readonly);
check('anim-matrix', thrown(function () { still[0].matrix.e = 3; }),
	"NoModificationAllowedError: Failed to set the 'e' property on 'SVGMatrix': " + readonly);
check('anim-index', thrown(function () { still[0] = t; }),
	'NoModificationAllowedError: ' + at + "0] on 'SVGTransformList': " + readonly);
check('anim-unchanged', T() + '|' + still[0].type + ' ' + still[0].matrix.e, 'scale(1 1) scale(2 2)|3 0');

/* The set methods and the matrix setters of a transform in a list. */
set('translate(1 2)');
var item = l[0];
item.setMatrix(svg.createSVGMatrix().translate(1, 1));
check('set-matrix', T(), 'matrix(1 0 0 1 1 1)');
item.setTranslate(3, 4);
check('set-translate', T(), 'translate(3 4)');
item.setMatrix(item.matrix);
check('set-own-matrix', T(), 'matrix(1 0 0 1 3 4)');
item.setScale(5, 6);
check('set-scale', T(), 'scale(5 6)');
item.setRotate(45, 0, 0);
check('rotate', T(), 'rotate(45)');
item.setRotate(45, 0, 6);
check('rotate-y', T(), 'rotate(45 0 6)');
item.setRotate(45, 6, 0);
check('rotate-x', T(), 'rotate(45 6 0)');
item.setSkewX(30);
check('set-skew-x', T(), 'skewX(30)');
item.setSkewY(-15);
check('set-skew-y', T(), 'skewY(-15)');
set('translate(1 2)');
l[0].matrix.e = 7;
check('matrix-setter', T() + '|' + l[0].type + ' ' + l[0].angle, 'matrix(1 0 0 1 7 2)|1 0');
var numbers = [[0.3333333, '0.333333'], [123456, '123456'], [1234567, '1.23457e+6'], [999999.5, '1.00000e+6'],
	[1e-6, '0.000001'], [1e-7, '1.00000e-7'], [1e21, '1.00000e+21'], [-0, '0']];
for (var u = 0; u < numbers.length; u++) {
	l[0].setTranslate(numbers[u][0], 0);
	check('number-' + numbers[u][1], T(), 'translate(' + numbers[u][1] + ' 0)');
}
set('translate(1 2) scale(3)');
item = l[0];
var its = item.matrix;
set('scale(2)');
item.setTranslate(9, 9);
check('stale-set', T() + '|' + item.type, 'scale(2)|2');
its.e = 5;
check('stale-matrix', T(), 'scale(2)');

/* The drawing and the observers follow. */
var rect = el('r');
var box = rect.transform.baseVal;
var before = rect.getBoundingClientRect().left;
var seen = new MutationObserver(function () {});
seen.observe(rect, { attributes: true });
box[0].setTranslate(40, 0);
var records = seen.takeRecords();
check('observed', records.length + ' ' + (records[0] && records[0].attributeName), '1 transform');
check('moved', rect.getBoundingClientRect().left - before, 40);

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
