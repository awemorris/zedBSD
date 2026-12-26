#!/bin/sh
# Checks cqi/cqb writing-mode axis resolution, inline-size container axis
# selection in vertical writing modes, nested containers, dynamic writing-mode
# changes, and keyframes (CSS Conditional Rules 5 section 5).
# Last line: browser-container-logical-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-container-logical-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-container-logical-units.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-container-logical-units-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>cqi cqb axes</title>
<style>body{margin:0}</style>
<body>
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

var f = document.createElement('iframe');
f.style.cssText = 'width:800px;height:600px;border:0';
document.body.append(f);
var fd = f.contentDocument;
fd.body.style.margin = 0;
fd.body.innerHTML = '<div id="o"></div>';
var fo = fd.getElementById('o');
function q(id) { return fd.getElementById(id); }
function g(e) { return f.contentWindow.getComputedStyle(e); }

function evalUnits(containerMode, containerType, itemMode) {
	fo.innerHTML = '<div style="width:200px;height:100px;container-type:' + containerType + ';writing-mode:' + containerMode + '"><div id="t" style="writing-mode:' + itemMode + '"></div></div>';
	var e = q('t');
	return ['10cqi', '10cqb', '10cqw', '10cqh', '10cqmin', '10cqmax', 'calc(10cqi + 1px)', 'calc(10cqb + 1px)', 'calc(10cqi + 10cqw)', 'max(10cqi, 1px)'].map(function(v) {
		e.style.width = '';
		e.style.width = v;
		return g(e).width;
	}).join(' ');
}

/* Target cases: vertical item in size/inline-size containers, vertical inline-size container. */
check('htb size item vrl', evalUnits('horizontal-tb', 'size', 'vertical-rl'),
	'10px 20px 20px 10px 10px 20px 11px 21px 30px 10px');
check('htb inline-size item vrl', evalUnits('horizontal-tb', 'inline-size', 'vertical-rl'),
	'60px 20px 20px 60px 20px 60px 61px 21px 80px 60px');
check('vrl inline-size item htb', evalUnits('vertical-rl', 'inline-size', 'horizontal-tb'),
	'80px 10px 80px 10px 10px 80px 81px 11px 160px 80px');
check('vrl inline-size item vrl', evalUnits('vertical-rl', 'inline-size', 'vertical-rl'),
	'10px 80px 80px 10px 10px 80px 11px 81px 90px 10px');
check('vlr inline-size item vrl', evalUnits('vertical-lr', 'inline-size', 'vertical-rl'),
	'10px 80px 80px 10px 10px 80px 11px 81px 90px 10px');

/* Nested inner vertical inline-size + outer horizontal size container. */
fo.innerHTML = '<div style="width:300px;height:150px;container-type:size"><div style="width:200px;height:100px;container-type:inline-size;writing-mode:vertical-rl"><div id="t"></div></div></div>';
var nt = q('t');
var nestedRes = ['10cqi', '10cqb', '10cqw', '10cqh', '10cqmin', '10cqmax'].map(function(v) {
	nt.style.width = v;
	return g(nt).width;
}).join(' ');
check('inner and outer containers', nestedRes, '10px 30px 30px 10px 10px 30px');

/* font-size, padding, transform with inherited vertical-rl. */
fo.innerHTML = '<div style="writing-mode:vertical-rl;width:200px;height:100px;container-type:size"><div id="t" style="font-size:10cqi;padding:10cqi;transform:translateX(10cqi)"></div></div>';
var fc = g(q('t'));
check('font-size padding transform cqi', fc.fontSize + ' ' + fc.paddingLeft + ' ' + fc.transform, '10px 10px matrix(1, 0, 0, 1, 10, 0)');

/* No container fallback to viewport in vertical-rl. */
fo.innerHTML = '<div id="t" style="writing-mode:vertical-rl"></div>';
var nc = q('t');
var noCont = ['10cqi', '10cqb', '10cqw', '10cqh', '10vi', '10vb', 'calc(10vi + 1px)'].map(function(v) {
	nc.style.width = '';
	nc.style.width = v;
	return g(nc).width;
}).join(' ');
check('no container vertical-rl', noCont, '60px 80px 80px 60px 60px 80px 61px');

