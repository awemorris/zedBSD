#!/bin/sh
# Checks how a gradient's color interpolation method and its stops are serialized (CSS Images 4 section 3, CSS Color 4
# section 12): the geometry before the method, the method left out when it is the default the stops give it (sRGB for
# legacy colors, Oklab when one is not), "ellipse" left out beside two sizes, values with var() kept as written, the
# computed stops in their own spaces, the Oklab mix drawn, and one computed gradient shared by elements alike.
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
<style>#a { background-image: linear-gradient(in lab, color(srgb 1 0 0), blue) }</style>
<body>
<div id="d"></div><div id="a"></div><div id="b" style="background-image: linear-gradient(in lab, color(srgb 1 0 0), blue)"></div>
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

/* The computed value keeps each stop in its space and leaves the default method out. */
function computed(value, want) {
	d.style.cssText = 'font-size: 16px';
	d.style.backgroundImage = value;
	var got = getComputedStyle(d).backgroundImage;
	check('computed ' + value, got, want);
	d.style.backgroundImage = got;
	check('computed again ' + value, getComputedStyle(d).backgroundImage, want);
}
computed('linear-gradient(in srgb, color(srgb 1 0 0), blue)',
	'linear-gradient(in srgb, color(srgb 1 0 0), rgb(0, 0, 255))');
computed('linear-gradient(in oklab, color(srgb 1 0 0), blue)', 'linear-gradient(color(srgb 1 0 0), rgb(0, 0, 255))');
computed('linear-gradient(30deg in lab, color(srgb 1 0 0), blue)',
	'linear-gradient(30deg in lab, color(srgb 1 0 0), rgb(0, 0, 255))');
computed('linear-gradient(lab(50 20 30), oklch(0.5 0.1 200))', 'linear-gradient(lab(50 20 30), oklch(0.5 0.1 200))');
computed('linear-gradient(in xyz, red, blue)', 'linear-gradient(in xyz-d65, rgb(255, 0, 0), rgb(0, 0, 255))');
computed('linear-gradient(in hsl shorter hue, red, blue)', 'linear-gradient(in hsl, rgb(255, 0, 0), rgb(0, 0, 255))');
computed('linear-gradient(in srgb, red, blue)', 'linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))');
computed('radial-gradient(ellipse 50% 40em, red, blue)', 'radial-gradient(50% 640px, rgb(255, 0, 0), rgb(0, 0, 255))');
computed('linear-gradient(in lab 30deg, color(srgb 1 0 0), blue), linear-gradient(in lab, red, blue)',
	'linear-gradient(30deg in lab, color(srgb 1 0 0), rgb(0, 0, 255)), linear-gradient(in lab, rgb(255, 0, 0), rgb(0, 0, 255))');

/* A var() is resolved, and the method is the default or not by the color it brings. */
d.style.cssText = '--c: red; background-image: linear-gradient(in srgb, var(--c), blue)';
check('var() legacy', getComputedStyle(d).backgroundImage, 'linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))');
d.style.cssText = '--c: color(srgb 1 0 0); background-image: linear-gradient(in oklab, var(--c), blue)';
check('var() spaced', getComputedStyle(d).backgroundImage, 'linear-gradient(color(srgb 1 0 0), rgb(0, 0, 255))');

/* The elements a sheet and a style attribute give the same gradient. */
var a = getComputedStyle(document.getElementById('a')).backgroundImage;
check('sheet gradient', a, 'linear-gradient(in lab, color(srgb 1 0 0), rgb(0, 0, 255))');
check('second element', getComputedStyle(document.getElementById('b')).backgroundImage, a);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
status=0
grep -q '^DONE PASS$' "$work/test.out" || status=1

# A gradient of color() stops is drawn mixed in Oklab, and one of legacy colors in sRGB.  The middle of a gradient 200
# pixels wide is at the center of the pixel at x = 100, 0.5025 of the way.
cat > "$work/draw.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}div{width:200px;height:20px}</style>
<div style="background:linear-gradient(to right, color(srgb 1 0 0), color(srgb 0 0 1))"></div>
<div style="background:linear-gradient(to right, red, blue)"></div>
HTML
timeout 60 "$browser" --render --settle-ms=300 --width=200 --height=40 --output="$work/draw.ppm" "$work/draw.html" > "$work/draw.log" 2>&1
/usr/bin/python3 -I - "$work/draw.ppm" <<'PY' || status=1
import sys

