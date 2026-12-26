#!/bin/sh
# Checks that SVG images (<img>) respect !important inside inline style
# attributes without a <style> element, resolve em lengths against the winning
# font-size declaration, and handle display returning from and staying none
# (CSS Cascading and Inheritance Level 4 section 6.1).
# Last line: browser-svg-img-style-important-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-img-style-important-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-img-style-important-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-img-style-important.XXXXXX")} || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>svg img style important</title>
<body>
<canvas id="c" width="40" height="40"></canvas>
<script>
var cases = [
	['imp_before_normal', '255,0,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" style="fill:red !important; fill:blue"/></svg>'],
	['imp_then_imp', '0,255,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" style="fill:red !important; fill:lime !important"/></svg>'],
	['display_stay_none', '0,0,255,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="blue"/><rect width="40" height="40" fill="red" style="display:none !important; display:inline"/></svg>'],
	['display_return_from_none_imp', '0,255,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="blue"/><rect width="40" height="40" fill="lime" style="display:none; display:inline !important"/></svg>'],
	['display_return_from_none_attr', '0,255,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="blue"/><rect width="40" height="40" fill="lime" display="none" style="display:inline"/></svg>'],
	['display_return_from_none_normal', '0,255,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="blue"/><rect width="40" height="40" fill="lime" style="display:none; display:inline"/></svg>'],
	['em_normal_fs_imp_after', '255,0,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="white"/><line x1="0" y1="0" x2="40" y2="0" stroke="red" style="stroke-width:1em; font-size:40px !important; font-size:4px"/></svg>'],
	['em_normal_fs_imp_before', '255,0,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="white"/><line x1="0" y1="0" x2="40" y2="0" stroke="red" style="font-size:40px !important; stroke-width:1em; font-size:4px"/></svg>'],
	['em_imp_fs_normal_before', '255,255,255,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="white"/><line x1="0" y1="0" x2="40" y2="0" stroke="red" style="font-size:40px; stroke-width:1em !important; font-size:4px !important"/></svg>'],
	['em_imp_fs_imp_after', '255,0,0,255',
		'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="40" height="40" fill="white"/><line x1="0" y1="0" x2="40" y2="0" stroke="red" style="font-size:4px; stroke-width:1em !important; font-size:40px !important"/></svg>']
];

var ctx = document.getElementById('c').getContext('2d');
var idx = 0;
var failed = 0;

function next() {
	if (idx >= cases.length) {
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
		return;
	}
	var item = cases[idx++];
	var img = new Image();
	img.onload = function () {
		ctx.clearRect(0, 0, 40, 40);
		ctx.drawImage(img, 0, 0);
		var d = ctx.getImageData(20, 15, 1, 1).data;
		var got = d[0] + ',' + d[1] + ',' + d[2] + ',' + d[3];
		if (got === item[1]) {
			console.log('PASS ' + item[0]);
		} else {
			console.log('FAIL ' + item[0] + ': got ' + got + ' expected ' + item[1]);
			failed = 1;
		}
		next();
	};
	img.onerror = function () {
		console.log('FAIL ' + item[0] + ': image load error');
		failed = 1;
		next();
	};
	img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(item[2]);
}
next();
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
