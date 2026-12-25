#!/bin/sh
# Checks that list-style-position: inside generates an inline marker box before
# a block child (creating a marker-only line) and gives an empty list item one
# line height, while list-style-type: none and list-style-position: outside are
# unchanged (CSS Lists 3 section 3.1).
# Last line: browser-list-marker-inside-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-inside-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-inside}
name=browser-list-marker-inside-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>list-style-position inside marker line</title>
<style>* { line-height: 20px; } ul { margin: 0; padding: 0; } .i { list-style-position: inside; }</style>
<body style="margin:0;font:16px sans-serif">
<ul class=i id=l1><li><div>hi</div></li></ul>
<ul class=i id=l2><li>hi<div>x</div></li></ul>
<ul class=i id=l3><li></li></ul>
<ul class=i id=l4><li><div></div>t</li></ul>
<ul class=i id=l5 style="list-style-type:none"><li><div>hi</div></li></ul>
<ul class=i id=l6><li><div style="float:left">f</div><div>hi</div></li></ul>
<ul id=l7><li><div>hi</div></li></ul>
<ul class=i id=l8><li><ul class=i><li>a</li></ul></li></ul>
<ul class=i id=l9><li><p style="margin:10px 0">hi</p></li></ul>
<ul class=i id=l10><li> </li></ul>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' want ' + want);
		failed = 1;
	}
}
function measure(id) {
	var e = document.getElementById(id);
	var d = e.querySelector('div,ul,p');
	return e.offsetHeight + (d ? ',' + Math.round(d.getBoundingClientRect().top - e.getBoundingClientRect().top) : '');
}
check('inside-block-first', measure('l1'), '40,20');
check('inside-text-then-block', measure('l2'), '40,20');
check('inside-empty', measure('l3'), '20');
check('inside-empty-block-then-text', measure('l4'), '40,20');
check('inside-none', measure('l5'), '20,0');
check('inside-float-then-block', measure('l6'), '40,0');
check('outside-block-first', measure('l7'), '20,0');
check('inside-nested-ul', measure('l8'), '40,20');
check('inside-block-margin', measure('l9'), '50,30');
check('inside-whitespace-only', measure('l10'), '20');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
