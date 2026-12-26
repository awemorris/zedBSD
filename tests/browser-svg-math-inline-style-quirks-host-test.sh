#!/bin/sh
# Checks that non-HTML elements (SVG and MathML) accept unitless lengths and
# hashless hex colors on inline style attributes and CSSOM style writes in
# standards-mode documents, including after var() substitution, while HTML
# elements, style sheets, animations, CSS.supports(), and unknown namespaces
# reject them, and that inline style caches separate modes in both orders.
# Last line: browser-svg-math-inline-style-quirks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-math-inline-style-quirks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-math-inline-style-quirks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/svg-math-inline-quirks.XXXXXX") || exit 1
fi

cat > "$work/order-html-first.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG MathML inline style quirks (HTML first)</title>
<style>
:root { --a: 33; --h: ff0000; --c123: 123; --c1e3: 1e3; }
.sheet-lit { width: 33; color: 00ff00; }
.sheet-var { width: var(--a); color: var(--h); }
@keyframes kq { from { width: 33; color: 00ff00; } to { width: 44; color: 0000ff; } }
.anim-kf { animation: kq 10s linear paused; }
</style>
<body>
<div id="cache_h" style="width:33;color:00ff00"></div>
<svg id="cache_s" style="width:33;color:00ff00"></svg>
<svg id="s_sheet_lit" class="sheet-lit"></svg>
<svg id="s_sheet_var" class="sheet-var"></svg>
<svg id="s_kf" class="anim-kf"></svg>
<svg id="s_lit" style="width:33"></svg>
<svg id="s_var" style="width:var(--a)"></svg>
<svg id="s_max_on" style="width:var(--a);max-width:20"></svg>
<svg id="s_max_lit" style="width:40;max-width:12"></svg>
<svg id="s_var_calc" style="width:calc(var(--a))"></svg>
<svg id="s_calc_lit" style="width:calc(33)"></svg>
<svg id="s_props" style="margin:1 2 3 4;padding:5 6;font-size:30;top:-12.5;border-style:solid;border-width:2;border-spacing:3 4;min-width:9;max-height:8;color:00ff00;background-color:var(--h);letter-spacing:4;background-position:10 20;clip:rect(1, 2, 3, 4);border-radius:5;outline-style:solid;outline-width:7;outline-color:00ff00;border:3 solid red;background-position-x:10"></svg>
<svg id="s_colors" style="color:123;border-top-color:f00;border-right-color:0f0;border-bottom-color:1e3;border-left-color:f00f"></svg>
<svg id="s_colors_var" style="color:var(--c123);background-color:var(--c1e3)"></svg>
<svg id="s_num_forms" style="width:1e1;height:.5;min-width:+10;margin-left:-7;padding-top:3 !important"></svg>
<svg><g id="s_g" style="font-size:30;color:var(--h)"></g><foreignObject width="100" height="50"><div id="fo_div" style="width:33;font-size:30;color:00ff00"></div></foreignObject></svg>
<math id="m_lit" style="width:33;margin-left:7;font-size:30;color:00ff00;display:block"></math>
<svg id="s_setprop"></svg>
<svg id="s_csstext"></svg>
<svg id="s_propwrite"></svg>
<svg id="s_setattr"></svg>
<div id="h_cssom"></div>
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

// Memo check: HTML write first, then SVG write with identical declaration.
h_cssom.style.width = '33';
h_cssom.style.color = '00ff00';
h_cssom.style.setProperty('margin-left', '7');
check('h_cssom.cssText', h_cssom.style.cssText, '');

s_propwrite.style.width = '33';
s_propwrite.style.color = '123';
s_csstext.style.cssText = 'width:33;color:00ff00';
s_setprop.style.setProperty('width', 'var(--a)');
s_setprop.style.setProperty('color', '00ff00');
s_setattr.setAttribute('style', 'width:33');

// Cache separation (HTML first, SVG second) for both cascade and style_memo.
check('cache_h.width', getComputedStyle(cache_h).width === '33px', false);
check('cache_h.color', getComputedStyle(cache_h).color, 'rgb(0, 0, 0)');
check('cache_h.cssText', cache_h.style.cssText, '');
check('cache_s.width', getComputedStyle(cache_s).width, '33px');
check('cache_s.color', getComputedStyle(cache_s).color, 'rgb(0, 255, 0)');
check('cache_s.cssText', cache_s.style.cssText, 'width: 33px; color: rgb(0, 255, 0);');

// Sheets and keyframes must stay standard.
check('sheet_lit.width', getComputedStyle(s_sheet_lit).width, '300px');
check('sheet_lit.color', getComputedStyle(s_sheet_lit).color, 'rgb(0, 0, 0)');
check('sheet_var.width', getComputedStyle(s_sheet_var).width, '300px');
check('sheet_var.color', getComputedStyle(s_sheet_var).color, 'rgb(0, 0, 0)');
check('keyframes.width', getComputedStyle(s_kf).width, '300px');
check('keyframes.color', getComputedStyle(s_kf).color, 'rgb(0, 0, 0)');

