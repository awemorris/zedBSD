#!/bin/sh
# Checks that Path2D objects a page makes and drops give their memory back:
# each part makes several GiB of paths in all, in a program that may have
# only 3 GiB of addresses, and the paths kept through it stay whole.
# Last line: browser-canvas-path2d-memory-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-path2d-memory-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-canvas-path2d-memory}
name=browser-canvas-path2d-memory-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
# A sanitizer keeps its own records in far more addresses than the program may have here.
if ldd "$browser" 2>/dev/null | grep -qE 'lib(clang_rt\.)?[atm]san'; then
	echo "$name: SKIP (a build with a sanitizer cannot run in 3 GiB of addresses)"
	exit 0
fi
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Path2D memory</title>
<canvas id="c" width="300" height="150"></canvas>
<script>
var context = document.getElementById('c').getContext('2d');
var failed = 0;

// Runs one part, then asks the path that was kept about a point inside it and one outside.
function part(label, make) {
	var kept = null;
	var text = '';
	try {
		kept = make();
		if (!context.isPointInPath(kept, 5, 5) || context.isPointInPath(kept, 250, 5))
			text = 'the kept path changed';
	} catch (error) {
		text = String(error);
	}
	console.log((text === '' ? 'PASS ' : 'FAIL ') + label + (text === '' ? '' : ': ' + text));
	if (text !== '')
		failed = 1;
}

// A square with many more points along its first edge.
var big = new Path2D();
big.moveTo(0, 0);
for (var i = 0; i < 100000; i++)
	big.lineTo(i % 100, 0);
big.lineTo(100, 100);
big.lineTo(0, 100);
big.closePath();

part('copy', function () {
	var kept = new Path2D(big);
	for (var i = 0; i < 5000; i++)
		new Path2D(big);
	return kept;
});

part('add-path', function () {
	var kept = new Path2D();
	kept.addPath(big);
	for (var i = 0; i < 4000; i++)
		(new Path2D()).addPath(big);
	return kept;
});

part('build-on-copy', function () {
	var kept = new Path2D(big);
	kept.rect(0, 0, 10, 10);
	for (var i = 0; i < 3000; i++)
		(new Path2D(big)).lineTo(1, 1);
	return kept;
});

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

# The limit holds for the browser only.
(ulimit -v 3145728 && exec timeout 120 "$browser" --run --settle-ms=200 --width=320 --height=200 "$work/test.html") > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
