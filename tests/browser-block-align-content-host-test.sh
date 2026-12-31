#!/bin/sh
# Checks align-content (and place-content) on block containers, CSS Box Alignment 3 section 5.1.1: where the content of a
# block, an inline block, a list item, a cell, a caption, a fieldset and a flex or grid item goes, that a value other than
# normal starts a formatting context, that content taller than its box moves only when the alignment is unsafe, what a
# scroller then reaches, and that a change of the height or of the value places the content again.
# Last line: browser-block-align-content-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-block-align-content-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-block-align-content-host-test
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-block-align-content.XXXXXX")}
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>
body { margin: 0; }
.t { height: 100px; width: 100px; }
.k { height: 40px; width: 50px; margin: 5px 0; }
.big { height: 200px; width: 50px; margin: 0; }
</style>
<div id=root></div>
<script>
var values = ['normal', 'stretch', 'start', 'center', 'end', 'baseline', 'last baseline', 'flex-end', 'space-between',
    'space-around', 'space-evenly', 'safe center', 'unsafe center', 'unsafe end'];
function row(name, html) {
	var out = values.map(function (value) {
		root.innerHTML = html;
		var box = root.querySelector('.t'), kid = root.querySelector('.k');
		box.style.placeContent = value + ' start';
		var y = kid.getBoundingClientRect().top - box.getBoundingClientRect().top;
		return name.indexOf('scroller') == 0 ? y + '/' + box.scrollHeight : y;
	});
	console.log('ROW', name, out.join(' '));
}
var kid = '<div class=k></div>', big = '<div class="k big"></div>';
row('block', '<div class=t>' + kid + '</div>');
row('float', '<div class=t><div class=k style="float:left"></div></div>');
row('static', '<div class=t style="position:relative"><div style="height:20px"></div><div class=k style="position:absolute"></div></div>');
row('inline-block', '<div class=t style="display:inline-block">' + kid + '</div>');
row('list-item', '<ul style="margin:0"><li class=t>' + kid + '</ul>');
row('caption', '<table><caption class=t>' + kid + '</caption></table>');
row('fieldset', '<fieldset class=t style="margin:0;border:0;padding:0"><legend style="padding:0;height:20px"></legend>' + kid + '</fieldset>');
row('legend', '<fieldset class=t style="margin:0;border:0;padding:0"><legend class=k></legend></fieldset>');
row('auto', '<div class=t style="height:auto">' + kid + '</div>');
row('minimum', '<div class=t style="height:auto;min-height:80px">' + kid + '</div>');
row('contained', '<div class=t style="height:auto;min-height:100px;contain:size">' + kid + '</div>');
row('flex-item', '<div style="display:flex;height:120px"><div class=t style="height:auto">' + kid + '</div></div>');
row('grid-item', '<div style="display:grid;height:120px"><div class=t style="height:auto">' + kid + '</div></div>');
row('absolute', '<div style="position:relative;height:120px"><span class=t style="height:auto;position:absolute;top:0;bottom:0">' + kid + '</span></div>');
row('button', '<button class=t style="border:0;padding:0">' + kid + '</button>');
row('inline', '<span class=t>' + kid + '</span>');
row('cell', '<table cellspacing=0 cellpadding=0><tr><td class=t>' + kid + '</table>');
row('cell-top', '<table cellspacing=0 cellpadding=0><tr><td class=t style="vertical-align:top">' + kid + '</table>');
row('overflow', '<div class=t>' + big + '</div>');
row('scroller', '<div class=t style="overflow:auto">' + big + '</div>');
row('scroller-room', '<div class=t style="overflow:auto;padding:7px">' + kid + '</div>');
row('columns', '<div class=t style="columns:2"><div class=k style="margin:0;height:20px"></div></div>');
row('static-only', '<div class=t style="position:relative"><div class=k style="margin:0;position:absolute"></div></div>');

/* Across a vertical block, and beside a float. */
var across = [];
['vertical-rl', 'vertical-lr'].forEach(function (mode) {
	['normal', 'center', 'end'].forEach(function (value) {
		root.innerHTML = '<div class=t style="writing-mode:' + mode + ';align-content:' + value + '"><div class=k style="margin:0;width:40px;height:20px"></div></div>';
		across.push(root.querySelector('.k').getBoundingClientRect().left);
	});
});
console.log('ROW across', across.join(' '));
root.innerHTML = '<div style="float:left;width:30px;height:30px"></div><div class=t style="align-content:start;width:auto;height:20px"></div>';
console.log('ROW beside', root.querySelector('.t').getBoundingClientRect().left);

/* The height, the value and the content change after a layout. */
root.innerHTML = '<div id=o style="height:200px"><div style="height:100%;align-content:center"><div class=k style="margin:0;height:60px"></div></div></div>';
var k = root.querySelector('.k'), inner = o.firstChild, seen = [k.offsetTop];
o.style.height = '100px'; seen.push(k.offsetTop);
inner.style.alignContent = 'end'; seen.push(k.offsetTop);
k.style.height = '20px'; seen.push(k.offsetTop);
inner.style.alignContent = ''; seen.push(k.offsetTop);
console.log('ROW dynamic', seen.join(' '));
</script>
HTML

cat > "$work/want" <<'WANT'
ROW block 0 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW float 5 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW static 25 25 25 65 105 25 105 105 25 65 65 65 65 105
ROW inline-block 5 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW list-item 0 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW caption 5 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW fieldset 25 25 25 40 55 25 55 55 25 40 40 40 40 55
ROW legend 0 0 0 0 0 0 0 0 0 0 0 0 0 0
ROW auto 0 5 5 5 5 5 5 5 5 5 5 5 5 5
ROW minimum 0 5 5 20 35 5 35 35 5 20 20 20 20 35
ROW contained 0 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW flex-item 5 5 5 40 75 5 75 75 5 40 40 40 40 75
ROW grid-item 5 5 5 40 75 5 75 75 5 40 40 40 40 75
ROW absolute 5 5 5 40 75 5 75 75 5 40 40 40 40 75
ROW button 30 30 30 30 30 30 30 30 30 30 30 30 30 30
ROW inline 0 0 0 0 0 0 0 0 0 0 0 0 0 0
ROW cell 30 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW cell-top 5 5 5 30 55 5 55 55 5 30 30 30 30 55
ROW overflow 0 0 0 0 0 0 0 0 0 0 0 0 -50 -100
ROW scroller 0/200 0/200 0/200 0/200 0/200 0/200 0/200 0/200 0/200 0/200 0/200 0/200 -50/150 -100/100
ROW scroller-room 12/114 12/114 12/114 37/114 62/114 12/114 62/114 62/114 12/114 37/114 37/114 37/114 37/114 62/114
ROW columns 0 0 0 45 90 0 90 90 0 45 45 45 45 90
ROW static-only 0 0 0 50 100 0 100 100 0 50 50 50 50 100
ROW across 60 30 0 0 30 60
ROW beside 30
ROW dynamic 70 20 40 80 0
WANT

timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }
grep -o 'ROW .*' "$work/out" > "$work/got"
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
