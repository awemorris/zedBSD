#!/bin/sh
# Checks mixed percentage and angle calc() color stops in conic-gradient()
# per CSS Images Module Level 4 section 3.4.3.
# Also verifies linear/radial gradient controls and post-render dynamic mutation.
# Last line: browser-conic-gradient-calc-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-conic-gradient-calc-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-conic-gradient-calc.XXXXXX")}
name=browser-conic-gradient-calc-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box style="width:100px;height:100px"></div>
<script>
var d = document.getElementById('box');
function check(val) {
	d.style.cssText = 'width:100px;height:100px;';
	d.style.setProperty('background-image', val);
	console.log('CHK', '[' + d.style.backgroundImage + ']', '[' + getComputedStyle(d).backgroundImage + ']', CSS.supports('background-image', val));
}
check('conic-gradient(red calc(25% + 10deg), blue)');
check('conic-gradient(red calc(10deg + 10deg), blue calc(10% + 10%))');
check('conic-gradient(from calc(10deg + 1turn) at 1px 1px, red, blue)');
check('conic-gradient(red 10deg calc(50% - 5deg), blue)');
check('conic-gradient(red calc(10px + 10deg), blue)');
check('linear-gradient(red calc(10px + 10%), blue)');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:100px;height:100px;background-image:conic-gradient(red, blue)"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.backgroundImage = 'conic-gradient(red calc(25% + 10deg), blue)';
	console.log('DYN', '[' + getComputedStyle(d).backgroundImage + ']');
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
	'CHK [conic-gradient(red calc(25% + 10deg), blue)] [conic-gradient(rgb(255, 0, 0) 100deg, rgb(0, 0, 255))] true',
	'CHK [conic-gradient(red calc(20deg), blue calc(20%))] [conic-gradient(rgb(255, 0, 0) 20deg, rgb(0, 0, 255) 20%)] true',
	'CHK [conic-gradient(from calc(370deg) at 1px 1px, red, blue)] [conic-gradient(from 370deg at 1px 1px, rgb(255, 0, 0), rgb(0, 0, 255))] true',
	'CHK [conic-gradient(red 10deg, red calc(50% - 5deg), blue)] [conic-gradient(rgb(255, 0, 0) 10deg, rgb(255, 0, 0) 175deg, rgb(0, 0, 255))] true',
	'CHK [] [none] false',
	'CHK [linear-gradient(red calc(10% + 10px), blue)] [linear-gradient(rgb(255, 0, 0) calc(10% + 10px), rgb(0, 0, 255))] true',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [conic-gradient(rgb(255, 0, 0) 100deg, rgb(0, 0, 255))]']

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
