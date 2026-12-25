#!/bin/sh
# Checks elementFromPoint hit testing for overlapping in-flow siblings with
# negative margins: later sibling's text or inline-block wins, while empty or
# uncovered areas fall through to the earlier sibling's text, and float,
# relative, pointer-events:none, and visibility:hidden remain unchanged
# (CSS 2.2 Appendix E).
# Last line: browser-hit-overlapping-sibling-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-hit-overlapping-sibling-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-hit-overlapping-sibling}
name=browser-hit-overlapping-sibling-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>overlapping sibling hit test</title>
<style>* { font: 10px/20px monospace; margin: 0; }</style>
<body style="min-height:300px">
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}
function hit(label, html, want, dx, dy) {
	var d = document.createElement('div');
	d.innerHTML = '<div style="position:relative;width:200px">' + html + '</div>';
	document.body.append(d);
	var b = d.firstChild.getBoundingClientRect();
	var e = document.elementFromPoint(b.left + (dx || 5), b.top + (dy || 25));
	check(label, e ? (e.id || e.tagName) : 'null', want);
	d.remove();
}

hit('neg', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px">bbbb</p>', 'q1');
hit('neg-empty', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px;height:20px"></p>', 'p1');
hit('neg-bg', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px;background:red">b</p>', 'q1', 50);
hit('neg-side', '<p id=p1>aaaaaaaaaaaaaaaaaaaa<br>aaaaaaaaaaaaaaaaaaaa</p><p id=q1 style="margin-top:-20px">b</p>', 'p1', 50);
hit('span', '<p id=p1>aaaa<br><b id=s1>aaaa</b></p><p id=q1 style="margin-top:-20px"><b id=s2>bbbb</b></p>', 's2');
hit('span-block', '<p id=p1>aaaa<br><b id=s1>aaaa</b></p><div id=q1 style="margin-top:-20px;height:20px"></div>', 's1');
hit('nested', '<div id=o1><p id=p1>aaaa<br>aaaa</p></div><div id=o2><p id=q1 style="margin-top:-20px">bbbb</p></div>', 'q1');
hit('three', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px">bbbb</p><p id=r1 style="margin-top:-20px">cccc</p>', 'r1');
hit('float', '<p id=f1 style="float:left">ffff<br>ffff</p><p id=q1 style="margin-top:0">bb</p>', 'f1');
hit('float-over', '<p id=p1>aaaa<br>aaaa</p><p id=f1 style="float:left;margin-top:-20px">ffff</p>', 'p1');
hit('rel', '<p id=p1 style="position:relative">aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px">bbbb</p>', 'p1');
hit('pen', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px;pointer-events:none">bbbb</p>', 'p1');
hit('vis', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px;visibility:hidden">bbbb</p>', 'p1');
hit('ib', '<p id=p1>aaaa<br>aaaa</p><p id=q1 style="margin-top:-20px"><i id=i1 style="display:inline-block;width:20px;height:20px"></i></p>', 'i1');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
