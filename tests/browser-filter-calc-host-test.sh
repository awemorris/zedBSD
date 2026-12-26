#!/bin/sh
# Checks calc() arguments in filter and backdrop-filter functions
# (blur, opacity, brightness, hue-rotate, drop-shadow) including negative calc() clamping
# per Filter Effects Module Level 1 section 9.
# Also verifies literal filter controls and post-render dynamic mutation.
# Last line: browser-filter-calc-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-filter-calc-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-filter-calc.XXXXXX")}
name=browser-filter-calc-host-test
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
	console.log('CHK', prop, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']', CSS.supports(prop, val));
}
check('filter', 'blur(calc(1px + 1px))');
check('filter', 'opacity(calc(0.5 + 0.1))');
check('filter', 'brightness(calc(50% + 10%))');
check('filter', 'hue-rotate(calc(10deg + 10deg))');
check('filter', 'drop-shadow(calc(1px + 1px) 2px red)');
check('filter', 'drop-shadow(1px 2px calc(2%))');
check('filter', 'drop-shadow(calc(2%) 2px 3px)');
check('filter', 'drop-shadow(1px calc(2%) 3px)');
check('filter', 'drop-shadow(1px 2px calc(1px + 2%))');
check('filter', 'drop-shadow(1px 2px calc(-5px))');
check('filter', 'drop-shadow(1px 2px calc(2px - 5px) red)');
check('filter', 'drop-shadow(1px 2px calc(3px + 2px) red)');
check('filter', 'drop-shadow(calc(-5px) calc(-3px) 2px red)');
check('filter', 'drop-shadow(1px 2px -5px)');
check('filter', 'blur(calc(-5px))');
check('filter', 'opacity(calc(-0.5))');
check('filter', 'blur(3px)');
check('backdrop-filter', 'blur(calc(2px + 3px))');
check('backdrop-filter', 'drop-shadow(1px 2px calc(-5px))');
check('backdrop-filter', 'drop-shadow(1px 2px calc(2%))');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="filter: blur(1px)">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.filter = 'hue-rotate(calc(15deg + 30deg))';
	console.log('DYN', '[' + d.style.filter + ']', '[' + getComputedStyle(d).filter + ']');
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
	'CHK filter [blur(calc(2px))] [blur(2px)] true',
	'CHK filter [opacity(calc(0.6))] [opacity(0.6)] true',
	'CHK filter [brightness(calc(60%))] [brightness(0.6)] true',
	'CHK filter [hue-rotate(calc(20deg))] [hue-rotate(20deg)] true',
	'CHK filter [drop-shadow(red calc(2px) 2px)] [drop-shadow(rgb(255, 0, 0) 2px 2px 0px)] true',
	'CHK filter [] [none] false',
	'CHK filter [] [none] false',
	'CHK filter [] [none] false',
	'CHK filter [] [none] false',
	'CHK filter [drop-shadow(1px 2px calc(-5px))] [drop-shadow(rgb(0, 0, 0) 1px 2px 0px)] true',
	'CHK filter [drop-shadow(red 1px 2px calc(-3px))] [drop-shadow(rgb(255, 0, 0) 1px 2px 0px)] true',
	'CHK filter [drop-shadow(red 1px 2px calc(5px))] [drop-shadow(rgb(255, 0, 0) 1px 2px 5px)] true',
	'CHK filter [drop-shadow(red calc(-5px) calc(-3px) 2px)] [drop-shadow(rgb(255, 0, 0) -5px -3px 2px)] true',
	'CHK filter [] [none] false',
	'CHK filter [blur(calc(-5px))] [blur(0px)] true',
	'CHK filter [opacity(calc(-0.5))] [opacity(0)] true',
	'CHK filter [blur(3px)] [blur(3px)] true',
	'CHK backdrop-filter [blur(calc(5px))] [blur(5px)] true',
	'CHK backdrop-filter [drop-shadow(1px 2px calc(-5px))] [drop-shadow(rgb(0, 0, 0) 1px 2px 0px)] true',
	'CHK backdrop-filter [] [none] false',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [hue-rotate(calc(45deg))] [hue-rotate(45deg)]']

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
