#!/bin/sh
# Checks CSS math function constant folding, clamp(none), border-width
# percentage rejection, relative/percentage round/mod/rem, typed/substituted
# attr() including cycles and URL security tainting, and list-style-image
# image-set().  On the Linux host, no other site.
# Last line: browser-math-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-math-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-math-attr}
name=browser-math-attr-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
#box { width: 215px; font-size: 10px; }
#bw0 { border-top-style: solid; border-top-width: 5px; border-top-width: min(0%); }
#bw1 { border-style: solid; border-width: 5px; border-width: min(1px, 0%); }
#bw2 { border-style: solid; border-width: 5px; border-width: max(0%); }
#bw3 { border-top-style: solid; border-top-width: 5px; border-top-width: clamp(none, 0%, 5px); }
#bw4 { border-top-style: solid; border-top-width: 5px; border-top-width: round(50%, 10px); }
#ow0 { outline-style: solid; outline-width: 5px; outline-width: min(0%); }
#cw0 { column-rule-style: solid; column-rule-width: 5px; column-rule-width: min(0%); }
</style>
<div id="box">
  <div id="t"></div>
  <div id="noneparent" style="display: none;"><div id="none"></div></div>
  <div id="bw0"></div>
  <div id="bw1"></div>
  <div id="bw2"></div>
  <div id="bw3"></div>
  <div id="bw4"></div>
  <div id="ow0"></div>
  <div id="cw0"></div>
  <div id="a1"
    data-s='"hello"'
    data-raw='hello'
    data-c='rgb(0, 128, 0)'
    data-kw='auto'
    data-len='3EM'
    data-empty=''
    data-v='var(--vx)'
    data-u='https://example.com/a.png'
    data-cyc1='attr(data-cyc2 type(*))'
    data-cyc2='attr(data-cyc1 type(*))'
    data-self='var(--self)'
    style='--vx: 42px; --self: attr(data-self type(*), 99px); --u: attr(data-u);'>
  </div>
</div>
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

var t = document.getElementById('t');
var n = document.getElementById('none');

