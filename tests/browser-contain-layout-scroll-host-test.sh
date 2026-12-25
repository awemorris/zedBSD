#!/bin/sh
# Checks that a box with layout containment (contain: layout, content, strict)
# treats its overflow as ink overflow that does not contribute to any
# ancestor's scrollable overflow area, while contain: size and style still
# contribute and the layout-contained box's own scroll area is unchanged
# (CSS Containment 2 section 3.2).
# Last line: browser-contain-layout-scroll-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-contain-layout-scroll-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-contain-layout-scroll}
name=browser-contain-layout-scroll-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>contain layout scroll overflow</title>
<style>body { margin: 0; }</style>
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

function measureAncestor(containVal, overflowVal) {
	var wrap = document.createElement('div');
	wrap.innerHTML =
		'<div style="overflow:' + overflowVal + ';width:80px;height:80px">' +
			'<div style="contain:' + containVal + ';width:40px;height:40px">' +
				'<div style="width:200px;height:210px"></div>' +
			'</div>' +
		'</div>';
	document.body.appendChild(wrap);
	var scroller = wrap.firstChild;
	return scroller.scrollWidth + 'x' + scroller.scrollHeight;
}

check('contain-layout-auto', measureAncestor('layout', 'auto') === '80x80', 'got ' + measureAncestor('layout', 'auto'));
check('contain-layout-hidden', measureAncestor('layout', 'hidden') === '80x80', 'got ' + measureAncestor('layout', 'hidden'));
check('contain-content-hidden', measureAncestor('content', 'hidden') === '80x80', 'got ' + measureAncestor('content', 'hidden'));
check('contain-strict-hidden', measureAncestor('strict', 'hidden') === '80x80', 'got ' + measureAncestor('strict', 'hidden'));
check('contain-paint-hidden', measureAncestor('paint', 'hidden') === '80x80', 'got ' + measureAncestor('paint', 'hidden'));
check('contain-size-hidden', measureAncestor('size', 'hidden') === '200x210', 'got ' + measureAncestor('size', 'hidden'));
check('contain-style-hidden', measureAncestor('style', 'hidden') === '200x210', 'got ' + measureAncestor('style', 'hidden'));

// The layout-contained box's own scrollable overflow must still include its child.
var selfWrap = document.createElement('div');
selfWrap.innerHTML =
	'<div style="contain:layout;overflow:auto;width:40px;height:40px">' +
		'<div style="width:200px;height:210px"></div>' +
	'</div>';
document.body.appendChild(selfWrap);
var selfBox = selfWrap.firstChild;
var selfSize = selfBox.scrollWidth + 'x' + selfBox.scrollHeight;
check('contain-layout-own-scroll', selfSize === '200x210', 'got ' + selfSize);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
