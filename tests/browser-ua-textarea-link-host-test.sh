#!/bin/sh
# Checks UA defaults for textarea (overflow: auto, cursor: text, visible->auto)
# and hyperlinks (a:link / a:visited cursor: pointer; bare <a> cursor: auto),
# and verifies textarea scrolling still works without double-scrolling
# (HTML Rendering / CSS Overflow 3 / CSS UI 4).
# Last line: browser-ua-textarea-link-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-ua-textarea-link-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-ua-textarea-link}
name=browser-ua-textarea-link-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>UA textarea overflow/cursor and link cursor</title>
<body style="margin:0">
<textarea id=ta style="height:40px">1
2
3
4
5
6
7
8</textarea>
<textarea id=tb style="overflow:visible"></textarea>
<textarea id=tc style="overflow:hidden"></textarea>
<textarea id=td style="overflow:scroll"></textarea>
<textarea id=te style="overflow:clip"></textarea>
<textarea id=tf style="cursor:crosshair"></textarea>
<a id=a href="#">x</a>
<a id=a2>y</a>
<a id=a3 href="#" style="cursor:default">z</a>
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
var c = getComputedStyle;
check('ta-overflow-x', c(ta).overflowX, 'auto');
check('ta-overflow-y', c(ta).overflowY, 'auto');
check('ta-cursor', c(ta).cursor, 'text');
check('tb-visible-to-auto', c(tb).overflowX + ' ' + c(tb).overflowY, 'auto auto');
check('tc-hidden-kept', c(tc).overflowX + ' ' + c(tc).overflowY, 'hidden hidden');
check('td-scroll-kept', c(td).overflowX + ' ' + c(td).overflowY, 'scroll scroll');
check('te-clip-kept', c(te).overflowX + ' ' + c(te).overflowY, 'clip clip');
check('tf-author-cursor', c(tf).cursor, 'crosshair');
check('a-link-cursor', c(a).cursor, 'pointer');
check('a-no-href-cursor', c(a2).cursor, 'auto');
check('a-author-cursor', c(a3).cursor, 'default');

ta.scrollTop = 20;
check('ta-scroll-works', String(ta.scrollTop > 0 && ta.scrollHeight > ta.clientHeight), 'true');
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
