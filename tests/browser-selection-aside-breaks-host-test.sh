#!/bin/sh
# Checks that Selection.toString() puts no line break around a box out of the
# flow (floating, or of position absolute or fixed), what becomes of the white
# space next to one, and that an item of a flex or grid box, whose float says
# nothing, still has its line.
# Last line: browser-selection-aside-breaks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-aside-breaks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-aside-breaks}
name=browser-selection-aside-breaks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection around boxes out of the flow</title>
<div id="root"></div>
<script>
var failed = 0;
function check(label, html, expected) {
	var s = getSelection(), got;
	root.innerHTML = html;
	s.removeAllRanges();
	s.selectAllChildren(root);
	got = s.toString();
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
// From one text to another: the texts of root that are not white space alone, by number, with the offsets in them.
function part(label, html, from, start, to, end, expected) {
	var s = getSelection(), w, n, list = [], got;
	root.innerHTML = html;
	w = document.createTreeWalker(root, 4);
	while ((n = w.nextNode()))
		if (/\S/.test(n.data))
			list.push(n);
	s.setBaseAndExtent(list[from], start, list[to], end);
	got = s.toString();
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}

// Floats.
check('float-in-line', '<p>x <span style="float:right">f</span> y</p>', 'x fy');
check('float-before-title', '<div><span style="float:right">2024</span>title</div><div><span style="float:right">2025</span>title2</div>', '2024title\n2025title2');
check('float-after-title', '<p>title <span style="float:right">d</span></p><p>next</p>', 'titled\n\nnext');
check('float-pair', '<div><div style="float:left">a</div><div style="float:left">b</div></div><p>c</p>', 'ab\nc');
check('float-list', '<ul><li style="float:left">a</li><li style="float:left">b</li></ul>', 'ab');
check('float-image', '<p><img style="float:left" width=9 height=9>y</p><p>z</p>', 'y\n\nz');
check('float-paragraph', '<p>a</p><p style="float:left">b</p><p>c</p>', 'a\n\nb\nc');
check('float-empty', '<p>a</p><div style="float:left"></div><p>c</p>', 'a\n\nc');
part('float-start', '<div>a</div><div style="float:left">b</div><div>c</div>', 0, 1, 2, 1, 'b\nc');

// Positioned boxes.
check('absolute-in-word', '<p>c<span style="position:absolute">x</span>f</p>', 'cxf');
check('absolute-in-line', '<p>c <span style="position:absolute">x</span> f</p>', 'c xf');
check('absolute-block', '<div style="position:relative">a<div style="position:absolute">t</div></div><p>b</p>', 'at\nb');
check('absolute-empty', '<p>a <span style="position:absolute"></span> b</p>', 'a b');
part('fixed-start', '<div>a</div><div style="position:fixed">b</div><div>c</div>', 0, 1, 1, 1, 'b');

// What stays as it was.
check('relative', '<p>a <span style="position:relative">b</span> c</p>', 'a b c');
check('flow', '<div>a<div>b</div>c</div>', 'a\nb\nc');
check('flex-item', '<div style="display:flex"><div style="float:left">a</div><div style="float:left">b</div></div>', 'a\nb');
check('grid-item', '<div style="display:grid"><div style="float:left">a</div><div>b</div></div>', 'a\nb');

// innerText still has a line for a floating block.
root.innerHTML = '<div>a</div><div style="float:left">b</div>c';
if (root.innerText !== 'a\nb\nc') {
	console.log('FAIL inner-text: ' + JSON.stringify(root.innerText));
	failed = 1;
}

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
