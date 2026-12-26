#!/bin/sh
# Checks safe/unsafe overflow-position validation and computed value serialization
# for CSS Box Alignment Level 3 section 4.4 (align-self, justify-self, align-items,
# justify-items, align-content, justify-content).
# Also verifies plain alignment controls and post-render dynamic mutation.
# Last line: browser-align-overflow-position-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-align-overflow-position-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-align-overflow-position.XXXXXX")}
name=browser-align-overflow-position-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = '';
	d.style.setProperty(prop, val);
	console.log('CHK', prop, val, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']', CSS.supports(prop, val));
}
check('align-self', 'unsafe center');
check('align-self', 'unsafe end');
check('align-self', 'safe center');
check('align-self', 'unsafe start');
check('align-self', 'unsafe stretch');
check('align-self', 'center');
check('justify-self', 'unsafe end');
check('justify-self', 'unsafe left');
check('justify-self', 'safe right');
check('justify-self', 'unsafe anchor-center');
check('justify-self', 'safe anchor-center');
check('align-self', 'unsafe anchor-center');
check('align-self', 'safe anchor-center');
check('align-items', 'unsafe center');
check('align-items', 'unsafe flex-end');
check('justify-items', 'unsafe center');
check('justify-items', 'unsafe anchor-center');
check('align-content', 'unsafe center');
check('align-content', 'unsafe space-between');
check('align-content', 'unsafe anchor-center');
check('justify-content', 'unsafe center');
check('justify-content', 'unsafe left');
check('justify-content', 'unsafe anchor-center');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="justify-content: safe center">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	var before = getComputedStyle(d).justifyContent;
	d.style.justifyContent = 'unsafe left';
	var after = getComputedStyle(d).justifyContent;
	console.log('DYN', before, after);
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
	'CHK align-self unsafe center [unsafe center] [unsafe center] true',
	'CHK align-self unsafe end [unsafe end] [unsafe end] true',
	'CHK align-self safe center [safe center] [safe center] true',
	'CHK align-self unsafe start [unsafe start] [unsafe start] true',
	'CHK align-self unsafe stretch [] [auto] false',
	'CHK align-self center [center] [center] true',
	'CHK justify-self unsafe end [unsafe end] [unsafe end] true',
	'CHK justify-self unsafe left [unsafe left] [unsafe left] true',
	'CHK justify-self safe right [safe right] [safe right] true',
	'CHK justify-self unsafe anchor-center [unsafe anchor-center] [anchor-center] true',
	'CHK justify-self safe anchor-center [safe anchor-center] [anchor-center] true',
	'CHK align-self unsafe anchor-center [unsafe anchor-center] [anchor-center] true',
	'CHK align-self safe anchor-center [safe anchor-center] [anchor-center] true',
	'CHK align-items unsafe center [unsafe center] [unsafe center] true',
	'CHK align-items unsafe flex-end [unsafe flex-end] [unsafe flex-end] true',
	'CHK justify-items unsafe center [unsafe center] [unsafe center] true',
	'CHK justify-items unsafe anchor-center [] [normal] false',
	'CHK align-content unsafe center [unsafe center] [unsafe center] true',
	'CHK align-content unsafe space-between [] [normal] false',
	'CHK align-content unsafe anchor-center [] [normal] false',
	'CHK justify-content unsafe center [unsafe center] [unsafe center] true',
	'CHK justify-content unsafe left [unsafe left] [unsafe left] true',
	'CHK justify-content unsafe anchor-center [] [normal] false',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN safe center unsafe left']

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
