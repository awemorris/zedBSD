#!/bin/sh
# Checks the widths script reads of SVG text: getNumberOfChars,
# getComputedTextLength and getSubStringLength of SVGTextContentElement answer
# from the characters as they are drawn (white space collapsed, hidden
# content left out, UTF-16 units), also in a frame and in a zoomed svg, and
# right after script changes the text.  The expected widths are those of the
# same characters in an HTML span of the same font.
# Last line: browser-svg-text-length-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-text-length-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-text-length}
name=browser-svg-text-length-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG text lengths</title>
<style>
svg, span, iframe { font: 20px monospace; }
span { white-space: pre; }
</style>
<body>
<span id="w10">abcdefghij</span> <span id="e1">😀</span> <span id="w40" style="font-size:40px">abcdefghij</span>
<svg id="root" width="300" height="200">
<text id="a" x="10" y="20">abc</text>
<text id="b" x="10" y="40">  a
b  c </text>
<text id="c" x="10" y="60">a😀b c</text>
<text id="d" x="10 200" y="80">ab</text>
<text id="e" x="10" y="80" dx="30 40">ab</text>
<text id="f" x="10" y="100">a <tspan id="fs"> b</tspan><tspan id="ft" dx="5">c </tspan> d</text>
<text id="g" x="10" y="120">a<tspan id="g1" style="display:none">bc</tspan><tspan id="g2" style="visibility:hidden">de</tspan>f</text>
<text id="z1" style="display:none">ab<tspan id="z1s">cd</tspan></text>
<g style="display:none"><text id="z2">ab</text></g>
<text id="z3"></text>
<text id="z4"><tspan id="z4s" style="display:none"><tspan id="z4t">ab</tspan></tspan></text>
<defs><text id="df">ab</text></defs>
<g transform="scale(2)"><text id="s1" y="10">abc</text></g>
<text id="s2" y="30" transform="scale(2)">abc</text>
<text id="h" y="140" font-size="20">abcd</text>
<text id="p" y="160">ab</text>
<text id="q" y="180">a😀b</text>
<text id="pa" y="190">a<textPath id="pp">bc</textPath>d</text>
<text id="one" y="190">x<tspan id="sp"> </tspan>y</text>
<g id="group"></g>
</svg>
<svg width="300" height="60" style="zoom:2"><text id="zoomed" y="20">abc</text></svg>
<iframe id="frame" width="200" height="60" srcdoc="<!DOCTYPE html><style>svg { font: 20px monospace; }</style><svg width='150' height='40'><text id='in' y='20'>abc</text></svg>"></iframe>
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
function near(label, got, want) {
	if (typeof got === 'number' && Math.abs(got - want) <= 0.5) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ', want ' + want);
		failed = 1;
	}
}
function el(id) { return document.getElementById(id); }
function thrown(f) {
	try { f(); } catch (e) { return e.name + ': ' + e.message; }
	return 'no exception';
}
function text(label, element, chars, length) {
	try {
		check(label + '-chars', element.getNumberOfChars(), chars);
		near(label + '-length', element.getComputedTextLength(), length);
		near(label + '-substring-all', element.getComputedTextLength() - (chars ? element.getSubStringLength(0, chars) : 0), 0);
	} catch (e) {
		console.log('FAIL ' + label + ': ' + e.name + ': ' + e.message);
		failed = 1;
	}
}
function run() {
	var w = el('w10').getBoundingClientRect().width / 10;
	var w40 = el('w40').getBoundingClientRect().width / 10;
	var emoji = el('e1').getBoundingClientRect().width;
	check('widths-measured', w > 5 && emoji > 5 && Math.abs(w40 - 2 * w) < 2, true);

	/* The text as it is drawn. */
	text('plain', el('a'), 3, 3 * w);
	check('plain-box', Math.abs(el('a').getBBox().width - el('a').getComputedTextLength()) <= 1, true);
	text('collapsed', el('b'), 5, 5 * w);
	text('surrogates', el('c'), 6, 4 * w + emoji);
	text('x-list', el('d'), 2, 2 * w);
	text('dx-list', el('e'), 2, 2 * w);
	text('spans', el('f'), 6, 6 * w);
	text('spans-first', el('fs'), 1, w);
	text('spans-second', el('ft'), 2, 2 * w);
	text('hidden-all', el('g'), 4, 4 * w);
	text('display-none-span', el('g1'), 0, 0);
	text('visibility-hidden-span', el('g2'), 2, 2 * w);
	text('display-none-text', el('z1'), 0, 0);
	text('display-none-text-span', el('z1s'), 0, 0);
	text('display-none-group', el('z2'), 0, 0);
	text('empty', el('z3'), 0, 0);
	text('display-none-outer-span', el('z4t'), 0, 0);
	text('space-only-span', el('sp'), 1, w);
	var loose = document.createElementNS('http://www.w3.org/2000/svg', 'text');
	loose.textContent = 'ab';
	text('disconnected', loose, 0, 0);
	document.body.appendChild(loose);
	text('outside-svg', loose, 0, 0);
	loose.remove();
	text('defs', el('df'), 2, 2 * w);
	text('scaled-group', el('s1'), 3, 3 * w);
	text('scaled-text', el('s2'), 3, 3 * w);
	text('text-path', el('pp'), 0, 0);
	text('text-path-around', el('pa'), 2, 2 * w);

	/* The values follow what script changes. */
	var h = el('h');
	text('before-change', h, 4, 4 * w);
	h.textContent = 'ab';
	text('changed-text', h, 2, 2 * w);
	h.setAttribute('font-size', '40');
	h.style.fontSize = '40px';
	text('changed-font', h, 2, 2 * w40);
	h.style.display = 'none';
	text('changed-hidden', h, 0, 0);

	/* The length of a part. */
	var p = el('p');
	var q = el('q');
	near('sub-first', p.getSubStringLength(0, 1), w);
	near('sub-to-end', p.getSubStringLength(1, 99), w);
	near('sub-none', p.getSubStringLength(0, 0), 0);
	near('sub-wrapped-count', p.getSubStringLength(0, -1), 2 * w);
	near('sub-lead', q.getSubStringLength(1, 1), emoji);
	near('sub-trail', q.getSubStringLength(2, 1), emoji);
	near('sub-pair', q.getSubStringLength(0, 2), w + emoji);
	near('sub-both-halves', q.getSubStringLength(1, 2), emoji);
	near('sub-strings', p.getSubStringLength('1', '1'), w);
	var where = "Failed to execute 'getSubStringLength' on 'SVGTextContentElement': ";
	check('sub-equal', thrown(function () { p.getSubStringLength(2, 0); }),
		'IndexSizeError: ' + where + 'The charnum provided (2) is greater than or equal to the maximum bound (2).');
	check('sub-past', thrown(function () { p.getSubStringLength(99, 1); }),
		'IndexSizeError: ' + where + 'The charnum provided (99) is greater than the maximum bound (2).');
	check('sub-negative', thrown(function () { p.getSubStringLength(-1, 1); }),
		'IndexSizeError: ' + where + 'The charnum provided (4294967295) is greater than the maximum bound (2).');
	check('sub-one-argument', thrown(function () { p.getSubStringLength(1); }),
		'TypeError: ' + where + '2 arguments required, but only 1 present.');
	var changing = { valueOf: function () { el('p').textContent = 'abcd'; return 3; } };
	near('sub-value-of', p.getSubStringLength(changing, 1), w);
	p.textContent = 'ab';
	var proto = SVGTextContentElement.prototype;
	check('lengths', [proto.getNumberOfChars.length, proto.getComputedTextLength && proto.getComputedTextLength.length,
		proto.getSubStringLength && proto.getSubStringLength.length].join(), '0,0,2');

	/* Receivers that are not texts, a frame and a zoomed svg. */
	['getNumberOfChars', 'getComputedTextLength', 'getSubStringLength'].forEach(function (method) {
		check('group-' + method, thrown(function () { proto[method].call(el('group'), 0, 1); }), 'TypeError: Illegal invocation');
		check('body-' + method, thrown(function () { proto[method].call(document.body, 0, 1); }), 'TypeError: Illegal invocation');
	});
	text('frame', el('frame').contentDocument.getElementById('in'), 3, 3 * w);
	text('zoomed', el('zoomed'), 3, 3 * w);

	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}
