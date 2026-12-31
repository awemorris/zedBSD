#!/bin/sh
# Checks how a gradient's color interpolation method and its stops are serialized (CSS Images 4 section 3, CSS Color 4
# section 12): the geometry before the method, the method left out when it is the default the stops give it (sRGB for
# legacy colors, Oklab when one is not), "ellipse" left out beside two sizes, and values with var() kept as written.
# Last line: browser-gradient-method-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gradient-method-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-gradient-method.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-gradient-method-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>gradient color interpolation method</title>
<style>#a, #b { background-image: linear-gradient(in lab, color(srgb 1 0 0), blue) }</style>
<body>
<div id="d"></div><div id="a"></div><div id="b"></div>
<script>
var d = document.getElementById('d');
var failed = 0;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* A value is written back as the given one, and that one reads back the same. */
function specified(value, want) {
	d.style.cssText = '';
	d.style.backgroundImage = value;
	var got = d.style.backgroundImage;
	check('specified ' + value, got, want);
	d.style.backgroundImage = got;
	check('specified again ' + value, d.style.backgroundImage, want);
}

/* The default space is left out, the geometry comes first, and "ellipse" goes beside two sizes. */
specified('linear-gradient(in srgb, red, blue)', 'linear-gradient(red, blue)');
specified('linear-gradient(in lab 30deg, red, blue)', 'linear-gradient(30deg in lab, red, blue)');
specified('linear-gradient(30deg in oklab, red, blue)', 'linear-gradient(30deg in oklab, red, blue)');
specified('linear-gradient(to right bottom in hsl shorter hue, red, 50%, blue)',
	'linear-gradient(to right bottom in hsl, red, 50%, blue)');
specified('linear-gradient(in oklch longer hue, red, blue)', 'linear-gradient(in oklch longer hue, red, blue)');
specified('radial-gradient(ellipse 50% 40em, red, blue)', 'radial-gradient(50% 40em, red, blue)');
specified('radial-gradient(ellipse, red, blue)', 'radial-gradient(ellipse, red, blue)');
specified('radial-gradient(ellipse farthest-side, red, blue)', 'radial-gradient(ellipse farthest-side, red, blue)');
specified('radial-gradient(circle 10px, red, blue)', 'radial-gradient(circle 10px, red, blue)');
specified('radial-gradient(in xyz at right center, red, blue)', 'radial-gradient(at right center in xyz-d65, red, blue)');
specified('conic-gradient(in xyz-d50 from 30deg, red, blue)', 'conic-gradient(from 30deg in xyz-d50, red, blue)');
specified('repeating-conic-gradient(in srgb at left 10px top 50em, red, blue)',
	'repeating-conic-gradient(at left 10px top 50em, red, blue)');

/* A stop in a space of its own makes Oklab the default. */
specified('linear-gradient(in oklab, color(srgb 1 0 0), blue)', 'linear-gradient(color(srgb 1 0 0), blue)');
specified('linear-gradient(in srgb, color(srgb 1 0 0), blue)', 'linear-gradient(in srgb, color(srgb 1 0 0), blue)');
specified('linear-gradient(30deg in oklab, lab(50 20 30), blue)', 'linear-gradient(30deg, lab(50 20 30), blue)');
specified('linear-gradient(in srgb, hwb(0 0% 0%), rgb(0, 0, 255))', 'linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))');
specified('linear-gradient(in srgb, color-mix(in srgb, red, blue), blue)',
	'linear-gradient(in srgb, color-mix(in srgb, red, blue), blue)');
specified('linear-gradient(in oklab, rgb(from red r g b), blue)', 'linear-gradient(rgb(from red r g b), blue)');

/* A value with var() is kept as written. */
specified('linear-gradient(in srgb, var(--c), blue)', 'linear-gradient(in srgb, var(--c), blue)');

/* The other places a gradient is declared. */
specified('linear-gradient(in lab 30deg, red, blue), radial-gradient(ellipse 10px 20px, red, blue)',
	'linear-gradient(30deg in lab, red, blue), radial-gradient(10px 20px, red, blue)');
specified('-webkit-cross-fade(linear-gradient(in srgb, red, blue), linear-gradient(in srgb, red, blue), 50%)',
	'-webkit-cross-fade(linear-gradient(red, blue), linear-gradient(red, blue), 50%)');
d.style.cssText = 'background-image: linear-gradient(in srgb, red, blue); mask-image: linear-gradient(in lab 10deg, red, blue)';
check('cssText background-image', d.style.backgroundImage, 'linear-gradient(red, blue)');
check('cssText mask-image', d.style.maskImage, 'linear-gradient(10deg in lab, red, blue)');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
status=0
grep -q '^DONE PASS$' "$work/test.out" || status=1
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
