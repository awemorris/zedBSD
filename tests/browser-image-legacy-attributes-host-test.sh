#!/bin/sh
# Checks HTML presentational hints for hspace, vspace, border, and align on
# img, input, iframe, object, and embed, the -webkit-baseline-middle value of
# vertical-align, float wrapping, and dynamic attribute mutations.
# Last line: browser-image-legacy-attributes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-legacy-attributes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-legacy-attributes}
name=browser-image-legacy-attributes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_js_test() {
	label=$1
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 --width=800 --height=600 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	grep -E '^(FAIL|DONE) ' "$out"
	if grep -q '^DONE PASS$' "$out"; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		failed=1
	fi
}

# 1. Full 8-element x 19-attribute matrix (computed margin, border, float, vertical-align)
#    plus non-image input types, percentage margin under display:none, and author overrides.
cat > "$work/matrix.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;width:800px;font:16px/20px monospace}</style><div id="h"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got !== want) {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

var svg = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='10'/%3E";
var attrs = [
	'', 'hspace=5 vspace=7', 'hspace=10%', 'hspace=-3', 'hspace=5.7', 'hspace=x',
	'border=3', 'align=left', 'align=RIGHT', 'align=top', 'align=middle', 'align=center',
	'align=bottom', 'align=absmiddle', 'align=absbottom', 'align=texttop', 'align=baseline',
	'align=abscenter', 'align=foo'
];
var tags = [
	['img', function (a) { return '<img src="' + svg + '" ' + a + '>'; }, true, true, true, '0px none'],
	['input-image', function (a) { return '<input type=image src="' + svg + '" ' + a + '>'; }, true, true, true, '0px none'],
	['iframe', function (a) { return '<iframe ' + a + '></iframe>'; }, false, false, true, '2px inset'],
	['object', function (a) { return '<object ' + a + '></object>'; }, true, true, true, '0px none'],
	['embed', function (a) { return '<embed ' + a + '>'; }, true, false, true, '0px none'],
	['submit', function (a) { return '<input type=submit ' + a + '>'; }, true, false, false, '2px outset'],
	['table', function (a) { return '<table ' + a + '><tr><td>x</table>'; }, false, false, false, '0px none'],
	['video', function (a) { return '<video ' + a + '></video>'; }, false, false, false, '0px none']
];

var h = document.getElementById('h');
for (var t = 0; t < tags.length; t++) {
	var tagName = tags[t][0];
	var makeHtml = tags[t][1];
	var hasSpace = tags[t][2];
	var hasImgBorder = tags[t][3];
	var hasImgAlign = tags[t][4];
	var defBorder = tags[t][5];

	for (var i = 0; i < attrs.length; i++) {
		var a = attrs[i];
		h.innerHTML = makeHtml(a);
		var el = h.firstElementChild;
		var s = getComputedStyle(el);

		var wantMargin = '0px 0px 0px 0px';
		var wantBorder = defBorder;
		var wantFloat = 'none';
		var wantValign = 'baseline';

		if (hasSpace) {
			if (a === 'hspace=5 vspace=7') wantMargin = '7px 5px 7px 5px';
			else if (a === 'hspace=10%') wantMargin = '0px 80px 0px 80px';
			else if (a === 'hspace=5.7') wantMargin = '0px 5.7px 0px 5.7px';
		}
		if (hasImgBorder && a === 'border=3') {
			wantBorder = '3px solid';
		}
		if (hasImgAlign) {
			if (a === 'align=left') { wantFloat = 'left'; wantValign = 'top'; }
			else if (a === 'align=RIGHT') { wantFloat = 'right'; wantValign = 'top'; }
			else if (a === 'align=top') wantValign = 'top';
			else if (a === 'align=middle' || a === 'align=center') wantValign = '-webkit-baseline-middle';
			else if (a === 'align=absmiddle' || a === 'align=abscenter') wantValign = 'middle';
			else if (a === 'align=absbottom') wantValign = 'bottom';
			else if (a === 'align=texttop') wantValign = 'text-top';
		}
		if (tagName === 'table') {
			if (a === 'border=3') wantBorder = '3px outset';
			else if (a === 'align=left') wantFloat = 'left';
			else if (a === 'align=RIGHT') wantFloat = 'right';
		}

		var gotMargin = [s.marginTop, s.marginRight, s.marginBottom, s.marginLeft].join(' ');
		var gotBorder = s.borderTopWidth + ' ' + s.borderTopStyle;
		if (!(tagName === 'table' && a === 'align=center')) {
			check(tagName + ' [' + a + '] margin', gotMargin, wantMargin);
		}
		check(tagName + ' [' + a + '] border', gotBorder, wantBorder);
		check(tagName + ' [' + a + '] float', s.cssFloat, wantFloat);
		check(tagName + ' [' + a + '] valign', s.verticalAlign, wantValign);
	}
}

