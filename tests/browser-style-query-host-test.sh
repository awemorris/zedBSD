#!/bin/sh
# Checks what style() of a container condition and of if() answers: the value
# the query asks for is computed where the property's value is asked and compared
# with it (CSS Conditional 5, evaluating style features; CSS Values 5, if()), a
# range compares the numbers its sides compute to (CSS Conditional 5,
# <style-range>), a query that cannot be read leaves the whole condition
# unknown, and conditionText writes the condition back (CSSOM).
# Last line: browser-style-query-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-style-query-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-style-query.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-style-query-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>style queries</title>
<style>
@property --len { syntax: "<length>"; inherits: false; initial-value: 10px; }
@property --ilen { syntax: "<length>"; inherits: true; initial-value: 10px; }
@property --col { syntax: "<color>"; inherits: false; initial-value: red; }
#pseudo::before { content: "x"; }
</style>
<style id="rules"></style>
<body>
<div id="g"><div id="c" data-n="4"><div id="t" data-n="9"></div></div></div>
<div id="p"><div id="e" data-n="7"></div></div>
<div id="pp"><div id="pseudo"></div></div>
<script>
var g = document.getElementById('g');
var c = document.getElementById('c');
var t = document.getElementById('t');
var p = document.getElementById('p');
var e = document.getElementById('e');
var pp = document.getElementById('pp');
var pseudo = document.getElementById('pseudo');
var rules = document.getElementById('rules');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* A container condition: c is the container asked, g its parent. */
function container(query, gStyle, cStyle, want) {
	g.style.cssText = gStyle;
	c.style.cssText = cStyle;
	rules.textContent = '@container style(' + query + ') { #t { --hit: yes } }';
	var yes = getComputedStyle(t).getPropertyValue('--hit');
	rules.textContent = '@container not style(' + query + ') { #t { --hit: yes } }';
	var no = getComputedStyle(t).getPropertyValue('--hit');
	rules.textContent = '';
	check('container style(' + query + ') [' + gStyle + '|' + cStyle + ']', yes + '/' + no, want ? 'yes/' : '/yes');
}

/* An if() in a custom property: e is the element, p its parent. */
function conditional(query, pStyle, eStyle, want) {
	p.style.cssText = pStyle;
	e.style.cssText = eStyle + '; --r: if(style(' + query + '): yes; else: no)';
	check('if style(' + query + ') [' + pStyle + '|' + eStyle + ']', getComputedStyle(e).getPropertyValue('--r'), want ? 'yes' : 'no');
}

/* A condition with a query that cannot be read holds neither as it is nor negated. */
function unknown(query, cStyle) {
	c.style.cssText = cStyle;
	rules.textContent = '@container style(' + query + ') { #t { --hit: yes } }';
	var yes = getComputedStyle(t).getPropertyValue('--hit');
	rules.textContent = '@container not style(' + query + ') { #t { --hit: yes } }';
	var no = getComputedStyle(t).getPropertyValue('--hit');
	rules.textContent = '';
	check('unknown style(' + query + ') [' + cStyle + ']', yes + '/' + no, '/');
}

/* How a container condition is written back. */
function serialized(prelude, want) {
	rules.textContent = '@container ' + prelude + ' { }';
	var rule = rules.sheet.cssRules[0];
	check('conditionText of ' + prelude, rule ? rule.conditionText : 'no rule', want);
	rules.textContent = '';
}

/* The value the element has: its own, else the registration's initial one, else none. */
container('--x: a', '', '--x: a', true);
container('--len: 10px', '', '', true);
container('--x: a', '', '', false);

/* !important, var(). */
container('--x: a !important', '', '--x: a', true);
container('--x: var(--y)', '', '--x: a; --y: a', true);
container('--nox: var(--unknown)', '', '', true);
container('--x: var(--unknown)', '', '--x: a', false);

/* initial. */
container('--x: initial', '', '', true);
container('--x: initial', '', '--x: a', false);
container('--len: initial', '', '', true);
container('--len: initial', '', '--len: 20px', false);

