#!/bin/sh
# Checks space and round keywords and two-value canonicalization for mask-repeat
# and background-repeat per CSS Backgrounds and Borders Level 3 section 3.4.
# Also verifies single-layer clipping, repeat/no-repeat controls, and post-render mutation.
# Last line: browser-repeat-space-round-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-repeat-space-round-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-repeat-space-round.XXXXXX")}
name=browser-repeat-space-round-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box style="width:100px;height:100px"></div>
<script>
var d = document.getElementById('box');
function check(prop, val) {
	d.style.cssText = 'width:100px;height:100px;';
	d.style.setProperty(prop, val);
	console.log('CHK', prop, val, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']', CSS.supports(prop, val));
}
['space round', 'round space', 'space', 'round', 'repeat no-repeat', 'no-repeat repeat', 'repeat-x', 'no-repeat space, round'].forEach(function (v) {
	check('mask-repeat', v);
});
['space round', 'repeat no-repeat', 'no-repeat'].forEach(function (v) {
	check('background-repeat', v);
});
</script>
</body>
</html>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:100px;height:100px;background-repeat:repeat"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.backgroundRepeat = 'space round';
	d.style.maskRepeat = 'repeat no-repeat';
	console.log('DYN', '[' + getComputedStyle(d).backgroundRepeat + ']', '[' + d.style.maskRepeat + ']', '[' + getComputedStyle(d).maskRepeat + ']');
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
	'CHK mask-repeat space round [space round] [space round] true',
	'CHK mask-repeat round space [round space] [round space] true',
	'CHK mask-repeat space [space] [space] true',
	'CHK mask-repeat round [round] [round] true',
	'CHK mask-repeat repeat no-repeat [repeat-x] [repeat-x] true',
	'CHK mask-repeat no-repeat repeat [repeat-y] [repeat-y] true',
	'CHK mask-repeat repeat-x [repeat-x] [repeat-x] true',
	'CHK mask-repeat no-repeat space, round [no-repeat space, round] [no-repeat space] true',
	'CHK background-repeat space round [space round] [space round] true',
	'CHK background-repeat repeat no-repeat [repeat-x] [repeat-x] true',
	'CHK background-repeat no-repeat [no-repeat] [no-repeat] true',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [space round] [repeat-x] [repeat-x]']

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
