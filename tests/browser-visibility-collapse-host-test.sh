#!/bin/sh
# Checks visibility: collapse computed value, inheritance, and hidden/visible controls
# per CSS Display Module Level 4 / CSS 2.1 section 11.2.
# Also verifies post-render dynamic visibility mutation.
# Last line: browser-visibility-collapse-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-visibility-collapse-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-visibility-collapse}
name=browser-visibility-collapse-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#p { visibility: collapse; }
#h { visibility: hidden; }
#v { visibility: visible; }
#c3 { visibility: visible; }
</style><body>
<div id=p><span id=c1>a</span><span id=c2 style="visibility:inherit">b</span><span id=c3>c</span></div>
<div id=h><span id=hc>d</span></div>
<div id=v>e</div>
<script>
['p', 'c1', 'c2', 'c3', 'h', 'hc', 'v'].forEach(function (id) {
	var el = document.getElementById(id);
	console.log('CHK', id, getComputedStyle(el).visibility);
});
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=p><span id=c>x</span></div>
<script>
setTimeout(function () {
	var p = document.getElementById('p');
	var c = document.getElementById('c');
	p.style.visibility = 'collapse';
	var v1 = getComputedStyle(p).visibility + ',' + getComputedStyle(c).visibility;
	p.style.visibility = 'hidden';
	var v2 = getComputedStyle(p).visibility + ',' + getComputedStyle(c).visibility;
	console.log('DYN', v1, v2);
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
	'CHK p collapse',
	'CHK c1 collapse',
	'CHK c2 collapse',
	'CHK c3 visible',
	'CHK h hidden',
	'CHK hc hidden',
	'CHK v visible',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN collapse,collapse hidden,hidden']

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
