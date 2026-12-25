#!/bin/sh
# Checks -webkit-line-clamp on the Linux host: where a clamped box ends
# (offsetHeight and scrollHeight), what follows the clamp when a script changes
# the page, the computed values, and the ellipsis on the last line shown.
# The heights are the ones Chromium 156 gives for the same page.
# Last line: browser-line-clamp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-line-clamp-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-line-clamp}
[ -x "$browser" ] || { echo "browser-line-clamp-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# The page of heights: each box is a row of its own, so no case meets another.
cat > "$work/heights.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>clamp heights</title>
<style>
.c{display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;overflow:hidden;width:200px;font:16px/20px monospace}
</style>
<body style="font:16px/20px monospace">
<div class="c" id="over">a<br>b<br>c<br>d</div>
<div class="c" id="exact">a<br>b</div>
<div class="c" id="trail-br">a<br>b<br></div>
<div class="c" id="one">a</div>
<div class="c" id="visible" style="overflow:visible">a<br>b<br>c<br>d</div>
<div class="c" id="no-orient" style="-webkit-box-orient:initial">a<br>b<br>c<br>d</div>
<div class="c" id="display-block" style="display:block">a<br>b<br>c<br>d</div>
<div class="c" id="none" style="-webkit-line-clamp:none">a<br>b<br>c<br>d</div>
<div class="c" id="blocks"><div>a</div><div>b</div><div>c</div></div>
<div class="c" id="margins"><div style="margin:10px 0">a</div><div style="margin:10px 0;padding-bottom:7px">a<br>b<br>c<br>d</div><div>x</div></div>
<div class="c" id="nested-pad" style="padding-bottom:5px"><div style="padding-bottom:6px;border-bottom:3px solid"><div style="padding-bottom:4px;margin-bottom:8px">a<br>b<br>c</div>d</div></div>
<div class="c" id="bfc"><div style="overflow:hidden">a<br>b<br>c<br>d</div><div>x</div><div>y</div><div>z</div></div>
<div class="c" id="flex-child"><div style="display:flex"><div>a<br>b<br>c<br>d</div></div><div>x</div><div>y</div><div>z</div></div>
<div class="c" id="vertical-child"><div style="writing-mode:vertical-lr;width:20px;height:50px">ab</div><div>x</div><div>y</div><div>z</div></div>
<div class="c" id="child-h"><div style="height:70px">a<br>b<br>c<br>d</div>z</div>
<div class="c" id="child-maxh"><div style="max-height:30px">a<br>b<br>c<br>d</div>z</div>
<div class="c" id="float"><span style="float:right;width:60px;height:70px"></span>a<br>b<br>c<br>d</div>
<div class="c" id="float-only">a<br>b<br><span style="float:right;width:60px;height:70px"></span></div>
<div class="c" id="margin-end"><div style="margin-bottom:8px">a<br>b</div></div>
<div class="c" id="margin-more"><div style="margin-bottom:8px">a<br>b</div>zz</div>
<div class="c" id="border-end"><div style="border-bottom:3px solid"><div style="margin-bottom:8px">a<br>b</div></div></div>
<div class="c" id="border-more"><div style="border-bottom:3px solid"><div style="margin-bottom:8px">a<br>b</div></div>zz</div>
<div class="c" id="empty-after"><div style="margin-bottom:8px">a<br>b</div><div></div></div>
<div class="c" id="float-between"><div style="margin-bottom:8px">a<br>b</div><div style="float:right;width:9px;height:70px"></div><div>zz</div></div>
<div class="c" id="abs-after"><div style="margin-bottom:8px">a<br>b</div><div style="position:absolute"></div></div>
<div class="c" id="h" style="height:100px">a<br>b<br>c<br>d</div>
<div class="c" id="min-h" style="min-height:70px">a<br>b<br>c<br>d</div>
<div class="c" id="max-h" style="max-height:30px">a<br>b<br>c<br>d</div>
<div class="c" id="pad" style="padding:10px;border:1px solid">a<br>b<br>c<br>d</div>
<div class="c" id="columns" style="column-count:2">a<br>b<br>c<br>d</div>
<div class="c" id="nested-clamp"><div class="c">a<br>b<br>c<br>d</div>a<br>b<br>c<br>d</div>
<div style="display:flex"><div class="c" id="flex-item">a<br>b<br>c<br>d</div><div style="height:65px;width:10px"></div></div>
<div><div class="c" id="inline-box" style="display:-webkit-inline-box">a<br>b<br>c<br>d</div></div>
<div class="c" id="plain-first"><div style="display:-webkit-box">a<br>b<br>c</div>d<br>e<br>f</div>
<div class="c" id="plain-after">a<div style="display:-webkit-box">b<br>c<br>d</div>e<br>f</div>
<div class="c" id="plain-second">a<br>b<div style="display:-webkit-box">c<br>d<br>e</div>f</div>
<div class="c" id="plain-both"><div style="display:-webkit-box">a<br>b<br>c</div>d<div style="display:-webkit-box">e<br>f<br>g</div>h<br>i</div>
<div class="c" id="plain-blocks"><div style="display:-webkit-box;-webkit-box-orient:vertical"><div>a</div><div>b</div><div>c</div></div><div>d</div><div>e</div><div>f</div></div>
<div class="c" id="dynamic-plain"><div id="middle"><div>a<br>b<br>c</div></div>d<br>e<br>f</div>
<div class="c" id="dynamic">a<br>b<br>c<br>d</div>
<div class="c" id="dynamic-blocks"><div id="inner">a<br>b<br>c<br>d</div></div>
<div class="c" id="dynamic-text"><div id="first">a</div><div id="second">b<br>c<br>d</div></div>
<div class="c" id="rects">a<br>b<br>c<br>d</div>
<script>
var say = function (name, element) {
	console.log('BOX ' + name + ' ' + element.offsetHeight + '/' + element.scrollHeight);
};
onload = function () {
	var id = function (name) { return document.getElementById(name); };
	['over', 'exact', 'trail-br', 'one', 'visible', 'no-orient', 'display-block', 'none', 'blocks', 'margins', 'nested-pad', 'bfc',
	 'flex-child', 'vertical-child', 'child-h', 'child-maxh', 'float', 'float-only', 'margin-end', 'margin-more', 'border-end', 'border-more',
	 'empty-after', 'float-between', 'abs-after', 'h', 'min-h', 'max-h', 'pad', 'columns', 'nested-clamp', 'plain-first', 'plain-after',
	 'plain-second', 'plain-both', 'plain-blocks', 'dynamic-plain'].forEach(function (name) {
		say(name, id(name));
	});
	console.log('BOX flex-item ' + id('flex-item').offsetHeight);
	console.log('BOX inline-box ' + id('inline-box').offsetHeight + ' ' + getComputedStyle(id('inline-box')).display);

	/* The clamp taken off and put back by a script, of lines in the box and in a block in it. */
	[['dynamic', id('dynamic')], ['dynamic-blocks', id('dynamic-blocks')]].forEach(function (pair) {
		['none', '2', '3'].forEach(function (lines) {
			pair[1].style.webkitLineClamp = lines;
			say(pair[0] + '-' + lines, pair[1]);
			if (pair[0] === 'dynamic-blocks')
				console.log('BOX inner-' + lines + ' ' + id('inner').offsetHeight);
		});
	});

	/* The text of the first block grows a line, so the lines of the second are counted again. */
	say('text-before', id('dynamic-text'));
	console.log('BOX second-before ' + id('second').offsetHeight);
	id('first').innerHTML = 'a<br>a2';
	say('text-grown', id('dynamic-text'));
	console.log('BOX second-grown ' + id('second').offsetHeight);
	id('first').innerHTML = 'a';
	say('text-back', id('dynamic-text'));
	console.log('BOX second-back ' + id('second').offsetHeight);

	/* A block inside the clamp becomes a -webkit-box, whose lines are not counted, and a block again. */
	id('middle').style.display = '-webkit-box';
	say('plain-on', id('dynamic-plain'));
	id('middle').style.display = 'block';
	say('plain-off', id('dynamic-plain'));

	/* The rectangle of the fourth line, which is hidden but laid out, three lines of 20 pixels below the first's. */
	var rect = function (text) {
		var range = document.createRange();
		range.setStart(text, 0);
		range.setEnd(text, 1);
		return range.getClientRects()[0];
	};
	console.log('BOX rects ' + (rect(id('rects').lastChild).y - rect(id('rects').firstChild).y));
};
</script>
PAGE

# The computed values and what CSS.supports says.
cat > "$work/values.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>clamp values</title>
<div id="parent"><div id="child"></div></div>
<script>
var child = document.getElementById('child'), parent = document.getElementById('parent');
var say = function (property, value) {
	child.style.cssText = '';
	child.style.setProperty(property, value);
	console.log('VALUE ' + property + ':' + value + ' ' + getComputedStyle(child).getPropertyValue(property) + ' ' + CSS.supports(property, value));
};
['1', '3', '0', '-1', 'none', '1.5', 'calc(1 + 2)', 'calc(0)', '10000000', '99999999999', 'auto'].forEach(function (value) {
	say('-webkit-line-clamp', value);
});
['horizontal', 'vertical', 'inline-axis', 'block-axis'].forEach(function (value) {
	say('-webkit-box-orient', value);
});
parent.style.cssText = '-webkit-line-clamp:4;-webkit-box-orient:vertical';
say('-webkit-line-clamp', 'inherit');
child.style.cssText = '';
console.log('VALUE not-inherited ' + getComputedStyle(child).webkitLineClamp + ' ' + getComputedStyle(child).webkitBoxOrient);
console.log('VALUE unprefixed ' + CSS.supports('line-clamp', '2') + ' ' + CSS.supports('box-orient', 'vertical') + ' ' + CSS.supports('display', 'box'));
[['-webkit-box', true], ['-webkit-inline-box', true], ['-webkit-box', false], ['-webkit-inline-box', false]].forEach(function (pair) {
	child.style.cssText = 'display:' + pair[0] + (pair[1] ? ';-webkit-box-orient:vertical;-webkit-line-clamp:2' : '');
	console.log('VALUE display ' + pair[0] + ' ' + pair[1] + ' ' + getComputedStyle(child).display);
});
</script>
PAGE

# The page of ellipses: each box is 100 pixels below the one before, its second line a "b" at the line's start (the last
# three boxes are right to left).
cat > "$work/marks.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>clamp ellipsis</title>
<style>
body{margin:0;background:#fff;color:#000}
.c{display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;overflow:hidden;width:200px;font:16px/20px monospace;position:absolute;left:0}
</style>
<div class="c" style="top:0">a<br>b<br>c</div>
<div class="c" style="top:100px"><div>a</div><div>b</div><div>c</div></div>
<div class="c" style="top:200px"><div style="margin-bottom:8px">a<br>b</div><div></div></div>
<div class="c" style="top:300px">a<br>b</div>
<div class="c" style="top:400px">a<br>b<br><span style="float:right;width:60px;height:10px"></span></div>
<div class="c" style="top:500px"><div style="margin-bottom:8px">a<br>b</div><div style="position:absolute"></div></div>
<div class="c" style="top:600px;direction:rtl">a<br>b<br>c</div>
<div class="c" style="top:700px;direction:rtl">a<br>b</div>
<div class="c" style="top:800px;direction:rtl;white-space:pre">a<br>שלום עולם שלום עולם שלום עולם שלום עולם<br>c</div>
PAGE

# The heights, against Chromium's (but for second-grown: Chromium makes a block after the cut shorter, 20).
timeout 60 "$browser" --run --width=500 --height=400 "$work/heights.html" > "$work/heights.out" 2>&1
grep -o '^BOX .*' "$work/heights.out" > "$work/heights.got"
printf 'BOX %s\n' \
	'over 40/80' 'exact 40/40' 'trail-br 40/40' 'one 20/20' 'visible 40/80' 'no-orient 80/80' 'display-block 80/80' \
	'none 80/80' 'blocks 40/60' 'margins 67/120' 'nested-pad 58/72' 'bfc 120/140' 'flex-child 120/140' \
	'vertical-child 90/110' 'child-h 70/90' \
	'child-maxh 30/80' 'float 40/80' 'float-only 110/110' 'margin-end 48/48' 'margin-more 40/68' 'border-end 51/51' \
	'border-more 43/63' 'empty-after 40/48' 'float-between 40/118' 'abs-after 48/48' 'h 100/100' 'min-h 70/80' \
	'max-h 30/80' 'pad 62/100' 'columns 40/40' 'nested-clamp 80/120' \
	'plain-first 100/120' 'plain-after 100/120' 'plain-second 40/120' 'plain-both 160/180' 'plain-blocks 100/120' \
	'dynamic-plain 40/100' 'flex-item 65' 'inline-box 40 inline-block' \
	'dynamic-none 80/80' 'dynamic-2 40/80' 'dynamic-3 60/80' \
	'dynamic-blocks-none 80/80' 'inner-none 80' 'dynamic-blocks-2 40/80' 'inner-2 40' 'dynamic-blocks-3 60/80' 'inner-3 60' \
	'text-before 40/80' 'second-before 20' 'text-grown 40/100' 'second-grown 60' 'text-back 40/80' 'second-back 20' \
	'plain-on 100/120' 'plain-off 40/100' 'rects 60' > "$work/heights.expected"
if ! diff "$work/heights.expected" "$work/heights.got"; then
	echo "browser-line-clamp-host-test: heights differ"
	failed=1
fi

# The computed values.
timeout 60 "$browser" --run --width=500 --height=400 "$work/values.html" > "$work/values.out" 2>&1
grep -o '^VALUE .*' "$work/values.out" > "$work/values.got"
printf 'VALUE %s\n' \
	'-webkit-line-clamp:1 1 true' '-webkit-line-clamp:3 3 true' '-webkit-line-clamp:0 none false' \
	'-webkit-line-clamp:-1 none false' '-webkit-line-clamp:none none true' '-webkit-line-clamp:1.5 none false' \
	'-webkit-line-clamp:calc(1 + 2) 3 true' '-webkit-line-clamp:calc(0) 1 true' '-webkit-line-clamp:10000000 1e+07 true' \
	'-webkit-line-clamp:99999999999 2.14748e+09 true' '-webkit-line-clamp:auto none false' \
	'-webkit-box-orient:horizontal horizontal true' '-webkit-box-orient:vertical vertical true' \
	'-webkit-box-orient:inline-axis horizontal true' '-webkit-box-orient:block-axis vertical true' \
	'-webkit-line-clamp:inherit 4 true' 'not-inherited none horizontal' 'unprefixed false false false' \
	'display -webkit-box true flow-root' 'display -webkit-inline-box true inline-block' \
	'display -webkit-box false -webkit-box' 'display -webkit-inline-box false -webkit-inline-box' > "$work/values.expected"
if ! diff "$work/values.expected" "$work/values.got"; then
	echo "browser-line-clamp-host-test: computed values differ"
	failed=1
fi

# The ellipses: ink after the "b" of the second line (to its left in a right-to-left box), where a box is cut, and none
# where it is not.  A right-to-left line that does not fit ends in the low dots at the box's left edge.
timeout 60 "$browser" --render --width=300 --height=900 --output="$work/marks.ppm" "$work/marks.html" > "$work/marks.out" 2>&1
timeout 60 /usr/bin/python3 -I - "$work/marks.ppm" <<'PY' > "$work/marks.got"
import sys

data = open(sys.argv[1], 'rb').read()
header = data.split(b'\n', 3)
width, height = (int(number) for number in header[1].split())
pixels = header[3]

def inked(left, right, top, bottom):
    for y in range(top, bottom):
        for x in range(left, right):
            if pixels[(y * width + x) * 3] < 160:
                return True
    return False

for name, top in (('over', 0), ('blocks', 100), ('empty-after', 200), ('exact', 300), ('float-only', 400), ('abs-after', 500)):
    print(name, 'ink' if inked(12, 45, top + 20, top + 40) else 'blank')
for name, top in (('rtl-over', 600), ('rtl-exact', 700)):
    print(name, 'ink' if inked(150, 188, top + 20, top + 40) else 'blank')

# The long line: dots (ink only low on the line) at the left edge, its text to their right.
top = 800
print('rtl-cut-upper', 'ink' if inked(0, 8, top + 20, top + 30) else 'blank')
print('rtl-cut-lower', 'ink' if inked(0, 8, top + 30, top + 40) else 'blank')
print('rtl-cut-text', 'ink' if inked(100, 200, top + 20, top + 40) else 'blank')
PY
printf '%s\n' 'over ink' 'blocks ink' 'empty-after ink' 'exact blank' 'float-only blank' 'abs-after blank' \
	'rtl-over ink' 'rtl-exact blank' 'rtl-cut-upper blank' 'rtl-cut-lower ink' 'rtl-cut-text ink' > "$work/marks.expected"
if ! diff "$work/marks.expected" "$work/marks.got"; then
	echo "browser-line-clamp-host-test: ellipses differ"
	failed=1
fi

# The verdict.
if [ "$failed" -eq 0 ]; then
	echo "browser-line-clamp-host-test: PASS"
	exit 0
fi
echo "browser-line-clamp-host-test: FAIL"
exit 1
