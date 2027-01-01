#!/bin/sh
# Checks text-wrap: balance (CSS Text 4): a paragraph of two to six lines is
# made as narrow as keeps its lines and height, forced breaks part the
# paragraphs, alignment keeps the block's width, vertical lines are balanced as
# horizontal ones are, and nowrap, long words, long paragraphs, ruby, tabs,
# shaped floats and a line clamp that cuts keep their lines.
# Last line: browser-text-wrap-balance-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-wrap-balance-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-text-wrap-balance.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-text-wrap-balance-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>text-wrap balance</title>
<style>
body { font: 16px/20px monospace; }
p { width: 200px; margin: 0; display: flow-root; }
.b { text-wrap: balance; }
.w { text-wrap: wrap; }
.clamp { display: -webkit-box; -webkit-box-orient: vertical; -webkit-line-clamp: 2; overflow: hidden; }
.f { float: left; width: 50px; height: 10px; }
.s { float: left; width: 80px; height: 80px; shape-outside: circle(); }
</style>
<body>
<div id="pages"></div>
<script>
var pages = document.getElementById('pages');
var failed = 0;
var all = 'aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn oooo pppp qqqq rrrr ssss tttt uuuu vvvv wwww xxxx yyyy'.split(' ');

function words(n) {
	return all.slice(0, n).join(' ');
}

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function paragraph(className, style, html) {
	var p = document.createElement('p');
	p.className = className;
	p.style.cssText = style;
	p.innerHTML = html;
	pages.appendChild(p);
	return p;
}

/* The rectangle of each word of a paragraph, from the paragraph's left and top. */
function rects(p) {
	var origin = p.getBoundingClientRect();
	var found = [];
	var walker = document.createTreeWalker(p, NodeFilter.SHOW_TEXT);
	var node;
	while ((node = walker.nextNode()) !== null) {
		var match;
		var word = /\S+/g;
		while ((match = word.exec(node.data)) !== null) {
			var range = document.createRange();
			range.setStart(node, match.index);
			range.setEnd(node, match.index + match[0].length);
			var r = range.getClientRects()[0];
			found.push({ left: r.left - origin.left, right: r.right - origin.left, top: r.top - origin.top });
		}
	}
	return found;
}

/* The lines of a paragraph's words, from the top: the words of each, its left edge and its right one. */
function lines(p) {
	var made = [];
	rects(p).forEach(function (r) {
		var top = Math.round(r.top);
		var line = made.filter(function (l) { return l.top === top; })[0];
		if (line === undefined) {
			line = { top: top, count: 0, left: r.left, right: r.right };
			made.push(line);
		}
		line.count++;
		line.left = Math.min(line.left, r.left);
		line.right = Math.max(line.right, r.right);
	});
	made.sort(function (a, b) { return a.top - b.top; });
	return made;
}

function counts(p) {
	return lines(p).map(function (l) { return l.count; }).join();
}

/* How many words each vertical line has, from the block's first line: the leftmost one (step 1) or the rightmost one (-1). */
function columnCounts(p, step) {
	var made = {};
	rects(p).forEach(function (r) {
		var left = Math.round(r.left);
		made[left] = (made[left] || 0) + 1;
	});
	return Object.keys(made).map(Number).sort(function (a, b) { return (a - b) * step; }).map(function (left) {
		return made[left];
	}).join();
}

function places(p) {
	return rects(p).map(function (r) { return Math.round(r.left) + ':' + Math.round(r.top); }).join(' ');
}

/* The same content, wrapped as usual, keeps every word where it is. */
function same(label, style, html) {
	var balanced = paragraph('b', style, html);
	var wrapped = paragraph('w', style, html);
	check(label, places(balanced), places(wrapped));
}

[[4, '4'], [5, '3,2'], [6, '3,3'], [9, '3,3,3'], [13, '4,4,4,1'], [25, '4,4,4,4,4,4,1']].forEach(function (c) {
	check(c[0] + ' words', counts(paragraph('b', '', words(c[0]))), c[1]);
});

