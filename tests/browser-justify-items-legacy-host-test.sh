#!/bin/sh
# Checks justify-items legacy keyword parsing, canonical serialization, inheritance,
# and place-items shorthand handling per CSS Box Alignment Level 3 sections 6.2 & 6.3.
# Also verifies non-legacy controls and post-render dynamic mutation.
# Last line: browser-justify-items-legacy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-justify-items-legacy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-justify-items-legacy}
name=browser-justify-items-legacy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#par { justify-items: legacy center; }
#ch1 { justify-items: legacy; }
#ch3 { justify-items: start; }
</style><body>
<div id=box></div>
<div id=par><div id=ch1></div><div id=ch2></div><div id=ch3></div></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = '';
	d.style.setProperty(prop, val);
	console.log('CHK', prop, val, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']', CSS.supports(prop, val));
}
['legacy', 'legacy center', 'center legacy', 'legacy left', 'left legacy', 'legacy right', 'right legacy', 'legacy stretch', 'legacy start', 'center'].forEach(function (v) {
	check('justify-items', v);
});
['legacy', 'legacy center', 'center legacy', 'center legacy left'].forEach(function (v) {
	check('place-items', v);
});
console.log('CHK inh',
	getComputedStyle(document.getElementById('par')).justifyItems,
	'|', getComputedStyle(document.getElementById('ch1')).justifyItems,
	'|', getComputedStyle(document.getElementById('ch2')).justifyItems,
	'|', getComputedStyle(document.getElementById('ch3')).justifyItems);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=p><div id=c style="justify-items: legacy"></div></div>
<script>
setTimeout(function () {
	var p = document.getElementById('p');
	var c = document.getElementById('c');
	var before = getComputedStyle(c).justifyItems;
	p.style.justifyItems = 'legacy right';
	var after = getComputedStyle(c).justifyItems;
	console.log('DYN', before, '|', after);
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
	'CHK justify-items legacy [legacy] [normal] true',
	'CHK justify-items legacy center [legacy center] [legacy center] true',
	'CHK justify-items center legacy [legacy center] [legacy center] true',
	'CHK justify-items legacy left [legacy left] [legacy left] true',
	'CHK justify-items left legacy [legacy left] [legacy left] true',
	'CHK justify-items legacy right [legacy right] [legacy right] true',
	'CHK justify-items right legacy [legacy right] [legacy right] true',
	'CHK justify-items legacy stretch [] [normal] false',
	'CHK justify-items legacy start [] [normal] false',
	'CHK justify-items center [center] [center] true',
	'CHK place-items legacy [] [normal] false',
	'CHK place-items legacy center [] [normal] false',
	'CHK place-items center legacy [center legacy] [center normal] true',
	'CHK place-items center legacy left [center legacy left] [center legacy left] true',
	'CHK inh legacy center | legacy center | legacy center | start',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN normal | legacy right']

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
