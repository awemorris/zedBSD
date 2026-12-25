#!/bin/sh
# Checks that removing an element (or its ancestor) from the document resets
# its scroll position (including textarea), while display:none and visibility
# changes preserve it, detached scrollTop writes are ignored, and scroll events
# match expected counts (CSSOM View / HTML).
# Last line: browser-scroll-reset-on-remove-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-reset-on-remove-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-reset-on-remove}
name=browser-scroll-reset-on-remove-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroll position reset on DOM removal</title>
<body style="margin:0">
<div id=p><div id=s style="overflow:auto;width:100px;height:50px"><div style="width:500px;height:500px"></div></div><b id=m></b></div>
<div id=q></div>
<textarea id=ta style="height:40px">1
2
3
4
5
6
7
8</textarea>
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
var s = document.getElementById('s');
var p = document.getElementById('p');
var q = document.getElementById('q');
var m = document.getElementById('m');
var ta = document.getElementById('ta');

function runCase(label, fn, wantY, wantX) {
	s.scrollTop = 100;
	s.scrollLeft = 80;
	fn();
	var ok = s.scrollTop === wantY && (wantX === undefined || s.scrollLeft === wantX);
	check(label, ok, 'got top=' + s.scrollTop + ' left=' + s.scrollLeft + ' want top=' + wantY + (wantX !== undefined ? ' left=' + wantX : ''));
}

runCase('remove-append', function () { p.removeChild(s); p.appendChild(s); }, 0, 0);
runCase('insertBefore', function () { p.insertBefore(s, m); }, 0, 0);
runCase('other-parent', function () { q.appendChild(s); }, 0, 0);
runCase('parent-moved', function () { p.appendChild(q); }, 0, 0);
runCase('inner-parent', function () { var d = document.createElement('div'); p.replaceChild(d, q); d.appendChild(q); }, 0, 0);
runCase('display-none-read', function () { s.style.display = 'none'; s.offsetTop; s.style.display = ''; s.offsetTop; }, 100, 80);
runCase('display-none-noread', function () { s.style.display = 'none'; s.style.display = ''; }, 100, 80);
runCase('visibility-hidden', function () { s.style.visibility = 'hidden'; s.offsetTop; s.style.visibility = ''; }, 100, 80);
runCase('detached-write', function () { q.removeChild(s); s.scrollTop = 60; s.scrollLeft = 40; q.appendChild(s); }, 0, 0);

ta.scrollTop = 30;
ta.parentNode.appendChild(ta);
check('textarea-move', ta.scrollTop === 0, 'got ' + ta.scrollTop);

s.scrollTop = 100;
q.appendChild(s);
var ev = 0;
s.onscroll = function () { ev++; };
setTimeout(function () {
	check('scroll-event-after-move', s.scrollTop === 0 && ev === 1, 'got top=' + s.scrollTop + ' ev=' + ev);
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 300);
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