var p = paragraph('b', 'text-align: center', words(5));
check('center lines', counts(p), '3,2');
check('center', Math.abs(lines(p)[0].left - (200 - lines(p)[0].right)) <= 1, true);
p = paragraph('b', 'text-align: right', words(5));
check('right lines', counts(p), '3,2');
check('right', Math.round(lines(p)[0].right), 200);
p = paragraph('b', 'direction: rtl', words(5));
check('rtl lines', counts(p), '3,2');
check('rtl', Math.round(lines(p)[0].right), 200);

check('forced break', counts(paragraph('b', '', words(5) + '<br>' + words(5))), '3,2,3,2');

p = paragraph('b', 'text-indent: 40px', words(5));
check('indent lines', lines(p).length, 2);
check('indent', Math.round(lines(p)[0].left), 40);

same('long word', '', 'abcdefghijklmnopqrstuvwx ' + words(3));
var nowrap = paragraph('', 'white-space: nowrap; text-wrap-style: balance', words(5));
check('nowrap', places(nowrap), places(paragraph('', 'white-space: nowrap', words(5))));

check('clamp 5 words', counts(paragraph('b clamp', '', words(5))), '3,2');

var floatBalanced = paragraph('b', '', '<span class="f"></span>' + words(5));
var floatWrapped = paragraph('w', '', '<span class="f"></span>' + words(5));
check('float lines', lines(floatBalanced).length, lines(floatWrapped).length);
check('float height', floatBalanced.offsetHeight, floatWrapped.offsetHeight);
check('float last line', lines(floatBalanced)[lines(floatBalanced).length - 1].count >= 2, true);

p = paragraph('b', 'width: fit-content; max-width: 200px', words(5));
check('fit-content width', p.offsetWidth, paragraph('w', 'width: fit-content; max-width: 200px', words(5)).offsetWidth);
check('fit-content lines', counts(p), '3,2');

p = paragraph('b', '', words(9));
check('before the change', counts(p), '3,3,3');
p.style.width = '300px';
p.offsetHeight;
p.style.width = '200px';
check('after the change', counts(p), '3,3,3');

/* Vertical lines are balanced too: a block 200px tall keeps its three lines, each of three words. */
[['vertical-rl', -1], ['vertical-lr', 1], ['sideways-rl', -1], ['sideways-lr', 1]].forEach(function (c) {
	var style = 'height: 200px; width: auto; writing-mode: ' + c[0];
	var balanced = paragraph('b', style, words(9));
	var wrapped = paragraph('w', style, words(9));
	check(c[0], columnCounts(balanced, c[1]), '3,3,3');
	check(c[0] + ' wrapped as usual', columnCounts(wrapped, c[1]), '4,4,1');
	check(c[0] + ' width', balanced.offsetWidth, wrapped.offsetWidth);
});

same('ruby', '', '<ruby>aaaa<rt>a</rt></ruby> ' + all.slice(1, 5).join(' '));
same('tab', 'white-space: pre-wrap', 'aaaa\tbbbb cccc dddd eeee');
same('shaped float', '', '<span class="s"></span>' + words(5));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/test.out"
status=0
grep -q '^DONE PASS$' "$work/test.out" || status=1

# A clamp that cuts keeps the lines it had: the picture is that of the lines wrapped as usual.
for wrap in balance wrap; do
	cat > "$work/$wrap.html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>
body { font: 16px/20px monospace; margin: 8px; }
p { width: 200px; margin: 0; text-wrap: $wrap; display: -webkit-box; -webkit-box-orient: vertical; -webkit-line-clamp: 2; overflow: hidden; }
</style>
<p>aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm</p>
<div>after</div>
HTML
	timeout 60 "$browser" --render --settle-ms=300 --width=240 --height=100 --output="$work/$wrap.ppm" "$work/$wrap.html" > "$work/$wrap.out" 2>&1
done
if [ -s "$work/balance.ppm" ] && cmp -s "$work/balance.ppm" "$work/wrap.ppm"; then
	echo "PASS clamp 13 words"
else
	echo "FAIL clamp 13 words"
	status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