# The conversions of CSS Color 4 section 18: sRGB to linear light, to the cone responses, to Oklab, and back.
def linear(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
def gamma(c):
    return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055
def cube_root(v):
    return v ** (1 / 3) if v >= 0 else -((-v) ** (1 / 3))
def oklab(rgb):
    r, g, b = (linear(c) for c in rgb)
    l = cube_root(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b)
    m = cube_root(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b)
    s = cube_root(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b)
    return (0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
            1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
            0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s)
def srgb(lab):
    L, a, b = lab
    l = (L + 0.3963377774 * a + 0.2158037573 * b) ** 3
    m = (L - 0.1055613458 * a - 0.0638541728 * b) ** 3
    s = (L - 0.0894841775 * a - 1.2914855480 * b) ** 3
    return (gamma(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s),
            gamma(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
            gamma(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s))

data = open(sys.argv[1], 'rb').read()
_, size, _, pixels = data.split(b'\n', 3)
width = int(size.split()[0])
share = 100.5 / 200
red, blue = oklab((1, 0, 0)), oklab((0, 0, 1))
wanted = {
    'color() stops in Oklab': (5, [255 * c for c in srgb([x + (y - x) * share for x, y in zip(red, blue)])]),
    'legacy stops in sRGB': (25, [255 * (1 - share), 0, 255 * share]),
}
bad = 0
for name, (y, want) in wanted.items():
    at = (y * width + 100) * 3
    got = tuple(pixels[at:at + 3])
    off = max(abs(a - b) for a, b in zip(got, want))
    # Within 2.5 of the definition (the ramp has 256 steps between two stops).
    if off > 2.5:
        bad = 1
        print('FAIL %s: got %s, want %s' % (name, got, [round(v, 1) for v in want]))
    else:
        print('PASS %s: %s' % (name, got))
sys.exit(bad)
PY

# Two elements share one computed gradient (tests/browser-gradient-method-host-test.c, linked with the engine).
build=$(cd "$(dirname -- "$browser")/.." && pwd)
cc=${CC:-cc}
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objs=$(find "$build/obj/userland/desktop/libbrowser" \
	"$build/obj/userland/desktop/libmedia" \
	"$build/obj/userland/desktop/libwebp" \
	"$build/obj/userland/desktop/libwoff" \
	"$build/obj/userland/desktop/libbrotli" \
	"$build/obj/userland/desktop/mediafile" \
	"$build/obj/userland/desktop/picture" \
	"$build/obj/userland/desktop/website" \
	"$build/obj/userland/desktop/libglesv2/glsl/module.o" \
	"$build/obj/userland/desktop/libglesv2/glsl/arena.o" \
	"$build/obj/userland/base" \
	"$build/obj/userland/desktop/pdfhelper/protocol.o" \
	-name '*.o' ! -path '*/webgl/*' ! -path '*/bind/webgl*.o' ! -path '*/bind/webgpu*.o' 2>/dev/null | sort -u)
if "$cc" -std=gnu17 -O1 -g $heap_flags -D_GNU_SOURCE \
	-I"$root" -I"$root/apps/keiland/include" -I"$build/include" \
	-I"$root/userland/desktop/libbrowser" -I"$root/userland/desktop/browser" \
	-I"$root/userland/desktop/libmedia" \
	"$root/tests/browser-gradient-method-host-test.c" \
	"$root/userland/tests/browser-threads/threads-posix.c" \
	"$root/userland/desktop/libbrowser/bind/webgl-none.c" \
	"$root/userland/desktop/libbrowser/bind/webgpu-none.c" \
	$objs \
	-L"$build/lib" -Wl,-rpath,"$build/lib" \
	-l:libkeiland-compat.a -l:libkeiland.so -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -lm -ldl -lpthread \
	-o "$work/shared"; then
	timeout 60 "$work/shared" || status=1
else
	echo "$name: the shared gradient test DID NOT BUILD"
	status=1
fi
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