window.addEventListener('load', run);
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"

# A long text is measured in one pass: the page that measures 100000 characters
# may take at most 1 second more than the same page that does not.  The time is
# taken outside the browser, whose clocks stand still while a script runs.
long_page() {
	cat <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>svg { font: 20px monospace; }</style>
<body><svg width="300" height="60"><text id="big" y="20">a</text></svg><script>
window.addEventListener('load', function () {
	var big = document.getElementById('big');
	big.textContent = 'a'.repeat(100000);
	var one = $1 ? big.getComputedTextLength() / 100000 : 0;
	console.log('LONG ' + Math.round(one));
});
</script>
HTML
}
long_page false > "$work/idle.html"
long_page true > "$work/long.html"
start=$(date +%s%N)
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/idle.html" > "$work/idle.out" 2>&1
middle=$(date +%s%N)
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/long.html" > "$work/long.out" 2>&1
end=$(date +%s%N)
took=$(( ((end - middle) - (middle - start)) / 1000000 ))
echo "100000 characters took $took ms more"
long=0
if grep -q '^LONG 12$' "$work/long.out" && [ "$took" -lt 1000 ]; then
	echo 'PASS long-text'
else
	echo "FAIL long-text: $(grep '^LONG ' "$work/long.out"), $took ms"
	long=1
fi

if grep -q '^DONE PASS$' "$work/test.out" && [ "$long" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
