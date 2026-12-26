#!/bin/sh
# Checks outline-style: auto and computed outline shorthand serialization
# per CSS Basic User Interface Module Level 4 section 4.1.
# Also verifies outline: none/solid controls and post-render dynamic outline mutation.
# Last line: browser-outline-auto-computed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-outline-auto-computed-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-outline-auto-computed}
name=browser-outline-auto-computed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d></div>
<script>
var d = document.getElementById('d');
['auto', 'none', 'hidden', 'solid'].forEach(function (v) {
	d.style.cssText = '';
	d.style.setProperty('outline-style', v);
	console.log('CHK style', v, '[' + d.style.outlineStyle + ']', '[' + getComputedStyle(d).outlineStyle + ']', CSS.supports('outline-style', v));
});
['auto', 'auto 3px red', 'red auto', 'none', '2px solid blue', 'none 5px red'].forEach(function (v) {
	d.style.cssText = '';
	d.style.setProperty('outline', v);
	var cs = getComputedStyle(d);
	console.log('CHK sh', v, '[' + cs.outline + ']', cs.outlineWidth, cs.outlineStyle);
});
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="outline: 2px solid red">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.outlineStyle = 'auto';
	console.log('DYN', getComputedStyle(d).outlineStyle, getComputedStyle(d).outline);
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
	'CHK style auto [auto] [auto] true',
	'CHK style none [none] [none] true',
	'CHK style hidden [] [none] false',
	'CHK style solid [solid] [solid] true',
	'CHK sh auto [rgb(0, 0, 0) auto 3px] 3px auto',
	'CHK sh auto 3px red [rgb(255, 0, 0) auto 3px] 3px auto',
	'CHK sh red auto [rgb(255, 0, 0) auto 3px] 3px auto',
	'CHK sh none [rgb(0, 0, 0) none 3px] 3px none',
	'CHK sh 2px solid blue [rgb(0, 0, 255) solid 2px] 2px solid',
	'CHK sh none 5px red [rgb(255, 0, 0) none 5px] 5px none',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN auto rgb(255, 0, 0) auto 2px']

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