/* Non-image text input: hspace/vspace apply, border and align do not. */
h.innerHTML = '<input type=text hspace=6 vspace=4 border=3 align=left>';
var ti = getComputedStyle(h.firstElementChild);
check('text-input margin', [ti.marginTop, ti.marginRight, ti.marginBottom, ti.marginLeft].join(' '), '4px 6px 4px 6px');
check('text-input border', ti.borderTopWidth + ' ' + ti.borderTopStyle, '2px inset');
check('text-input float', ti.cssFloat, 'none');
check('text-input valign', ti.verticalAlign, 'baseline');

/* Percentage hspace keeps percentage when unlaid-out (display:none). */
h.innerHTML = '<img src="' + svg + '" hspace="10%" style="display:none">';
var hid = getComputedStyle(h.firstElementChild);
check('hidden-pct', hid.marginLeft + ' ' + hid.marginRight, '10% 10%');

/* Empty and invalid border values on input[type=image] and object match img (0px solid). */
h.innerHTML = '<img src="' + svg + '" border=""><input type=image src="' + svg + '" border="x"><object border="0"></object>';
for (var k = 0; k < 3; k++) {
	var bs = getComputedStyle(h.children[k]);
	check('border-zero-' + k, bs.borderTopWidth + ' ' + bs.borderTopStyle, '0px solid');
}

/* Author styles override presentational hints. */
h.innerHTML = '<img src="' + svg + '" hspace=10 vspace=10 border=5 align=left style="margin:2px;border:1px dashed;float:none;vertical-align:bottom">';
var ov = getComputedStyle(h.firstElementChild);
check('author-override', [ov.marginTop, ov.marginLeft, ov.borderTopWidth, ov.borderTopStyle, ov.cssFloat, ov.verticalAlign].join('|'), '2px|2px|1px|dashed|none|bottom');

