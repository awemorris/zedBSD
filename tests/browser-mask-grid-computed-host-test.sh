#!/bin/sh
# Checks computed value serialization of mask, grid, and grid-template shorthands
# per CSS Masking Level 1 section 7.9 and CSS Grid Layout Level 2 sections 7.3 & 7.4.
# Also verifies grid-template with areas/named lines, non-grid control, and post-render mutation.
# Last line: browser-mask-grid-computed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-grid-computed-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-mask-grid-computed.XXXXXX")}
name=browser-mask-grid-computed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=box style="width:200px;height:100px"></div>
<script>
var d = document.getElementById('box');
function check(prop, val, ctx) {
	d.style.cssText = 'width:200px;height:100px;' + (ctx || '');
	d.style.setProperty(prop, val);
	var c = getComputedStyle(d).getPropertyValue(prop).replace(/file:\/\/[^"]*\//g, 'file://DIR/');
	console.log('CHK', prop, val, '[' + c + ']');
}
check('mask', 'linear-gradient(red, blue)');
check('mask', 'none');
check('mask', 'url(a.png) 1px 2px / 3px 4px no-repeat');
check('mask', 'url(a.png) center / contain no-repeat content-box exclude luminance');
check('mask', 'url(a.png), linear-gradient(red, blue) no-repeat');
check('mask', 'url(a.png) padding-box content-box');
check('grid-template', '1fr / 50% 50%', 'display:grid;');
check('grid-template', 'none', 'display:grid;');
check('grid-template', '[a] 10px [b] / auto', 'display:grid;');
check('grid-template', '"a b" 10px "c d" / 1fr 1fr', 'display:grid;');
check('grid', '1fr / 50% 50%', 'display:grid;');
check('grid', 'auto-flow 10px / 20px', 'display:grid;');
check('grid', 'none', 'display:grid;');
check('grid-template', '1fr / 50% 50%', 'display:block;');
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="width:200px;height:100px;display:grid;grid:none;mask:none"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.mask = 'linear-gradient(red, blue) no-repeat';
	d.style.grid = '1fr / 50% 50%';
	console.log('DYN', '[' + getComputedStyle(d).mask + ']', '[' + getComputedStyle(d).grid + ']');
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
	'CHK mask linear-gradient(red, blue) [linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))]',
	'CHK mask none [none]',
	'CHK mask url(a.png) 1px 2px / 3px 4px no-repeat [url("file://DIR/a.png") 1px 2px / 3px 4px no-repeat]',
	'CHK mask url(a.png) center / contain no-repeat content-box exclude luminance [url("file://DIR/a.png") 50% 50% / contain no-repeat content-box exclude luminance]',
	'CHK mask url(a.png), linear-gradient(red, blue) no-repeat [url("file://DIR/a.png"), linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) no-repeat]',
	'CHK mask url(a.png) padding-box content-box [url("file://DIR/a.png") padding-box content-box]',
	'CHK grid-template 1fr / 50% 50% [1fr / 50% 50%]',
	'CHK grid-template none [none]',
	'CHK grid-template [a] 10px [b] / auto [[a] 10px [b] / auto]',
	'CHK grid-template "a b" 10px "c d" / 1fr 1fr ["a b" 10px "c d" / 1fr 1fr]',
	'CHK grid 1fr / 50% 50% [100px / 100px 100px / none / row / auto / auto]',
	'CHK grid auto-flow 10px / 20px [none / 20px / none / row / 10px / auto]',
	'CHK grid none [none / none / none / row / auto / auto]',
	'CHK grid-template 1fr / 50% 50% [1fr / 50% 50%]',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) no-repeat] [100px / 100px 100px / none / row / auto / auto]']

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