/* inherit takes the value of the container's parent. */
container('--x: inherit', '--x: a', '--x: a', true);
container('--x: inherit', '--x: b', '--x: a', false);
container('--x: inherit', '', '--x: a', false);
container('--x: inherit', '', '', true);
container('--len: inherit', '--len: 20px', '--len: 20px', true);
container('--len: inherit', '', '', true);

/* unset: initial for a registered property that does not inherit, else inherit. */
container('--len: unset', '--len: 30px', '--len: 10px', true);
container('--ilen: unset', '--ilen: 30px', '--ilen: 30px', true);
container('--x: unset', '--x: a', '--x: a', true);
container('--x: unset', '--x: a', '--x: b', false);

/* revert and its kin match nothing. */
container('--x: revert', '', '--x: revert', false);
container('--x: revert-layer', '', '--x: revert-layer', false);
container('--x: revert-rule', '', '--x: a', false);

/* A registered property's syntax and computed value. */
container('--len: red', '', '--len: 10px', false);
container('--len: 0.5em', '', 'font-size: 20px; --len: 10px', true);
container('--len: 10px', '', 'font-size: 20px; --len: 0.5em', true);
container('--len: 2rem', '', '--len: 32px', true);
container('--len: 1lh', '', 'line-height: 30px; --len: 30px', true);
container('--len: 10vw', '', '--len: 80px', true);
container('--len: 50cqi', 'width: 200px; container-type: inline-size', '--len: 100px', true);
container('--col: black', '', 'color-scheme: dark; --col: light-dark(white, black)', true);
container('--col: white', '', 'color-scheme: dark; --col: light-dark(white, black)', false);
container('--col: white', '', 'color-scheme: light; --col: light-dark(white, black)', true);
container('--col: canvas', '', 'color-scheme: dark; --col: canvas', true);
c.style.cssText = 'color-scheme: dark; --col: light-dark(white, black)';
check('computed light-dark() in a dark element', getComputedStyle(c).getPropertyValue('--col'), 'rgb(0, 0, 0)');

/* Others as written: numbers and spaces of the same length, an empty value. */
container('--x: 100.00', '', '--x: 100.00', true);
container('--x: 100.0', '', '--x: 100.00', false);
container('--x: 100', '', '--x: 100.00', false);
container('--x: a b', '', '--x: a   b', false);
container('--x: ', '', '--x: ', true);
container('--x: ', '', '--x: a', false);

/* The name alone. */
container('--x', '', '--x: a', true);
container('--x', '', '', false);
container('--x', '', '--x: initial', false);
container('--len', '', '', false);
container('--len', '', '--len: 20px', true);
container('--len', '', '--len: 10px', false);
container('--len', '', 'font-size: 20px; --len: 0.5em', false);

/* The same in if(). */
conditional('--x: a', '', '--x: a', true);
conditional('--len: 10px', '', '', true);
conditional('--x: a', '', '', false);
conditional('--x: a !important', '', '--x: a', true);
conditional('--x: var(--y)', '', '--x: a; --y: a', true);
conditional('--nox: var(--unknown)', '', '', false);
conditional('--nox: initial', '', '', true);
conditional('--x: inherit', '--x: a', '--x: a', true);
conditional('--x: inherit', '--x: a', '--x: b', false);
conditional('--x: inherit', '', '', true);
conditional('--len: unset', '--len: 30px', '--len: 10px', true);
conditional('--x: revert', '', '--x: revert', false);
conditional('--len: red', '', '--len: 10px', false);
conditional('--len: 3px', '', '--len: calc(1px + 2px)', true);
conditional('--col: green', '', '--col: rgb(0, 128, 0)', true);
conditional('--len: 1em', '', '--len: 16px', false);
conditional('--x: 100.0', '', '--x: 100.00', false);
conditional('--x', '', '--x: a', true);
conditional('--len', '', '', false);
conditional('--len', '', '--len: 20px', true);

