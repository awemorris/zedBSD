#!/bin/sh
# Checks the places of SVG text characters script reads:
# getStartPositionOfChar, getEndPositionOfChar, getRotationOfChar,
# getExtentOfChar and getCharNumAtPosition of SVGTextContentElement.  The
# expected widths are those of the same characters in an HTML span of the
# same font, the ascent and descent those a canvas reports for it.
# Last line: browser-svg-text-char-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-text-char-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-text-char}
name=browser-svg-text-char-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG text character places</title>
<style>
svg, span { font: 20px monospace; }
span { white-space: pre; }
</style>
<body>
<span id="w10">abcdefghij</span> <span id="e1">😀</span>
<svg id="root" width="300" height="400">
<text id="t" x="10 30 50" y="80" rotate="0 45" dx="2">abc</text>
<text id="e" x="10" y="50">a😀b</text>
<text id="end" x="200" y="30" text-anchor="end">abc</text>
<text id="mid" x="10" y="100" dominant-baseline="middle">ab</text>
<text id="par" x="10" y="120">ab<tspan id="ts">cd</tspan></text>
<text id="plain" x="10" y="150">abcdef</text>
<text id="turned" x="10" y="200" rotate="30">abc</text>
<text id="one" x="100" y="250" rotate="30">a</text>
<text id="over" x="10 12" y="290">ab</text>
<text id="origin" x="-2" y="5">a</text>
<text id="gone" style="display:none">ab</text>
<g id="group"></g>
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
function near(label, got, want, slack) {
	var i, ok = got.length === want.length;
	for (i = 0; ok && i < want.length; i++)
		ok = typeof got[i] === 'number' && Math.abs(got[i] - want[i]) <= (slack || 0.5);
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got.join() + ', want ' + want.join());
		failed = 1;
	}
}
function attempt(label, body) {
	try {
		body();
	} catch (e) {
		console.log('FAIL ' + label + ': ' + e.name + ': ' + e.message);
		failed = 1;
	}
}
function el(id) { return document.getElementById(id); }
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}
function point(p) { return [p.x, p.y]; }
function box(r) { return [r.x, r.y, r.width, r.height]; }
function at(text, x, y) { return text.getCharNumAtPosition({x: x, y: y}); }
function run() {
	var w = el('w10').getBoundingClientRect().width / 10;
	var emoji = el('e1').getBoundingClientRect().width;
	var context = document.createElement('canvas').getContext('2d');
	context.font = '20px monospace';
	var metrics = context.measureText('a');
	var A = metrics.fontBoundingBoxAscent;
	var D = metrics.fontBoundingBoxDescent;
	var c = Math.cos(Math.PI / 4);
	var s = Math.sin(Math.PI / 4);
	check('widths-measured', w > 5 && emoji > 5 && A > 5 && D > 0, true);

	/* The example of lists. */
	var t = el('t');
	attempt('lists', function () {
		near('start-0', point(t.getStartPositionOfChar(0)), [12, 80]);
		near('end-0', point(t.getEndPositionOfChar(0)), [12 + w, 80]);
		check('rotation-0', t.getRotationOfChar(0), 0);
		check('rotation-1', t.getRotationOfChar(1), 45);
		near('start-1', point(t.getStartPositionOfChar(1)), [30, 80]);
		near('end-1', point(t.getEndPositionOfChar(1)), [30 + w * c, 80 + w * s]);
		near('extent-0', box(t.getExtentOfChar(0)), [12, 80 - A, w, A + D]);
		check('point-kind', String(t.getStartPositionOfChar(0)), '[object SVGPoint]');
		check('extent-kind', String(t.getExtentOfChar(0)), '[object SVGRect]');
	});

	/* The two halves of a surrogate pair are one character. */
	var e = el('e');
	attempt('pair', function () {
		near('pair-start', point(e.getStartPositionOfChar(2)), point(e.getStartPositionOfChar(1)), 0.001);
		near('pair-start-place', point(e.getStartPositionOfChar(1)), [10 + w, 50]);
		near('pair-end', point(e.getEndPositionOfChar(2)), [10 + w + emoji, 50]);
		near('pair-end-same', point(e.getEndPositionOfChar(2)), point(e.getEndPositionOfChar(1)), 0.001);
		check('pair-rotation', e.getRotationOfChar(1) + ',' + e.getRotationOfChar(2), '0,0');
		near('pair-extent', box(e.getExtentOfChar(2)), box(e.getExtentOfChar(1)), 0.001);
		near('pair-width', [e.getExtentOfChar(1).width], [emoji]);
		check('pair-hit', at(e, 10 + w + emoji / 2, 45), 1);
		check('pair-after', at(e, 10 + w + emoji + w / 2, 45), 3);
	});

	/* text-anchor, dominant-baseline and a tspan's numbering. */
	attempt('anchor', function () {
		near('anchor-end', point(el('end').getEndPositionOfChar(2)), [200, 30]);
		var mid = el('mid');
		near('middle-start', point(mid.getStartPositionOfChar(0)), [10, 100]);
		near('middle-box-top', [mid.getExtentOfChar(0).y], [mid.getBBox().y], 1);
		check('middle-below', mid.getExtentOfChar(0).y > 100 - A + 2, true);
		near('tspan-start', point(el('ts').getStartPositionOfChar(0)), point(el('par').getStartPositionOfChar(2)), 0.001);
		near('tspan-place', point(el('ts').getStartPositionOfChar(0)), [10 + 2 * w, 120]);
		near('tspan-extent', box(el('ts').getExtentOfChar(1)), [10 + 3 * w, 120 - A, w, A + D]);
		check('tspan-hit', at(el('ts'), 10 + 3.5 * w, 115), 1);
		check('tspan-hit-outside', at(el('ts'), 10 + 0.5 * w, 115), -1);
		check('text-hit-inside-tspan', at(el('par'), 10 + 3.5 * w, 115), 3);
	});

	/* Each character follows the one before, and their cells are in the box. */
	var plain = el('plain');
	attempt('chain', function () {
		var i, joined = true, inside = true, outer = plain.getBBox(), r;
		for (i = 0; i + 1 < plain.getNumberOfChars(); i++) {
			var end = plain.getEndPositionOfChar(i);
			var next = plain.getStartPositionOfChar(i + 1);
			if (Math.abs(end.x - next.x) > 0.01 || Math.abs(end.y - next.y) > 0.01)
				joined = false;
		}
		for (i = 0; i < plain.getNumberOfChars(); i++) {
			r = plain.getExtentOfChar(i);
			if (r.x < outer.x - 1 || r.y < outer.y - 1 || r.x + r.width > outer.x + outer.width + 1 ||
			    r.y + r.height > outer.y + outer.height + 1)
				inside = false;
		}
		check('ends-meet', joined, true);
		check('cells-inside-box', inside, true);
	});

	/* The character at a point, turned or not. */
	function centres(label, text) {
		var i, got = [], want = [];
		for (i = 0; i < text.getNumberOfChars(); i++) {
			var p = text.getStartPositionOfChar(i);
			var turn = text.getRotationOfChar(i) * Math.PI / 180;
			var u = w / 2, v = (D - A) / 2;
			got.push(at(text, p.x + u * Math.cos(turn) - v * Math.sin(turn), p.y + u * Math.sin(turn) + v * Math.cos(turn)));
			want.push(i);
		}
		check(label, got.join(), want.join());
	}
	attempt('position', function () {
		centres('centres-plain', plain);
		centres('centres-turned', el('turned'));
		var one = el('one');
		var r = one.getExtentOfChar(0);
		var c30 = Math.cos(Math.PI / 6), s30 = Math.sin(Math.PI / 6);
		near('turned-extent', box(r), [100 - D * s30, 250 - A * c30, w * c30 + (A + D) * s30, w * s30 + (A + D) * c30], 1);
		check('turned-corners', [at(one, r.x + 0.5, r.y + 0.5), at(one, r.x + r.width - 0.5, r.y + 0.5),
			at(one, r.x + 0.5, r.y + r.height - 0.5), at(one, r.x + r.width - 0.5, r.y + r.height - 0.5)].join(),
			'-1,-1,-1,-1');
		check('overlap-first', at(el('over'), 15, 288), 0);
		check('outside', at(plain, 5, 145), -1);
		check('no-point', el('origin').getCharNumAtPosition(), 0);
		check('null-point', el('origin').getCharNumAtPosition(null), 0);
		check('no-point-elsewhere', plain.getCharNumAtPosition(), -1);
		check('nan-point', at(plain, NaN, 145), -1);
		var p = el('root').createSVGPoint();
		p.x = 10 + 1.5 * w;
		p.y = 145;
		check('svg-point', plain.getCharNumAtPosition(p), 1);
		check('number-point', thrown(function () { plain.getCharNumAtPosition(5); }),
			"TypeError: Failed to execute 'getCharNumAtPosition' on 'SVGTextContentElement': The provided value is not of type 'DOMPointInit'.");
	});

	/* Numbers, errors, receivers and what is given back. */
	var proto = SVGTextContentElement.prototype;
	var methods = ['getStartPositionOfChar', 'getEndPositionOfChar', 'getRotationOfChar', 'getExtentOfChar'];
	attempt('conversion', function () {
		var x = function (n) { return plain.getStartPositionOfChar(n).x; };
		near('converted', [x('1'), x(1.9), x(NaN), x(4294967296)], [10 + w, 10 + w, 10, 10]);
	});
	methods.forEach(function (method) {
		var where = "Failed to execute '" + method + "' on 'SVGTextContentElement': ";
		check('missing-' + method, thrown(function () { plain[method](); }),
			'TypeError: ' + where + '1 argument required, but only 0 present.');
		check('past-' + method, thrown(function () { plain[method](9); }),
			'IndexSizeError: ' + where + 'The charnum provided (9) is greater than the maximum bound (6).');
		check('equal-' + method, thrown(function () { plain[method](6); }),
			'IndexSizeError: ' + where + 'The charnum provided (6) is greater than or equal to the maximum bound (6).');
		check('negative-' + method, thrown(function () { plain[method](-1); }),
			'IndexSizeError: ' + where + 'The charnum provided (4294967295) is greater than the maximum bound (6).');
		check('gone-' + method, thrown(function () { el('gone')[method](0); }),
			'IndexSizeError: ' + where + 'The charnum provided (0) is greater than or equal to the maximum bound (0).');
	});
	methods.concat('getCharNumAtPosition').forEach(function (method) {
		check('group-' + method, thrown(function () { proto[method].call(el('group'), 0); }), 'TypeError: Illegal invocation');
	});
	check('lengths', methods.concat('getCharNumAtPosition').map(function (method) {
		return proto[method] && proto[method].length;
	}).join(), '1,1,1,1,0');
	attempt('gone-position', function () {
		check('gone-position', at(el('gone'), 0, 0), -1);
		var loose = document.createElementNS('http://www.w3.org/2000/svg', 'text');
		loose.textContent = 'ab';
		check('loose-position', at(loose, 0, 0), -1);
	});
	attempt('written', function () {
		var first = plain.getStartPositionOfChar(0);
		var second = plain.getStartPositionOfChar(0);
		var rect = plain.getExtentOfChar(0);
		check('new-each-time', first !== second && rect !== plain.getExtentOfChar(0), true);
		first.x = 500;
		rect.width = 500;
		check('written', first.x + ',' + rect.width, '500,500');
		near('unchanged', [plain.getStartPositionOfChar(0).x, plain.getExtentOfChar(0).width], [10, w]);
	});
	attempt('value-of', function () {
		var changing = { valueOf: function () { el('plain').textContent = 'abcdefgh'; return 7; } };
		near('value-of', point(plain.getStartPositionOfChar(changing)), [10 + 7 * w, 150]);
	});

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}
window.addEventListener('load', run);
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