// element.animate() and CSS.supports() must stay standard.
var anim = s_lit.animate([{ width: '55', color: '00ff00' }, { width: '66', color: '0000ff' }], { duration: 1000, fill: 'forwards' });
anim.currentTime = 500;
check('animate.width', getComputedStyle(s_lit).width, '33px');
check('css.supports.2arg.len', CSS.supports('width', '33'), false);
check('css.supports.2arg.col', CSS.supports('color', '00ff00'), false);
check('css.supports.1arg.len', CSS.supports('(width: 33)'), false);
check('css.supports.1arg.col', CSS.supports('(color: 00ff00)'), false);

// Core SVG cases.
check('s_lit.width', getComputedStyle(s_lit).width, '33px');
check('s_lit.cssText', s_lit.style.cssText, 'width: 33px;');
check('s_lit.attr', s_lit.getAttribute('style'), 'width:33');
check('s_var.width', getComputedStyle(s_var).width, '33px');
check('s_var.cssText', s_var.style.cssText, 'width: var(--a);');
check('s_max_on.width', getComputedStyle(s_max_on).width, '20px');
check('s_max_on.maxWidth', getComputedStyle(s_max_on).maxWidth, '20px');
check('s_max_lit.width', getComputedStyle(s_max_lit).width, '12px');
check('s_max_lit.maxWidth', getComputedStyle(s_max_lit).maxWidth, '12px');
check('s_var_calc.width', getComputedStyle(s_var_calc).width, '300px');
check('s_calc_lit.width', getComputedStyle(s_calc_lit).width, '300px');

// Property list and rejected properties.
var sp = getComputedStyle(s_props);
check('props.marginTop', sp.marginTop, '1px');
check('props.marginRight', sp.marginRight, '2px');
check('props.marginBottom', sp.marginBottom, '3px');
check('props.marginLeft', sp.marginLeft, '4px');
check('props.paddingTop', sp.paddingTop, '5px');
check('props.paddingRight', sp.paddingRight, '6px');
check('props.fontSize', sp.fontSize, '30px');
check('props.top', sp.top, '-12.5px');
check('props.borderTopWidth', sp.borderTopWidth, '2px');
check('props.minWidth', sp.minWidth, '9px');
check('props.maxHeight', sp.maxHeight, '8px');
check('props.color', sp.color, 'rgb(0, 255, 0)');
check('props.backgroundColor', sp.backgroundColor, 'rgb(255, 0, 0)');
check('props.letterSpacing', sp.letterSpacing, '4px');
check('props.bgPos', sp.backgroundPosition, '10px 20px');
check('props.clip', sp.clip, 'rect(1px, 2px, 3px, 4px)');
check('props.borderRadius.rej', sp.borderTopLeftRadius, '0px');
check('props.outlineWidth.rej', s_props.style.outlineWidth, '');
check('props.outlineColor.rej', s_props.style.outlineColor, '');

// Hashless color forms.
var sc = getComputedStyle(s_colors);
check('colors.123', sc.color, 'rgb(0, 1, 35)');
check('colors.f00', sc.borderTopColor, 'rgb(255, 0, 0)');
check('colors.0f0', sc.borderRightColor, 'rgb(0, 0, 240)');
check('colors.1e3.rej', sc.borderBottomColor, 'rgb(0, 1, 35)');
check('colors.f00f.rej', sc.borderLeftColor, 'rgb(0, 1, 35)');
var scv = getComputedStyle(s_colors_var);
check('colors_var.123', scv.color, 'rgb(0, 1, 35)');
check('colors_var.1e3.rej', scv.backgroundColor, 'rgba(0, 0, 0, 0)');

// Numeric forms and !important.
var sn = getComputedStyle(s_num_forms);
check('num.1e1', sn.width, '10px');
check('num.dot5', sn.height, '0.5px');
check('num.plus10', sn.minWidth, '10px');
check('num.neg7', sn.marginLeft, '-7px');
check('num.imp', sn.paddingTop, '3px');

// SVG child <g>, foreignObject HTML <div>, MathML <math>.
check('s_g.fontSize', getComputedStyle(s_g).fontSize, '30px');
check('s_g.color', getComputedStyle(s_g).color, 'rgb(255, 0, 0)');
check('fo_div.width.rej', getComputedStyle(fo_div).width === '33px', false);
check('fo_div.cssText.rej', fo_div.style.cssText, '');
check('m_lit.width', getComputedStyle(m_lit).width, '33px');
check('m_lit.marginLeft', getComputedStyle(m_lit).marginLeft, '7px');
check('m_lit.fontSize', getComputedStyle(m_lit).fontSize, '30px');
check('m_lit.color', getComputedStyle(m_lit).color, 'rgb(0, 255, 0)');

