#!/bin/sh
# Checks calc() support in perspective-origin, shape-margin, and border-image-width,
# rejection of type-mismatched calc(), and computed gap shorthand serialization
# per CSS Values 4 section 10, CSS Transforms 2, CSS Shapes 1, CSS Backgrounds 3, and CSS Align 3.
# Also verifies unchanged controls and post-render dynamic mutation.
# Last line: browser-calc-props-gap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-calc-props-gap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-calc-props-gap.XXXXXX")}
name=browser-calc-props-gap-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box style="width:200px;height:100px"></div>
<script>
var d = document.getElementById('box');
function check(prop, val, ctx) {
	d.style.cssText = 'width:200px;height:100px;--x:20px;' + (ctx || '');
	d.style.setProperty(prop, val);
	var spec = d.style.getPropertyValue(prop);
	var comp = getComputedStyle(d).getPropertyValue(prop);
	var sup = CSS.supports(prop, val);
	var rt = 'SKIP';
	if (spec) {
		d.style.cssText = 'width:200px;height:100px;--x:20px;' + (ctx || '');
		d.style.setProperty(prop, spec);
		rt = (d.style.getPropertyValue(prop) === spec && getComputedStyle(d).getPropertyValue(prop) === comp) ? 'OK' : 'MISMATCH';
	}
	console.log('CHK', prop, val, '[' + spec + ']', '[' + comp + ']', sup, rt);
}
check('perspective-origin', 'calc(10px + 10%) 5px');
check('perspective-origin', 'calc(1px + 1px)');
check('perspective-origin', 'calc(10deg)');
check('perspective-origin', 'inherit');
check('perspective-origin', 'initial');
check('perspective-origin', 'unset');
check('perspective-origin', 'var(--x)');
check('perspective-origin', 'env(safe-area-inset-top)');
check('perspective-origin', 'left');
check('-webkit-perspective-origin', '10px 20px');
check('shape-margin', 'calc(1px + 1px)');
check('shape-margin', 'calc(-3px)');
check('shape-margin', 'calc(3px + 2px)');
check('shape-margin', 'calc(1px + 10%)');
check('shape-margin', 'calc(1 + 1)');
check('shape-margin', 'calc(10deg)');
check('border-image-width', 'calc(1 + 1)');
check('border-image-width', 'calc(1px + 1px)');
check('border-image-width', 'calc(-2px)');
check('border-image-width', 'calc(-2%)');
check('border-image-width', 'calc(2px + 3px)');
check('border-image-width', 'calc(10% + 1px) auto');
check('border-image-width', 'calc(10deg)');
check('gap', '1px 2px', 'display:grid;');
check('gap', 'calc(1px + 1px)', 'display:grid;');
check('gap', 'normal', 'display:grid;');
check('gap', '1px', 'display:grid;');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:200px;height:100px;display:grid;gap:4px"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.gap = '2px 6px';
	d.style.shapeMargin = 'calc(3px + 4px)';
	console.log('DYN', getComputedStyle(d).gap, '|', getComputedStyle(d).shapeMargin);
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
	'CHK perspective-origin calc(10px + 10%) 5px [calc(10% + 10px) 5px] [30px 5px] true OK',
	'CHK perspective-origin calc(1px + 1px) [calc(2px) center] [2px 50px] true OK',
	'CHK perspective-origin calc(10deg) [] [100px 50px] false SKIP',
	'CHK perspective-origin inherit [inherit] [100px 50px] true OK',
	'CHK perspective-origin initial [initial] [100px 50px] true OK',
	'CHK perspective-origin unset [unset] [100px 50px] true OK',
	'CHK perspective-origin var(--x) [var(--x)] [20px 50px] true OK',
	'CHK perspective-origin env(safe-area-inset-top) [env(safe-area-inset-top)] [0px 50px] true OK',
	'CHK perspective-origin left [left center] [0px 50px] true OK',
	'CHK -webkit-perspective-origin 10px 20px [10px 20px] [10px 20px] true OK',
	'CHK shape-margin calc(1px + 1px) [calc(2px)] [2px] true OK',
	'CHK shape-margin calc(-3px) [calc(-3px)] [0px] true OK',
	'CHK shape-margin calc(3px + 2px) [calc(5px)] [5px] true OK',
	'CHK shape-margin calc(1px + 10%) [calc(10% + 1px)] [calc(10% + 1px)] true OK',
	'CHK shape-margin calc(1 + 1) [] [0px] false SKIP',
	'CHK shape-margin calc(10deg) [] [0px] false SKIP',
	'CHK border-image-width calc(1 + 1) [calc(2)] [2] true OK',
	'CHK border-image-width calc(1px + 1px) [calc(2px)] [2px] true OK',
	'CHK border-image-width calc(-2px) [calc(-2px)] [0px] true OK',
	'CHK border-image-width calc(-2%) [calc(-2%)] [0%] true OK',
	'CHK border-image-width calc(2px + 3px) [calc(5px)] [5px] true OK',
	'CHK border-image-width calc(10% + 1px) auto [calc(10% + 1px) auto] [calc(10% + 1px) auto] true OK',
	'CHK border-image-width calc(10deg) [] [1] false SKIP',
	'CHK gap 1px 2px [1px 2px] [1px 2px] true OK',
	'CHK gap calc(1px + 1px) [calc(2px)] [2px] true OK',
	'CHK gap normal [normal] [normal] true OK',
	'CHK gap 1px [1px] [1px] true OK',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN 2px 6px | 7px']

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