/* CSS.supports recognizes -webkit-baseline-middle. */
check('css-supports-bm', CSS.supports('vertical-align', '-webkit-baseline-middle'), true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML
run_js_test matrix

# 2. Float wrapping geometry for align=left/right + hspace/vspace.
cat > "$work/float-wrap.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;font:16px/20px monospace}.box{width:300px;overflow:hidden}</style>
<div class="box"><img id="im1" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='40'/%3E" width="40" height="40" align="left" hspace="10" vspace="5"><span id="tx1">hello</span></div>
<div class="box"><img id="im2" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='40'/%3E" width="40" height="40" align="right" hspace="10" vspace="5"><span id="tx2">world</span></div>
<div class="box"><input id="in1" type="image" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='30' height='30'/%3E" width="30" height="30" align="left" hspace="8"><span id="tx3">next</span></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got !== want) {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
var im1 = document.getElementById('im1').getBoundingClientRect();
var tx1 = document.getElementById('tx1').getBoundingClientRect();
var b1 = document.getElementById('im1').parentNode.getBoundingClientRect();
check('left-img-x', Math.round(im1.left - b1.left), 10);
check('left-img-y', Math.round(im1.top - b1.top), 5);
check('left-text-x', Math.round(tx1.left - b1.left), 60);
check('left-text-y', Math.round(tx1.top - b1.top) < 10, true);
check('left-text-beside', tx1.top < im1.bottom, true);

var im2 = document.getElementById('im2').getBoundingClientRect();
var tx2 = document.getElementById('tx2').getBoundingClientRect();
var b2 = document.getElementById('im2').parentNode.getBoundingClientRect();
check('right-img-x', Math.round(im2.left - b2.left), 250);
check('right-text-x', Math.round(tx2.left - b2.left), 0);
check('right-text-y', Math.round(tx2.top - b2.top) < 10, true);
check('right-text-beside', tx2.top < im2.bottom, true);

var in1 = document.getElementById('in1').getBoundingClientRect();
var tx3 = document.getElementById('tx3').getBoundingClientRect();
var b3 = document.getElementById('in1').parentNode.getBoundingClientRect();
check('input-img-x', Math.round(in1.left - b3.left), 8);
check('input-text-x', Math.round(tx3.left - b3.left), 46);
check('input-text-y', Math.round(tx3.top - b3.top) < 10, true);
check('input-text-beside', tx3.top < in1.bottom, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML
run_js_test float-wrap

# 3. -webkit-baseline-middle vertical placement (inline-block, img align=middle/center, table cell).
cat > "$work/baseline-middle.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body{margin:0;font:16px/20px monospace;width:400px}
b{display:inline-block;width:10px}
table{border-collapse:collapse}
td{padding:0;height:60px}
</style>
<div>xx<b id="b30" style="height:30px;vertical-align:-webkit-baseline-middle"></b></div>
<div>xx<b id="b4" style="height:4px;vertical-align:-webkit-baseline-middle"></b></div>
<div>xx<b id="b4m" style="height:4px;vertical-align:middle"></b></div>
<div>xx<b id="b4b" style="height:4px;vertical-align:baseline"></b></div>
<div>xx<img id="im30" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='10' height='30'/%3E" width="10" height="30" align="middle"></div>
<div>xx<img id="im4" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='10' height='4'/%3E" width="10" height="4" align="center"></div>
<table><tr>
<td style="vertical-align:baseline"><span id="cb">x</span></td>
<td style="vertical-align:-webkit-baseline-middle"><span id="cbm">x</span></td>
<td style="vertical-align:middle"><span id="cm">x</span></td>
</tr></table>
<script>
var failed = 0;
function check(label, got, want) {
	if (got !== want) {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
function pos(id) {
	var e = document.getElementById(id);
	var r = e.getBoundingClientRect();
	var q = e.parentNode.getBoundingClientRect();
	return { top: Math.round(r.top - q.top), line: Math.round(q.height), va: getComputedStyle(e).verticalAlign };
}

var p30 = pos('b30');
check('b30-top', p30.top, 0);
check('b30-line', p30.line, 30);
check('b30-va', p30.va, '-webkit-baseline-middle');

var p4 = pos('b4');
check('b4-top', p4.top, 13);
check('b4-line', p4.line, 20);
check('b4-va', p4.va, '-webkit-baseline-middle');

var p4m = pos('b4m');
var p4b = pos('b4b');
check('b4-lower-than-middle', p4.top > p4m.top, true);
check('b4-lower-than-baseline', p4.top > p4b.top, true);

var pi30 = pos('im30');
check('im30-top', pi30.top, 0);
check('im30-line', pi30.line, 30);
check('im30-va', pi30.va, '-webkit-baseline-middle');

var pi4 = pos('im4');
check('im4-top', pi4.top, 13);
check('im4-line', pi4.line, 20);
check('im4-va', pi4.va, '-webkit-baseline-middle');

/* Table cell treats -webkit-baseline-middle as baseline, not middle. */
var cb = document.getElementById('cb').getBoundingClientRect().top;
var cbm = document.getElementById('cbm').getBoundingClientRect().top;
var cm = document.getElementById('cm').getBoundingClientRect().top;
check('cell-same-as-baseline', Math.round(cbm), Math.round(cb));
check('cell-not-middle', cm > cbm + 10, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML
run_js_test baseline-middle

# 4. Dynamic attribute addition, modification, and removal after initial style/layout
#    (also exercises style sharing between sibling elements).
cat > "$work/dynamic.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;font:16px/20px monospace;width:400px}</style>
<div><img id="a" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'/%3E" width="20" height="20"><img id="b" src="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'/%3E" width="20" height="20"><span id="tx">hi</span></div>
<div><object id="o1"></object><object id="o2"></object></div>
<div><embed id="e1"><embed id="e2"></div>
<div><iframe id="f1"></iframe><iframe id="f2"></iframe></div>
<div><input id="inp" type="submit" hspace="5" vspace="3" border="4" align="left"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got !== want) {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
function snap(el) {
	var s = getComputedStyle(el);
	return [s.marginTop, s.marginRight, s.marginBottom, s.marginLeft].join(' ') + '|' +
	    s.borderTopWidth + ' ' + s.borderTopStyle + '|' + s.cssFloat + '|' + s.verticalAlign;
}

var a = document.getElementById('a');
var b = document.getElementById('b');
var tx = document.getElementById('tx');
var o1 = document.getElementById('o1');
var o2 = document.getElementById('o2');
var e1 = document.getElementById('e1');
var e2 = document.getElementById('e2');
var f1 = document.getElementById('f1');
var f2 = document.getElementById('f2');
var inp = document.getElementById('inp');

check('init-a', snap(a), '0px 0px 0px 0px|0px none|none|baseline');
check('init-b', snap(b), '0px 0px 0px 0px|0px none|none|baseline');
check('init-inp-submit', snap(inp), '3px 5px 3px 5px|2px outset|none|baseline');

requestAnimationFrame(function () {
	setTimeout(function () {
		b.setAttribute('hspace', '12');
		b.setAttribute('vspace', '6');
		check('set-space-a', snap(a), '0px 0px 0px 0px|0px none|none|baseline');
		check('set-space-b', snap(b), '6px 12px 6px 12px|0px none|none|baseline');

		b.setAttribute('align', 'left');
		b.setAttribute('border', '3');
		check('set-align-a', snap(a), '0px 0px 0px 0px|0px none|none|baseline');
		check('set-align-b', snap(b), '6px 12px 6px 12px|3px solid|left|top');
		/* Floated b (width 20 + border 6 + hspace 24 = 50) pushes inline a (width 20) and tx to x=70. */
		check('set-align-layout-tx', Math.round(tx.getBoundingClientRect().left), 70);

		b.setAttribute('align', 'middle');
		check('change-align-b', snap(b), '6px 12px 6px 12px|3px solid|none|-webkit-baseline-middle');

		b.removeAttribute('hspace');
		b.removeAttribute('vspace');
		b.removeAttribute('align');
		b.removeAttribute('border');
		check('remove-b', snap(b), '0px 0px 0px 0px|0px none|none|baseline');
		check('remove-b-layout-tx', Math.round(tx.getBoundingClientRect().left), 40);

		o2.setAttribute('hspace', '7');
		o2.setAttribute('border', '2');
		o2.setAttribute('align', 'absmiddle');
		check('obj-o1', snap(o1), '0px 0px 0px 0px|0px none|none|baseline');
		check('obj-o2', snap(o2), '0px 7px 0px 7px|2px solid|none|middle');
		o2.removeAttribute('hspace');
		o2.removeAttribute('border');
		o2.removeAttribute('align');
		check('obj-o2-rm', snap(o2), '0px 0px 0px 0px|0px none|none|baseline');

		e2.setAttribute('vspace', '9');
		e2.setAttribute('align', 'texttop');
		check('emb-e1', snap(e1), '0px 0px 0px 0px|0px none|none|baseline');
		check('emb-e2', snap(e2), '9px 0px 9px 0px|0px none|none|text-top');
		e2.removeAttribute('vspace');
		e2.removeAttribute('align');
		check('emb-e2-rm', snap(e2), '0px 0px 0px 0px|0px none|none|baseline');

		f2.setAttribute('align', 'right');
		check('ifr-f1', snap(f1), '0px 0px 0px 0px|2px inset|none|baseline');
		check('ifr-f2', snap(f2), '0px 0px 0px 0px|2px inset|right|top');
		f2.removeAttribute('align');
		check('ifr-f2-rm', snap(f2), '0px 0px 0px 0px|2px inset|none|baseline');

		inp.setAttribute('type', 'image');
		check('inp-to-image', snap(inp), '3px 5px 3px 5px|4px solid|left|top');
		inp.setAttribute('type', 'submit');
		check('inp-to-submit', snap(inp), '3px 5px 3px 5px|2px outset|none|baseline');

		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
	}, 50);
});
</script>
HTML
run_js_test dynamic

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
