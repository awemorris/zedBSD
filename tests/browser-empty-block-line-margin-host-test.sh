#!/bin/sh
# Checks that a zero-height block containing a line box (text, <br>, or an
# inline-block) does not collapse its top and bottom margins through itself,
# while an empty block (empty span, collapsible whitespace, or float only)
# still collapses through (CSS 2.2 section 8.3.1 & section 9.4.2).
# Last line: browser-empty-block-line-margin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-empty-block-line-margin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-empty-block-line-margin}
name=browser-empty-block-line-margin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>zero-height block with line margin collapse</title>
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

function measure(inner) {
	var wrap = document.createElement('div');
	wrap.innerHTML =
		'<div style="overflow:hidden">' +
			'<div style="margin:0;height:20px"></div>' +
			'<div style="margin:20px 0 30px;height:0">' + inner + '</div>' +
			'<div style="margin:0;height:10px"></div>' +
		'</div>';
	document.body.appendChild(wrap);
	var box = wrap.firstChild;
	var top = box.getBoundingClientRect().top;
	var ys = Array.prototype.map.call(box.children, function (c) {
		return Math.round(c.getBoundingClientRect().top - top);
	});
	return ys.join(',') + ' h' + box.offsetHeight;
}

// Cases with a line box or in-flow child: margins must NOT collapse through (0,40,70 h80).
var rText = measure('hi');
check('text-no-collapse', rText === '0,40,70 h80', 'got ' + rText);

var rBr = measure('<br>');
check('br-no-collapse', rBr === '0,40,70 h80', 'got ' + rBr);

var rIb = measure('<i style="display:inline-block"></i>');
check('inline-block-no-collapse', rIb === '0,40,70 h80', 'got ' + rIb);

var rNestedText = measure('<div style="height:0">hi</div>');
check('nested-zero-height-text-no-collapse', rNestedText === '0,40,70 h80', 'got ' + rNestedText);

var rChildBlock = measure('<div style="height:9px"></div>');
check('child-block-no-collapse', rChildBlock === '0,40,70 h80', 'got ' + rChildBlock);

// Empty / no-line-box cases: margins MUST still collapse through (0,40,50 h60).
var rSpan = measure('<span></span>');
check('empty-span-collapses', rSpan === '0,40,50 h60', 'got ' + rSpan);

var rSpace = measure(' ');
check('whitespace-only-collapses', rSpace === '0,40,50 h60', 'got ' + rSpace);

var rFloat = measure('<b style="float:left">x</b>');
check('float-only-collapses', rFloat === '0,40,50 h60', 'got ' + rFloat);

var rEmpty = measure('');
check('empty-collapses', rEmpty === '0,40,50 h60', 'got ' + rEmpty);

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
