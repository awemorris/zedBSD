#!/bin/sh
# Checks canonical serialization of xywh() and rect() basic shapes on clip-path
# and shape-outside per CSS Shapes Module Level 1 section 4.3.
# Verifies 0->0px, round 0 omission, non-zero round preservation, default box omission,
# non-default box placement, lowercase function names, calc() preservation, and dynamic mutation.
# Last line: browser-shape-xywh-rect-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shape-xywh-rect-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-shape-xywh-rect}
name=browser-shape-xywh-rect-host-test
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
	console.log('CHK', prop, '[' + d.style.getPropertyValue(prop) + ']');
}
check('clip-path', 'xywh(0 0 10px 10px round 0)');
check('clip-path', 'XYWH(0 0 10px 10px)');
check('clip-path', 'rect(0 10px 10px 0)');
check('clip-path', 'rect(auto auto auto auto round 0px)');
check('clip-path', 'inset(1px round 0)');
check('clip-path', 'padding-box xywh(0 0 1px 1px)');
check('clip-path', 'xywh(0 0 1px 1px) border-box');
check('clip-path', 'rect(1px 2px 3px 4px round 1px 2px)');
check('clip-path', 'xywh(calc(10% + 1px) 0 10px 10px round 2px)');
check('shape-outside', 'xywh(0 0 10px 10px round 0)');
check('shape-outside', 'rect(0 10px 10px 0) margin-box');
check('shape-outside', 'padding-box rect(0 10px 10px 0)');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:100px;height:100px;clip-path:inset(1px)"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.clipPath = 'padding-box XYWH(0 0 20px 20px round 0)';
	console.log('DYN', '[' + d.style.clipPath + ']');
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
	'CHK clip-path [xywh(0px 0px 10px 10px)]',
	'CHK clip-path [xywh(0px 0px 10px 10px)]',
	'CHK clip-path [rect(0px 10px 10px 0px)]',
	'CHK clip-path [rect(auto auto auto auto)]',
	'CHK clip-path [inset(1px)]',
	'CHK clip-path [xywh(0px 0px 1px 1px) padding-box]',
	'CHK clip-path [xywh(0px 0px 1px 1px)]',
	'CHK clip-path [rect(1px 2px 3px 4px round 1px 2px)]',
	'CHK clip-path [xywh(calc(10% + 1px) 0px 10px 10px round 2px)]',
	'CHK shape-outside [xywh(0px 0px 10px 10px)]',
	'CHK shape-outside [rect(0px 10px 10px 0px)]',
	'CHK shape-outside [rect(0px 10px 10px 0px) padding-box]',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [xywh(0px 0px 20px 20px) padding-box]']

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
