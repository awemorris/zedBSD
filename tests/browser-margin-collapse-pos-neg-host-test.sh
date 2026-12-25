#!/bin/sh
# Checks that margin collapsing tracks the largest positive and most negative
# adjoining margins separately across siblings, empty blocks, nested blocks,
# clearance, BFC boundaries, flex items, table cells, and scrollable overflow
# (CSS 2.2 section 8.3.1).
# Last line: browser-margin-collapse-pos-neg-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-margin-collapse-pos-neg-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-margin-collapse-pos-neg}
name=browser-margin-collapse-pos-neg-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>margin collapse positive/negative tracking</title>
<style>body { margin: 0; font: 16px/20px monospace; }</style>
<body>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

function mk(html) {
	var e = document.createElement('div');
	e.innerHTML = html;
	document.body.appendChild(e);
	return e;
}

function measureSiblings(list) {
	var inner = list.map(function (x) {
		return '<div style="margin-top:' + x[0] + 'px;margin-bottom:' + x[1] + 'px;height:' + x[2] + 'px"></div>';
	}).join('');
	var e = mk('<div style="overflow:hidden">' + inner + '</div>');
	var box = e.firstChild;
	var top = box.getBoundingClientRect().top;
	var ys = Array.prototype.map.call(box.children, function (c) {
		return Math.round(c.getBoundingClientRect().top - top);
	});
	return ys.join(',') + ' h' + box.offsetHeight;
}

/* 1. Adjacent mixed positive/negative margins with empty blocks. */
var r1 = measureSiblings([[0, 20, 5], [-10, 15, 0], [0, 0, 5]]);
check('adj-pos-neg-pos', r1 === '0,15,15 h20', 'got ' + r1);

var r2 = measureSiblings([[0, -20, 30], [10, -5, 0], [25, 0, 5]]);
check('adj-neg-pos-pos', r2 === '0,20,35 h40', 'got ' + r2);

var r3 = measureSiblings([[0, 8, 5], [-3, -9, 0], [4, 0, 0], [0, 0, 6]]);
check('adj-chain-empty', r3 === '0,10,4,4 h10', 'got ' + r3);

/* 2. Nested margin collapsing (child escaping parent). */
var n1 = mk(
	'<div style="overflow:hidden">' +
		'<div style="height:5px;margin-bottom:20px"></div>' +
		'<div style="margin-top:-10px"><div style="margin-top:15px;height:4px"></div></div>' +
	'</div>'
);
var n1wrap = n1.querySelector('div div div').parentNode;
var n1top = Math.round(n1wrap.getBoundingClientRect().top - n1.getBoundingClientRect().top);
var n1h = n1.firstChild.offsetHeight;
check('nested-parent-child', n1top === 0 && n1h === 19, 'got top=' + n1top + ' h=' + n1h);

/* Equal-sum distinct-pair: {+20, -10} collapsed with -15 must yield +20 + (-15) = +5, not +10 + (-15) = -5. */
var n2 = mk(
	'<div style="overflow:hidden">' +
		'<div style="height:20px;margin-bottom:-15px"></div>' +
		'<div style="margin-top:20px"><div style="margin-top:-10px;height:10px"></div></div>' +
	'</div>'
);
var n2h = n2.firstChild.offsetHeight;
check('nested-distinct-pair-top', n2h === 35, 'got h=' + n2h);

/* 3-level nested bottom margin: {+20, -10} escaping bottom collapsed with next sibling -15 -> +5. */
var n3 = mk(
	'<div style="overflow:hidden">' +
		'<div style="margin-bottom:20px"><div style="margin-bottom:-10px"><div style="height:20px"></div></div></div>' +
		'<div style="margin-top:-15px;height:10px"></div>' +
	'</div>'
);
var n3h = n3.firstChild.offsetHeight;
check('nested-distinct-pair-bottom', n3h === 35, 'got h=' + n3h);

