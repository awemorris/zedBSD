#!/bin/sh
# Checks that the lengths of box-shadow, text-shadow and drop-shadow() take no percentage, not even in a calculation;
# that min(), max() and clamp() with a percentage are kept in the computed offset-position, offset-anchor,
# offset-distance and start of a ray, and measured by the layout; and that perspective-origin is written as a
# position, the horizontal part first (CSS Backgrounds 3, Motion Path 1, CSS Values 4 section 9).
# Last line: browser-css-shadow-position-values-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-shadow-position-values-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-shadow-position-values-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; }
#room { position: relative; width: 400px; height: 300px; }
#b { position: absolute; left: 0; top: 0; width: 200px; height: 100px; font-size: 10px; }
</style>
<div id=room><div id=b></div></div>
<script>
var b = document.getElementById('b'), c = getComputedStyle(b), failed = 0;
function check(label, got, want) {
	if (got !== want) {
		console.log('FAIL ' + label + ': ' + got + ', not ' + want);
		failed = 1;
	}
}
function written(property, value, want, computed) {
	b.style.cssText = '';
	b.style.setProperty(property, value);
	check(property + ' ' + value, b.style.getPropertyValue(property), want);
	if (computed !== undefined)
		check('computed ' + property + ' ' + value, c.getPropertyValue(property), computed);
}
function place(css, want) {
	b.style.cssText = 'offset-rotate: 0deg; ' + css;
	var r = b.getBoundingClientRect();
	check(css, Math.round(r.x) + ' ' + Math.round(r.y), want);
}

/* The lengths of a shadow. */
['10% 5px', '5px 5px 10%', 'calc(1px + 10%) 5px', '5px 5px calc(1%)', 'min(10%, 5px) 5px', 'calc(0 * 1%) 5px'].forEach(function (value) {
	written('box-shadow', value, '');
	written('text-shadow', value, '');
	written('filter', 'drop-shadow(' + value + ')', '');
});
written('box-shadow', '5px 5px 5px calc(1px + 10%)', '');
written('box-shadow', '5px 5px, calc(1%) 5px', '');
written('box-shadow', 'calc(1px + 1em) 5px', 'calc(1em + 1px) 5px', 'rgb(0, 0, 0) 11px 5px 0px 0px');
written('text-shadow', '5px 5px calc(-1px)', '5px 5px calc(-1px)', 'rgb(0, 0, 0) 5px 5px 0px');

/* The calculations the layout measures. */
['offset-position', 'offset-anchor'].forEach(function (property) {
	written(property, 'max(10%, 60px) min(50%, 1em)', 'max(10%, 60px) min(50%, 1em)', 'max(10%, 60px) min(50%, 10px)');
	written(property, 'right min(10%, 60px) top 5px', 'right min(10%, 60px) top 5px', 'calc(100% - min(10%, 60px)) 5px');
	written(property, 'calc(1px + 10%) 5px', 'calc(10% + 1px) 5px', 'calc(10% + 1px) 5px');
});
written('offset-distance', 'clamp(20px, 10%, 60px)', 'clamp(20px, 10%, 60px)', 'clamp(20px, 10%, 60px)');
written('offset-path', 'ray(45deg at min(10%, 60px) 5px)', 'ray(45deg at min(10%, 60px) 5px)', 'ray(45deg at min(10%, 60px) 5px)');
place('offset-path: ray(90deg); offset-distance: 0px; offset-position: max(50%, 60px) max(50%, 60px)', '100 100');
place('offset-path: ray(90deg at max(50%, 60px) max(50%, 60px)); offset-distance: 0px', '100 100');
place('offset-path: path("M0 0H200"); offset-anchor: max(50%, 60px) max(50%, 60px)', '-100 -60');
place('offset-path: path("M0 0H200"); offset-distance: max(50%, 60px)', '0 -50');
place('offset-path: path("M0 0H200"); offset-distance: max(50%, 0px)', '0 -50');
place('offset-path: ray(90deg closest-side); offset-distance: max(50%, 60px)', '175 100');
place('offset-path: border-box; offset-distance: max(50%, 60px)', '300 250');

/* The parts of a perspective-origin. */
['perspective-origin', '-webkit-perspective-origin'].forEach(function (property) {
	written(property, 'top left', 'left top', '0px 0px');
	written(property, 'top', 'center top', '100px 0px');
	written(property, 'center left', 'left center', '0px 50px');
	written(property, '10%', '10% center', '20px 50px');
	written(property, '0 0', '0px 0px', '0px 0px');
	written(property, 'bottom 20px right 10px', 'right 10px bottom 20px', '190px 80px');
	written(property, 'var(--x, top left)', 'var(--x, top left)', '0px 0px');
	written(property, 'inherit', 'inherit', '100px 50px');
	written(property, 'top 10px left', '');
});
console.log('VALUES ' + (failed ? 'bad' : 'ok'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -E '^(FAIL|VALUES)' "$work/out"
if grep -q '^VALUES ok$' "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
