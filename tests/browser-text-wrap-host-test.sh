#!/bin/sh
# Checks white-space-collapse, text-wrap-mode, text-wrap-style and the
# text-wrap and white-space shorthands: the values taken and refused, their
# serialization and cssText, the computed values, inheritance and the
# presentational defaults, and how lines break (CSS Text 4; CSSOM).
# Last line: browser-text-wrap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-wrap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-text-wrap.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-text-wrap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>text wrap</title>
<style>
#lines { width: 80px; font: 16px monospace; }
#parent { white-space: pre; text-wrap-style: balance; }
</style>
<body>
<div id="d"></div>
<div id="c">x</div>
<div id="lines"></div>
<div id="parent"><span id="child">x</span><span id="normal" style="white-space: normal">x</span></div>
<textarea id="off" wrap="off">x</textarea>
<textarea id="area">x</textarea>
<pre id="pre">x</pre>
<table><tr><td id="td" nowrap>x</td></tr></table>
<script>
var d = document.getElementById('d');
var c = document.getElementById('c');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* The serialization and computed value of each value taken. */
function taken(property, value, want) {
	var camel = property === 'white-space' ? 'whiteSpace' : 'textWrap';
	d.style.cssText = '';
	d.style.setProperty(property, value);
	check(property + ': ' + value, d.style.getPropertyValue(property), want);
	c.style.cssText = '';
	c.style.setProperty(property, value);
	check('computed ' + property + ': ' + value, getComputedStyle(c)[camel], want);
}

function refused(property, value) {
	d.style.cssText = '';
	d.style.setProperty(property, value);
	check('refused ' + property + ': ' + value, d.style.getPropertyValue(property) + '|' + d.style.length, '|0');
}

[['preserve nowrap', 'pre'], ['nowrap preserve', 'pre'], ['collapse', 'normal'], ['wrap', 'normal'],
 ['collapse wrap', 'normal'], ['preserve', 'pre-wrap'], ['preserve-breaks', 'pre-line'],
 ['break-spaces wrap', 'break-spaces'], ['preserve-breaks nowrap', 'preserve-breaks nowrap'],
 ['break-spaces nowrap', 'break-spaces nowrap'], ['nowrap preserve-breaks', 'preserve-breaks nowrap'],
 ['normal', 'normal'], ['pre', 'pre'], ['nowrap', 'nowrap'], ['pre-wrap', 'pre-wrap'],
 ['pre-line', 'pre-line'], ['break-spaces', 'break-spaces']].forEach(function (p) {
	taken('white-space', p[0], p[1]);
});
['preserve-spaces', 'discard', 'wrap wrap', 'normal nowrap', 'pre wrap', 'balance', 'collapse balance'].forEach(function (v) {
	refused('white-space', v);
});

[['wrap', 'wrap'], ['auto', 'wrap'], ['wrap auto', 'wrap'], ['nowrap', 'nowrap'], ['auto nowrap', 'nowrap'],
 ['balance', 'balance'], ['wrap balance', 'balance'], ['pretty', 'pretty'], ['stable', 'stable'],
 ['balance nowrap', 'nowrap balance']].forEach(function (p) {
	taken('text-wrap', p[0], p[1]);
});
['balance pretty', 'none', 'wrap nowrap'].forEach(function (v) {
	refused('text-wrap', v);
});
refused('white-space-collapse', 'preserve-spaces');
refused('text-wrap-mode', 'balance');
refused('text-wrap-style', 'nowrap');

/* cssText. */
function css(text, want, whiteSpace, textWrap) {
	d.style.cssText = '';
	d.style.cssText = text;
	check('cssText ' + text, d.style.cssText, want);
	if (whiteSpace !== undefined)
		check('whiteSpace ' + text, d.style.whiteSpace, whiteSpace);
	if (textWrap !== undefined)
		check('textWrap ' + text, d.style.textWrap, textWrap);
}
css('text-wrap: balance; white-space: nowrap', 'text-wrap: nowrap balance; white-space-collapse: collapse;');
css('white-space: pre; text-wrap: wrap', 'white-space: pre-wrap; text-wrap-style: initial;');
css('text-wrap-mode: nowrap', 'text-wrap-mode: nowrap;', '', '');
css('text-wrap-mode: nowrap; text-wrap-style: balance', 'text-wrap: nowrap balance;');
css('white-space-collapse: preserve; text-wrap-mode: nowrap', 'white-space: pre;', 'pre', '');
css('white-space-collapse: preserve; text-wrap: nowrap', 'white-space: pre; text-wrap-style: initial;', 'pre', 'nowrap');
css('white-space-collapse: preserve; text-wrap-mode: nowrap !important', 'white-space-collapse: preserve; text-wrap-mode: nowrap !important;');
css('white-space: inherit', 'white-space: inherit;');
css('text-wrap: var(--a)', 'text-wrap: var(--a);');

/* Inheritance and the defaults of elements. */
function computed(id) {
	var s = getComputedStyle(document.getElementById(id));
	return s.whiteSpace + '|' + s.textWrap;
}
check('inherited', computed('child'), 'pre|nowrap balance');
check('white-space keeps the style', computed('normal'), 'normal|balance');
check('textarea wrap=off', getComputedStyle(document.getElementById('off')).whiteSpace, 'pre');
check('textarea', getComputedStyle(document.getElementById('area')).whiteSpace, 'pre-wrap');
check('pre', getComputedStyle(document.getElementById('pre')).whiteSpace, 'pre');
check('td nowrap', getComputedStyle(document.getElementById('td')).whiteSpace, 'nowrap');
var listed = Array.prototype.slice.call(getComputedStyle(c));
check('listed', ['text-wrap-mode', 'text-wrap-style', 'white-space-collapse', 'text-wrap', 'white-space'].map(function (n) {
	return listed.indexOf(n) >= 0;
}).join(), 'true,true,true,false,false');

/* The lines of a narrow box. */
var box = document.getElementById('lines');
function lines(style) {
	box.style.cssText = style;
	box.textContent = 'aa  bb\ncc dd ee ff';
	var range = document.createRange();
	range.selectNodeContents(box);
	var tops = [];
	Array.prototype.forEach.call(range.getClientRects(), function (r) {
		var top = Math.round(r.top);
		if (tops.indexOf(top) < 0)
			tops.push(top);
	});
	return tops.length;
}
check('preserve-breaks nowrap lines', lines('white-space-collapse: preserve-breaks; text-wrap-mode: nowrap'), 2);
check('break-spaces nowrap lines', lines('white-space-collapse: break-spaces; text-wrap-mode: nowrap'), 2);
check('nowrap lines', lines('text-wrap: nowrap'), 1);
check('normal lines wrap', lines('white-space: normal') >= 2, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