/* Negative/non-target case 1: horizontal-tb container and item unchanged. */
check('htb size item htb', evalUnits('horizontal-tb', 'size', 'horizontal-tb'),
	'20px 10px 20px 10px 10px 20px 21px 11px 40px 20px');
check('htb inline-size item htb', evalUnits('horizontal-tb', 'inline-size', 'horizontal-tb'),
	'20px 60px 20px 60px 20px 60px 21px 61px 40px 20px');

/* Negative/non-target case 2: cqw and cqh stay physical even in vertical-rl. */
fo.innerHTML = '<div style="width:200px;height:100px;container-type:size;writing-mode:vertical-rl"><div id="t" style="writing-mode:vertical-rl"></div></div>';
var ph = q('t');
ph.style.width = '10cqw';
var pw = g(ph).width;
ph.style.width = '10cqh';
var phh = g(ph).width;
check('cqw cqh physical in vertical-rl', pw + ' ' + phh, '20px 10px');

/* Negative/non-target case 3: dynamic writing-mode changes on container and item. */
fo.innerHTML = '<div id="c" style="width:200px;height:100px;container-type:size"><div id="t" style="width:10cqi"></div></div>';
var ct = q('t');
var cBefore = g(ct).width;
q('c').style.writingMode = 'vertical-rl';
var cAfter = g(ct).width;
check('container turns vertical-rl', cBefore + ' ' + cAfter, '20px 10px');

fo.innerHTML = '<div style="width:200px;height:100px;container-type:size"><div id="t" style="width:10cqi"></div></div>';
var it = q('t');
var iBefore = g(it).width;
it.style.writingMode = 'vertical-rl';
var iAfter = g(it).width;
check('item turns vertical-rl', iBefore + ' ' + iAfter, '20px 10px');

/* Negative/non-target case 4: keyframes with cqi in vertical-rl. */
fo.innerHTML = '<style>@keyframes kq{from{margin-left:0}to{margin-left:10cqi}}</style><div style="width:200px;height:100px;container-type:size;writing-mode:vertical-rl"><div id="t" style="animation:kq 1s linear -0.5s paused"></div></div>';
check('keyframes cqi vertical-rl', g(q('t')).marginLeft, '5px');

/* A vertical container of its inline size alone, whose height a script changes. */
fo.innerHTML = '<div id="c" style="width:200px;height:100px;container-type:inline-size;writing-mode:vertical-rl"><div id="t" style="padding-left:10cqi;padding-right:10cqh"></div></div>';
var hc = g(q('t'));
var hBefore = hc.paddingLeft + ' ' + hc.paddingRight;
q('c').style.height = '330px';
check('vertical container grows', hBefore + ' | ' + hc.paddingLeft + ' ' + hc.paddingRight, '10px 10px | 33px 33px');

/* The element's own writing mode decides for its font size and line height too. */
fo.innerHTML = '<div style="width:200px;height:100px;container-type:size"><div id="t" style="writing-mode:vertical-rl;font-size:20cqi;line-height:max(20cqb,1px);letter-spacing:1em"></div></div>';
var ow = g(q('t'));
check('own writing mode font-size', ow.fontSize + ' ' + ow.lineHeight + ' ' + ow.letterSpacing, '20px 40px 20px');

/* A registered custom property computes vi and vb, on the axes of the element. */
fo.innerHTML = '<style>@property --len{syntax:"<length>";inherits:false;initial-value:0px}</style><div id="t"></div>';
var rg = q('t');
check('registered vi vb', ['horizontal-tb', 'vertical-rl'].map(function(w) {
	rg.style.writingMode = w;
	return ['5vi', '5vb', 'calc(5vi + 1px)', 'min(5vb, 90px)'].map(function(v) {
		rg.style.setProperty('--len', v);
		return g(rg).getPropertyValue('--len');
	}).join(' ');
}).join(' | '), '40px 30px 41px 30px | 30px 40px 31px 40px');

f.remove();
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
