#!/bin/sh
# Checks ASCII case-folding of type selectors longer than 256 code units
# per Selectors Level 4 section 5.1.
# Also verifies short type selectors (control) and post-render dynamic class/tag matching.
# Last line: browser-long-type-selector-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-long-type-selector-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-long-type-selector}
name=browser-long-type-selector-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=ctrl>ok</div>
<script>
var n = 'A' + 'bC'.repeat(200);
var e = document.createElement(n);
document.body.appendChild(e);
var st = document.createElement('style');
st.textContent = n + ' { color: rgb(0, 128, 0); } DIV { background-color: rgb(1, 2, 3); }';
document.head.appendChild(st);
console.log('CHK long', e.matches(n), e.matches(n.toLowerCase()), e.matches(n.toUpperCase()));
console.log('CHK style', getComputedStyle(e).color, getComputedStyle(document.getElementById('ctrl')).backgroundColor);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<script>
var n = 'X' + 'yZ'.repeat(180);
var st = document.createElement('style');
st.textContent = n + ' { color: rgb(10, 20, 30); }';
document.head.appendChild(st);
setTimeout(function () {
	var e = document.createElement(n);
	document.body.appendChild(e);
	console.log('DYN', e.matches(n.toUpperCase()), getComputedStyle(e).color);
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
	'CHK long true true true',
	'CHK style rgb(0, 128, 0) rgb(1, 2, 3)',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN true rgb(10, 20, 30)']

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