// CSSOM writes on SVG.
check('s_propwrite.width', getComputedStyle(s_propwrite).width, '33px');
check('s_propwrite.color', getComputedStyle(s_propwrite).color, 'rgb(0, 1, 35)');
check('s_propwrite.cssText', s_propwrite.style.cssText, 'width: 33px; color: rgb(0, 1, 35);');
check('s_csstext.width', getComputedStyle(s_csstext).width, '33px');
check('s_csstext.color', getComputedStyle(s_csstext).color, 'rgb(0, 255, 0)');
check('s_csstext.cssText', s_csstext.style.cssText, 'width: 33px; color: rgb(0, 255, 0);');
check('s_setprop.width', getComputedStyle(s_setprop).width, '33px');
check('s_setprop.color', getComputedStyle(s_setprop).color, 'rgb(0, 255, 0)');
check('s_setattr.width', getComputedStyle(s_setattr).width, '33px');
check('s_setattr.cssText', s_setattr.style.cssText, 'width: 33px;');

// cloneNode on SVG and HTML.
var s_clone = s_lit.cloneNode(true);
document.body.appendChild(s_clone);
check('clone.svg.width', getComputedStyle(s_clone).width, '33px');
check('clone.svg.cssText', s_clone.style.cssText, 'width: 33px;');
var h_clone = cache_h.cloneNode(true);
document.body.appendChild(h_clone);
check('clone.html.width.rej', getComputedStyle(h_clone).width === '33px', false);
check('clone.html.cssText.rej', h_clone.style.cssText, '');

// adoptNode from another document.
var otherDoc = document.implementation.createHTMLDocument('other');
var extSvg = otherDoc.createElementNS('http://www.w3.org/2000/svg', 'svg');
extSvg.setAttribute('style', 'width:33;color:00ff00');
var adoptedSvg = document.adoptNode(extSvg);
document.body.appendChild(adoptedSvg);
check('adopt.svg.width', getComputedStyle(adoptedSvg).width, '33px');
check('adopt.svg.color', getComputedStyle(adoptedSvg).color, 'rgb(0, 255, 0)');
check('adopt.svg.cssText', adoptedSvg.style.cssText, 'width: 33px; color: rgb(0, 255, 0);');
var extDiv = otherDoc.createElement('div');
extDiv.setAttribute('style', 'width:33;color:00ff00');
var adoptedDiv = document.adoptNode(extDiv);
document.body.appendChild(adoptedDiv);
check('adopt.html.width.rej', getComputedStyle(adoptedDiv).width === '33px', false);
check('adopt.html.cssText.rej', adoptedDiv.style.cssText, '');

// Unknown namespace must not get quirks.
var unk = document.createElementNS('http://example.invalid/ns', 'box');
unk.setAttribute('style', 'width:33;color:00ff00');
document.body.appendChild(unk);
check('unknown_ns.width.rej', getComputedStyle(unk).width === '33px', false);
check('unknown_ns.color.rej', getComputedStyle(unk).color, 'rgb(0, 0, 0)');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

cat > "$work/order-svg-first.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>SVG MathML inline style quirks (SVG first)</title>
<body>
<svg id="cache_s" style="width:33;color:00ff00"></svg>
<div id="cache_h" style="width:33;color:00ff00"></div>
<svg id="s_memo"></svg>
<div id="h_memo"></div>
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

// SVG first in both cascade hint cache and style_memo, then HTML with identical text.
check('svg_first.s.width', getComputedStyle(cache_s).width, '33px');
check('svg_first.s.color', getComputedStyle(cache_s).color, 'rgb(0, 255, 0)');
check('svg_first.s.cssText', cache_s.style.cssText, 'width: 33px; color: rgb(0, 255, 0);');
check('svg_first.h.width.rej', getComputedStyle(cache_h).width === '33px', false);
check('svg_first.h.color.rej', getComputedStyle(cache_h).color, 'rgb(0, 0, 0)');
check('svg_first.h.cssText.rej', cache_h.style.cssText, '');

s_memo.style.width = '33';
s_memo.style.color = '00ff00';
h_memo.style.width = '33';
h_memo.style.color = '00ff00';
check('svg_first.s_memo.cssText', s_memo.style.cssText, 'width: 33px; color: rgb(0, 255, 0);');
check('svg_first.h_memo.cssText.rej', h_memo.style.cssText, '');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

out1=$("$browser" --run --settle-ms=500 "$work/order-html-first.html" 2>&1)
rc1=$?
out2=$("$browser" --run --settle-ms=500 "$work/order-svg-first.html" 2>&1)
rc2=$?

printf '%s\n' "$out1"
printf '%s\n' "$out2"

if [ "$rc1" -eq 0 ] && [ "$rc2" -eq 0 ] &&
   printf '%s\n' "$out1" | grep -q '^DONE PASS$' &&
   printf '%s\n' "$out2" | grep -q '^DONE PASS$'; then
	echo "$name: PASS"
	exit 0
fi

echo "$name: FAIL"
exit 1