/* 3. Scrollable overflow with empty blocks and zero-height line-box block. */
function scrollH(html) {
	var d = mk('<div style="overflow:auto;width:100px;height:50px">' + html + '</div>');
	return d.firstChild.scrollHeight;
}
var s1 = scrollH('<div style="height:40px"></div><div style="margin-top:20px;margin-bottom:-5px"></div>');
check('scroll-empty-pos-neg', s1 === 60, 'got ' + s1);

var s2 = scrollH('<div style="height:40px"></div><div style="margin-top:-10px;margin-bottom:20px"></div>');
check('scroll-empty-neg-pos', s2 === 50, 'got ' + s2);

var s3 = scrollH('<div style="height:40px"></div><div style="margin-top:-10px;margin-bottom:40px"></div>');
check('scroll-empty-neg-pos-big', s3 === 70, 'got ' + s3);

var s4 = scrollH('<div style="height:40px"></div><div style="margin-top:20px;margin-bottom:30px"></div>');
check('scroll-empty-pos-pos', s4 === 70, 'got ' + s4);

var s5 = scrollH('<div style="height:40px"></div><div style="margin-top:20px;margin-bottom:30px;height:0">x</div>');
check('scroll-line-box-no-collapse', s5 === 90, 'got ' + s5);

/* 4. Clearance interaction: cleared block keeps preceding empty block margins in parent top. */
var cl1 = mk(
	'<div style="overflow:hidden">' +
		'<div style="height:10px;margin-bottom:20px"></div>' +
		'<div style="margin-top:-10px">' +
			'<div style="float:left;width:20px;height:20px"></div>' +
			'<div style="margin-top:15px;margin-bottom:0"></div>' +
			'<div style="clear:both;margin-top:5px;height:10px"></div>' +
		'</div>' +
	'</div>'
);
var cl1box = cl1.firstChild.children[1];
var cl1top = Math.round(cl1box.getBoundingClientRect().top - cl1.firstChild.getBoundingClientRect().top);
check('clear-keeps-empty-margins', cl1top === 20, 'got top=' + cl1top);

/* 5. BFC boundary: flow-root stops margins from escaping. */
var bfc = mk(
	'<div style="overflow:hidden">' +
		'<div style="height:10px;margin-bottom:20px"></div>' +
		'<div style="display:flow-root;margin-top:-10px"><div style="margin-top:30px;height:10px"></div></div>' +
	'</div>'
);
var bfcInner = bfc.firstChild.children[1];
var bfcTop = Math.round(bfcInner.getBoundingClientRect().top - bfc.firstChild.getBoundingClientRect().top);
check('bfc-boundary', bfcTop === 20 && bfcInner.offsetHeight === 40, 'got top=' + bfcTop + ' h=' + bfcInner.offsetHeight);

/* 6. Flex item and table cell (exercises flex memo and table row/group zero margins). */
var fl = mk(
	'<div style="display:flex;width:200px">' +
		'<div style="flex:1">' +
			'<div style="height:5px;margin-bottom:20px"></div>' +
			'<div style="margin-top:-10px;margin-bottom:15px"></div>' +
			'<div style="height:5px"></div>' +
		'</div>' +
		'<div style="flex:1">' +
			'<div style="height:20px;margin-bottom:-15px"></div>' +
			'<div style="margin-top:20px"><div style="margin-top:-10px;height:10px"></div></div>' +
		'</div>' +
	'</div>'
);
var flH1 = fl.firstChild.children[0].offsetHeight;
var flH2 = fl.firstChild.children[1].offsetHeight;
check('flex-item-collapse', flH1 === 35 && flH2 === 35, 'got h1=' + flH1 + ' h2=' + flH2);

var tb = mk(
	'<table style="border-collapse:collapse"><tr><td style="padding:0">' +
		'<div style="height:5px;margin-bottom:20px"></div>' +
		'<div style="margin-top:-10px;margin-bottom:15px"></div>' +
		'<div style="height:5px"></div>' +
	'</td></tr></table>'
);
var tdH = tb.querySelector('td').offsetHeight;
check('table-cell-collapse', tdH === 20, 'got h=' + tdH);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