function clean(v) {
	return String(v)
		.replace(/url\("file:\/\/[^"]*\/([^"/]+)"\)/g, 'url("$1")');
}
function specComp(el, prop, val) {
	el.style.cssText = '';
	el.style.setProperty(prop, val);
	return clean(el.style.getPropertyValue(prop)) + ' | ' + clean(getComputedStyle(el).getPropertyValue(prop));
}

/* Q1: list-style-image image-set() */
t.style.cssText = '';
t.style.setProperty('list-style-image', 'image-set(url("a.png") 1x, url("b.png") 2x)');
check('q1:list-style-image-set', clean(getComputedStyle(t).getPropertyValue('list-style-image')), 'image-set(url("a.png") 1dppx, url("b.png") 2dppx)');

/* 2.1: Constant folding & canonicalization */
check('2.1:cos60', specComp(t, 'opacity', 'cos(60deg)'), 'calc(0.5) | 0.5');
check('2.1:tan45', specComp(t, 'opacity', 'tan(45deg)'), 'calc(1) | 1');
check('2.1:sin-op', specComp(t, 'opacity', 'sin(0.5)'), 'calc(0.479426) | 0.479426');
check('2.1:sin-w', specComp(t, 'width', 'calc(sin(30deg) * 100px)'), 'calc(50px) | 50px');
check('2.1:asin', specComp(t, 'rotate', 'asin(0.5)'), 'calc(30deg) | 30deg');
check('2.1:acos', specComp(t, 'rotate', 'acos(0.5)'), 'calc(60deg) | 60deg');
check('2.1:atan', specComp(t, 'rotate', 'atan(1)'), 'calc(45deg) | 45deg');
check('2.1:atan2', specComp(t, 'rotate', 'atan2(10px, 10px)'), 'calc(45deg) | 45deg');
check('2.1:exp-log', specComp(t, 'opacity', 'calc(exp(0) + log(1) - 0.5)'), 'calc(0.5) | 0.5');
check('2.1:pow-sqrt', specComp(t, 'z-index', 'calc(pow(2, 3) + sqrt(9))'), 'calc(11) | 11');
check('2.1:hypot', specComp(t, 'z-index', 'hypot(3, 4)'), 'calc(5) | 5');
check('2.1:abs-sign', specComp(t, 'width', 'calc(abs(-5px) + sign(-5) * 2px)'), 'calc(3px) | 3px');
check('2.1:round-px', specComp(t, 'width', 'round(10px, 6px)'), 'calc(12px) | 12px');
check('2.1:mod-px', specComp(t, 'width', 'mod(10px, 6px)'), 'calc(4px) | 4px');
check('2.1:rem-px', specComp(t, 'margin-left', 'rem(-10px, 6px)'), 'calc(-4px) | -4px');
check('2.1:nan', specComp(t, 'opacity', 'log(-1)'), 'calc(NaN) | 0');
check('2.1:inf', specComp(t, 'opacity', 'calc(1 / 0)'), 'calc(infinity) | 1');
check('2.1:inf-px', specComp(t, 'width', 'calc(1px / 0)'), 'calc(infinity * 1px) | 3.35544e+07px');
check('2.1:nan-deg', specComp(t, 'rotate', 'acos(2)'), 'calc(NaN * 1deg) | 0deg');
check('2.1:em+sin', specComp(t, 'width', 'calc(1em + sin(30deg) * 10px)'), 'calc(1em + 5px) | 15px');
check('2.1:min1', specComp(n, 'width', 'min(10px)'), 'calc(10px) | 10px');
check('2.1:max1pct', specComp(n, 'width', 'max(1% + 1px)'), 'calc(1% + 1px) | calc(1% + 1px)');
check('2.1:order', specComp(n, 'width', 'calc(1px + 10% + 2em)'), 'calc(10% + 2em + 1px) | calc(10% + 21px)');
check('2.1:nestmul', specComp(n, 'width', 'calc(2 * (.2 * min(1em, 2px)))'), 'calc(0.4 * min(1em, 2px)) | 0.8px');
check('2.1:scale-sin', specComp(t, 'transform', 'scale(sin(30deg))'), 'scale(calc(0.5)) | matrix(0.5, 0, 0, 0.5, 0, 0)');
check('2.1:rot-asin', specComp(t, 'transform', 'rotate(asin(0.5))'), 'rotate(calc(30deg)) | matrix(0.866025, 0.5, -0.5, 0.866025, 0, 0)');

/* 2.2: clamp(none), border-width %, round/mod/rem */
check('2.2:clamp-min-none', specComp(t, 'width', 'clamp(none, 1em, 20px)'), 'clamp(none, 1em, 20px) | 10px');
check('2.2:clamp-min-none-cap', specComp(t, 'width', 'clamp(none, 3em, 20px)'), 'clamp(none, 3em, 20px) | 20px');
check('2.2:clamp-max-none', specComp(t, 'width', 'clamp(15px, 1em, none)'), 'clamp(15px, 1em, none) | 15px');
check('2.2:clamp-both-none', specComp(t, 'width', 'clamp(none, 1.5em, none)'), 'clamp(none, 1.5em, none) | 15px');
check('2.2:clamp-min-none-pct', specComp(n, 'width', 'clamp(none, 10%, 20px)'), 'clamp(none, 10%, 20px) | min(10%, 20px)');
check('2.2:clamp-max-none-pct', specComp(n, 'width', 'clamp(10px, 10%, none)'), 'clamp(10px, 10%, none) | max(10px, 10%)');
check('2.2:clamp-const-none', specComp(t, 'width', 'clamp(none, 10px, 20px)'), 'calc(10px) | 10px');
check('2.2:clamp-val-none-bad', String(CSS.supports('width', 'clamp(10px, none, 20px)')), 'false');

check('2.2:bw0', getComputedStyle(document.getElementById('bw0')).borderTopWidth, '5px');
check('2.2:bw1', getComputedStyle(document.getElementById('bw1')).borderTopWidth, '5px');
check('2.2:bw2', getComputedStyle(document.getElementById('bw2')).borderTopWidth, '5px');
check('2.2:bw3', getComputedStyle(document.getElementById('bw3')).borderTopWidth, '5px');
check('2.2:bw4', getComputedStyle(document.getElementById('bw4')).borderTopWidth, '5px');
check('2.2:ow0', getComputedStyle(document.getElementById('ow0')).outlineWidth, '5px');
check('2.2:cw0', getComputedStyle(document.getElementById('cw0')).columnRuleWidth, '5px');
check('2.2:bw-sup-min', String(CSS.supports('border-width', 'min(0%)')), 'false');
check('2.2:bw-sup-round', String(CSS.supports('border-top-width', 'round(50%, 10px)')), 'false');

check('2.2:round-em', specComp(t, 'width', 'round(1.5em, 1em)'), 'round(1.5em, 1em) | 20px');
check('2.2:round-up-em', specComp(t, 'width', 'round(up, 1.4em, 1em)'), 'round(up, 1.4em, 1em) | 20px');
check('2.2:round-down-em', specComp(t, 'width', 'round(down, 1.6em, 1em)'), 'round(down, 1.6em, 1em) | 10px');
check('2.2:round-zero-em', specComp(t, 'margin-left', 'round(to-zero, -1.6em, 1em)'), 'round(to-zero, -1.6em, 1em) | -10px');
check('2.2:mod-em', specComp(t, 'width', 'mod(10em, 3em)'), 'mod(10em, 3em) | 10px');
check('2.2:rem-em', specComp(t, 'margin-left', 'rem(-10em, 3em)'), 'rem(-10em, 3em) | -10px');
check('2.2:round-pct', specComp(t, 'width', 'round(50%, 10px)'), 'round(50%, 10px) | 110px');
check('2.2:mod-pct', specComp(t, 'width', 'mod(50%, 10px)'), 'mod(50%, 10px) | 7.5px');
check('2.2:rem-pct', specComp(t, 'width', 'rem(50%, 10px)'), 'rem(50%, 10px) | 7.5px');

/* 2.3: attr() */
var a1 = document.getElementById('a1');
function aTest(prop, val) {
	a1.style.setProperty(prop, '');
	a1.style.setProperty(prop, val);
	return getComputedStyle(a1).getPropertyValue(prop);
}
check('2.3:str-quoted', aTest('content', 'attr(data-s type(<string>))'), '"hello"');
check('2.3:str-raw-bad', aTest('content', 'attr(data-raw type(<string>), "fb")'), '"fb"');
check('2.3:unclosed-eof', aTest('color', 'attr(data-c type(<color>'), 'rgb(0, 128, 0)');
check('2.3:literal-or-len', aTest('flex-basis', 'attr(data-kw type(auto | <length>))'), 'auto');
check('2.3:var-in-attr', aTest('width', 'attr(data-v type(*))'), '42px');
check('2.3:cycle-attr', aTest('width', 'attr(data-cyc1 type(*), 10px)'), '215px');
check('2.3:cycle-var-empty', getComputedStyle(a1).getPropertyValue('--self').trim(), '');
check('2.3:cycle-var', aTest('width', 'var(--self)'), '215px');
check('2.3:missing-fb', aTest('content', 'attr(data-missing, "Fallback")'), '"Fallback"');
check('2.3:empty-nofb', aTest('content', 'attr(data-empty, "Fallback")'), '""');
check('2.3:invalid-fb', aTest('content', 'attr(data-missing, 123px)'), 'normal');
a1.style.setProperty('--lu', 'attr(data-len type(<length>))');
check('2.3:upper-unit', getComputedStyle(a1).getPropertyValue('--lu').trim(), '3em');
check('2.3:upper-unit-width', aTest('width', 'attr(data-len type(<length>))'), '30px');

/* 2.3: security tainting */
check('2.3:sec-url', aTest('background-image', 'url(attr(data-u))'), 'none');
check('2.3:sec-type-url', aTest('background-image', 'attr(data-u type(<url>))'), 'none');
check('2.3:sec-imgset', aTest('background-image', 'image-set(attr(data-u) 1x)'), 'none');
check('2.3:sec-var-url', aTest('background-image', 'var(--u)'), 'none');
check('2.3:sec-var-imgset', aTest('background-image', 'image-set(var(--u) 1x)'), 'none');
check('2.3:sec-mask-imgset', aTest('mask-image', 'image-set(attr(data-u) 1x)'), 'none');
check('2.3:sec-list-url', aTest('list-style-image', 'attr(data-u type(<url>))'), 'none');
check('2.3:sec-content-str', aTest('content', 'attr(data-u)'), '"https://example.com/a.png"');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "file://$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