/* inherit in an if() of an ordinary property: the parent's value. */
var colored = 'color: if(style(--x: inherit): rgb(0, 128, 0); else: rgb(255, 0, 0))';
var green = 'rgb(0, 128, 0)';
var red = 'rgb(255, 0, 0)';
p.style.cssText = '--x: a';
e.style.cssText = colored;
check('color: inherit, the parent has the value', getComputedStyle(e).color, green);
e.style.cssText = '--x: b; ' + colored;
check('color: inherit, another value than the parent', getComputedStyle(e).color, red);
p.style.cssText = '';
e.style.cssText = colored;
check('color: inherit, neither has it', getComputedStyle(e).color, green);
e.style.cssText = '--x: a; ' + colored;
check('color: inherit, only the element has it', getComputedStyle(e).color, red);
pp.style.cssText = '';
pseudo.style.cssText = '--x: a';
rules.textContent = '#pseudo::before { ' + colored + ' }';
check('color: inherit in ::before, of the element', getComputedStyle(pseudo, '::before').color, green);
rules.textContent = '#pseudo::before { --x: b; ' + colored + ' }';
check('color: inherit in ::before, another value', getComputedStyle(pseudo, '::before').color, red);
rules.textContent = '';

/* Ranges: each side's number, of one type on both sides of a comparison. */
container('--x >= 3', '', '--x: 3', true);
container('--x > 3', '', '--x: 3', false);
container('3 < --x <= 5', '', '--x: 5', true);
container('3 < --x < 5', '', '--x: 5', false);
container('5 >= --x > 3', '', '--x: 4', true);
container('0 = 0px', '', '', true);
container('0 = 0deg', '', '', false);
container('3px > 3', '', '', false);
container('1px >= 1%', '', '', false);
container('3turn > 3deg', '', '', true);
container('1s <= 1000ms', '', '', true);
container('3dppx > 96dpi', '', '', true);
container('--x + 1 >= --y', '', '--x: 5; --y: 3', false);
container('calc(var(--x) + 1) >= --y', '', '--x: 5; --y: 3', true);
container('--x < initial', '', '--x: 1', false);
container('--len < 20px', '', 'font-size: 20px; --len: 0.5em', true);
container('1em > 15px', '', 'font-size: 20px', true);
container('--col > 1', '', '', false);
container('--nox >= 0', '', '', false);
container('0px <= env(safe-area-inset-top)', '', '', true);
container('(--x > 1) and (--x < 5)', '', '--x: 3', true);
container('not (--x > 5)', '', '--x: 3', true);
container('(--x: 3) or (--x > 9)', '', '--x: 3', true);

/* attr() in a container condition reads the container's attribute, in if() the element's. */
container('attr(data-n type(<number>)) = 4', '', '', true);
container('--x: attr(data-n)', '', '--x: "4"', true);
conditional('attr(data-n type(<number>)) = 7', '', '', true);

/* Ranges in if(). */
conditional('--x >= 3', '', '--x: 3', true);
conditional('10px < --len', '', '--len: 20px', true);
conditional('--x > 3', '', '--x: 3', false);
conditional('5 > 3 !', '', '', false);
conditional('(--x > 1) and (--x: 3)', '', '--x: 3', true);

/* What cannot be read. */
unknown('--x: a;', '--x: a');
unknown('--x: a !', '--x: a');
unknown('style(--x)', '--x: a');
unknown('not style(--x)', '--x: a');
unknown('color: red', '');
unknown('(--x: a) or (color: red)', '--x: a');
unknown('1px < 2px > 1px', '');
unknown('< 3px', '');
unknown('1px ! < 3px', '');
unknown('1 = 1 = 1', '');

/* Written back. */
serialized('style(        --foo:bar)', 'style(--foo: bar)');
serialized('STyle(--foo:    )', 'style(--foo: )');
serialized('style(  ( --FOO: BAR) OR ( prop: val  ) )', 'style((--FOO: BAR) or ( prop: val  ))');
serialized('style(100px  >= --a >10px)', 'style(100px >= --a > 10px)');
serialized('style( not  ( (--a  <  1) ) )', 'style(not ((--a < 1)))');
serialized('style(--x:2.100  )', 'style(--x: 2.100)');
serialized('card style((--a) and (--b: c))', 'card style((--a) and (--b: c))');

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
