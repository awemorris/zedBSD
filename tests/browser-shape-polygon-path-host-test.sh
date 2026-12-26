#!/bin/sh
# Checks polygon(evenodd, ...) and path(...) specified and computed serialization
# for clip-path and shape-outside per CSS Shapes Module Level 1 section 4.3.
# Covers nonzero omission, curves, relative commands, and post-render dynamic mutation.
# Last line: browser-shape-polygon-path-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shape-polygon-path-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-shape-polygon-path}
name=browser-shape-polygon-path-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box style="width:200px;height:100px"></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = 'width:200px;height:100px;';
	d.style.setProperty(prop, val);
	console.log('CHK', prop, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']');
}
check('clip-path', 'polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)');
check('clip-path', 'polygon(nonzero, 0px 0px, 10px 0px, 10px 10px)');
check('clip-path', 'path(evenodd, "M0 0L10 0L10 10Z")');
check('clip-path', 'path(nonzero, "M0 0L10 0L10 10Z")');
check('clip-path', 'path("M0,0 l10 0 h5 v5 z")');
check('clip-path', 'path("M0 0 C1 2,3 4,5 6 Q7 8 9 10 A1 2 0 1 0 3 4 Z")');
check('shape-outside', 'polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)');
check('shape-outside', 'polygon(nonzero, 0px 0px, 10px 0px, 10px 10px)');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:100px;height:100px;clip-path:polygon(0px 0px, 10px 0px, 10px 10px)"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.clipPath = 'path(evenodd, "M0 0L20 0L20 20Z")';
	console.log('DYN', '[' + d.style.clipPath + ']', '[' + getComputedStyle(d).clipPath + ']');
}, 300);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run test)"
	exit 1
}
timeout 30 "$browser" --run --settle-ms=800 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "$name: FAIL (run dyn)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" "$work/dyn.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'CHK ')
want = [
	'CHK clip-path [polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)] [polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)]',
	'CHK clip-path [polygon(0px 0px, 10px 0px, 10px 10px)] [polygon(0px 0px, 10px 0px, 10px 10px)]',
	'CHK clip-path [path(evenodd, "M 0 0 L 10 0 L 10 10 Z")] [path(evenodd, "M 0 0 L 10 0 L 10 10 Z")]',
	'CHK clip-path [path("M 0 0 L 10 0 L 10 10 Z")] [path("M 0 0 L 10 0 L 10 10 Z")]',
	'CHK clip-path [path("M 0 0 l 10 0 h 5 v 5 Z")] [path("M 0 0 L 10 0 H 15 V 5 Z")]',
	'CHK clip-path [path("M 0 0 C 1 2 3 4 5 6 Q 7 8 9 10 A 1 2 0 1 0 3 4 Z")] [path("M 0 0 C 1 2 3 4 5 6 Q 7 8 9 10 A 1 2 0 1 0 3 4 Z")]',
	'CHK shape-outside [polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)] [polygon(evenodd, 0px 0px, 10px 0px, 10px 10px)]',
	'CHK shape-outside [polygon(0px 0px, 10px 0px, 10px 10px)] [polygon(0px 0px, 10px 0px, 10px 10px)]',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [path(evenodd, "M 0 0 L 20 0 L 20 20 Z")] [path(evenodd, "M 0 0 L 20 0 L 20 20 Z")]']

ok = True
if got != want:
	ok = False
	for a, b in zip(got, want):
		if a != b:
			print('MISMATCH got:', a, '| want:', b)
	if len(got) != len(want):
		print('COUNT got:', len(got), 'want:', len(want))
if dyn != want_dyn:
	ok = False
	print('DYN got:', dyn, '| want:', want_dyn)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
