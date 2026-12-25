#!/bin/sh
# Checks canonical specified serialization of animation-timing-function steps(),
# rotate axis shorthands, and font-family quoting/escaping, plus computed font shorthand
# per CSSOM section 6.7.2, CSS Easing 1, CSS Transforms 2, and CSS Fonts 4.
# Also verifies unchanged controls and post-render dynamic mutation.
# Last line: browser-value-canonical-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-value-canonical-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-value-canonical-font}
name=browser-value-canonical-font-host-test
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
	console.log('CHK', prop, val, '[' + d.style.getPropertyValue(prop) + ']', '[' + getComputedStyle(d).getPropertyValue(prop) + ']');
}
['steps(2, end)', 'steps(2, jump-end)', 'steps(2, start)', 'steps(2)', 'cubic-bezier(0.25, 0.1, 0.25, 1)'].forEach(function (v) {
	check('animation-timing-function', v);
});
['12px/normal a', 'normal 12px a', 'normal normal 12px/1 a', 'italic 700 12px/1.5 a'].forEach(function (v) {
	check('font', v);
});
['1 0 0 10deg', '0 1 0 10deg', '0 0 1 10deg', 'z 10deg', 'x 10deg', '1 1 0 10deg'].forEach(function (v) {
	check('rotate', v);
});
['Mono Space', '\\6donospace', '"serif"', 'a, B c , sans-serif', '"Mono Space"', '-a b'].forEach(function (v) {
	check('font-family', v);
});
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="font: 12px a">x</div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.rotate = '1 0 0 45deg';
	d.style.fontFamily = 'Mono Space';
	console.log('DYN', '[' + d.style.rotate + ']', '[' + d.style.fontFamily + ']', '[' + getComputedStyle(d).font + ']');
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
	'CHK animation-timing-function steps(2, end) [steps(2)] [steps(2)]',
	'CHK animation-timing-function steps(2, jump-end) [steps(2)] [steps(2)]',
	'CHK animation-timing-function steps(2, start) [steps(2, start)] [steps(2, start)]',
	'CHK animation-timing-function steps(2) [steps(2)] [steps(2)]',
	'CHK animation-timing-function cubic-bezier(0.25, 0.1, 0.25, 1) [cubic-bezier(0.25, 0.1, 0.25, 1)] [cubic-bezier(0.25, 0.1, 0.25, 1)]',
	'CHK font 12px/normal a [12px a] [12px a]',
	'CHK font normal 12px a [12px a] [12px a]',
	'CHK font normal normal 12px/1 a [12px / 1 a] [12px / 12px a]',
	'CHK font italic 700 12px/1.5 a [italic 700 12px / 1.5 a] [italic 700 12px / 18px a]',
	'CHK rotate 1 0 0 10deg [x 10deg] [x 10deg]',
	'CHK rotate 0 1 0 10deg [y 10deg] [y 10deg]',
	'CHK rotate 0 0 1 10deg [10deg] [10deg]',
	'CHK rotate z 10deg [10deg] [10deg]',
	'CHK rotate x 10deg [x 10deg] [x 10deg]',
	'CHK rotate 1 1 0 10deg [1 1 0 10deg] [1 1 0 10deg]',
	'CHK font-family Mono Space ["Mono Space"] ["Mono Space"]',
	'CHK font-family \\6donospace [monospace] [monospace]',
	'CHK font-family "serif" ["serif"] ["serif"]',
	'CHK font-family a, B c , sans-serif [a, "B c", sans-serif] [a, "B c", sans-serif]',
	'CHK font-family "Mono Space" ["Mono Space"] ["Mono Space"]',
	'CHK font-family -a b ["-a b"] ["-a b"]',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [x 45deg] ["Mono Space"] [12px "Mono Space"]']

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
