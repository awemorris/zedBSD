#!/bin/sh
# Checks CSS image-set() and -webkit-image-set(): parsing, type(), calc()
# resolutions, candidate selection by device scale, computed value
# serialization, relative URL resolution, mask-image, border-image, and
# content density sizing.  On the Linux host, no other site.
# Last line: browser-image-set-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-image-set-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-image-set}
name=browser-image-set-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

mkdir -p "$work/sub"

cat > "$work/sub/red20.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><rect width="20" height="20" fill="#ff0000"/></svg>
SVG
cat > "$work/sub/green20.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><rect width="20" height="20" fill="#00ff00"/></svg>
SVG
cat > "$work/sub/blue20.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20"><rect width="20" height="20" fill="#0000ff"/></svg>
SVG
cat > "$work/sub/halfmask.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect width="20" height="40" fill="#000000"/></svg>
SVG

cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
#r { background-image: image-set("sub/red20.svg" 1x, url("sub/blue20.svg") 2x); }
#cc { color: #00ff00; background-image: image-set(linear-gradient(currentcolor, #0000ff) 1x); }
</style>
<div id="r"></div>
<div id="cc"></div>
<div id="t"></div>
<script>
var t = document.getElementById("t"), s = t.style;
function clean(v) {
	return String(v)
		.replace(/url\("file:\/\/[^"]*\/(sub\/[^"]+)"\)/g, 'url("$1")')
		.replace(/url\("file:\/\/[^"]*\/([^"/]+)"\)/g, 'url("$1")');
}
function check(label, prop, val) {
	s.cssText = "";
	s[prop] = val;
	console.log(label + " | " + clean(s.getPropertyValue(prop)) + " | " + clean(getComputedStyle(t).getPropertyValue(prop)));
}

console.log("SHEET | " + clean(getComputedStyle(document.getElementById("r")).backgroundImage));
console.log("CCGRAD | " + getComputedStyle(document.getElementById("cc")).backgroundImage);

check("basic", "background-image", 'image-set("a.png" 1x, url(b.png) 2x)');
check("webkit", "background-image", '-webkit-image-set(url("a.png") 1x, "b.png" 2dppx)');
check("order", "background-image", 'image-set(url("a.png") type("image/png") 2x, url("b.png") type("image/webp"))');
check("unsup", "background-image", 'image-set(url("a.png") 1x type("image/bogus"), url("b.png") 2x type("image/png"))');
check("units", "background-image", 'image-set(url("a.png") 96dpi, url("b.png") 100dpi, url("c.png") calc(1x + 96dpi), url("d.png") calc(-2x))');
check("grad", "background-image", 'image-set(linear-gradient(#ff0000, #0000ff) 1x, repeating-radial-gradient(green, yellow) 2x type("image/png"))');
check("multi", "background-image", 'url("a.png"), -webkit-image-set(url("b.png") 2x)');

check("mask1", "mask-image", 'image-set(url("a.png") 1x, linear-gradient(#ff0000, #0000ff) 2x)');
check("mask2", "mask-image", 'url("a.png"), -webkit-image-set(url("b.png") 2x)');
check("masksh", "mask", '-webkit-image-set(url("a.png") 1x) no-repeat');
console.log("MASKSH_IMG | " + clean(getComputedStyle(t).maskImage));

check("bisrc", "border-image-source", 'image-set(url("a.png") 2x, linear-gradient(#ff0000, #0000ff) 1x)');
s.cssText = "";
s.borderImage = '-webkit-image-set(url("a.png") 1x) 10 fill';
console.log("BISH | " + clean(getComputedStyle(t).borderImageSource));

check("content1", "content", 'image-set(url("a.png") 2x)');
check("content2", "content", '-webkit-image-set(url("a.png") 1x, url("b.png") 2x type("image/png")) / "alt"');

var bad = [
	'image-set()',
	'image-set(none 1x)',
	'image-set(url("a.png") -1x)',
	'image-set(url("a.png") -96dpi)',
	'image-set(1x url("a.png"))',
	'image-set(type("image/png") url("a.png"))',
	'image-set(url("a.png") 1x 2x)',
	'image-set(url("a.png") type("image/png") type("image/webp"))',
	'image-set(url("a.png") 10px)',
	'image-set(url("a.png") 0)',
	'image-set(image-set(url("a.png") 1x) 1x)'
];
console.log("BAD_BG | " + bad.map(function (v) { return CSS.supports("background-image", v); }).join(" "));
console.log("BAD_CT | " + ['image-set()', 'image-set(url("a.png") -1x)'].map(function (v) { return CSS.supports("content", v); }).join(" "));
s.cssText = 'background-image: url("keep.png"); background-image: image-set(url("drop.png") -1x);';
console.log("KEEP_NEG | " + clean(getComputedStyle(t).backgroundImage));
</script>
HTML

cat > "$work/render.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #ffffff; }
.box { position: absolute; top: 0; width: 40px; height: 40px; }
#dpr { left: 0; background-image: image-set(url("sub/red20.svg") 1x, url("sub/blue20.svg") 2x); }
#tie { left: 50px; background-image: image-set(url("sub/green20.svg") 2x, url("sub/red20.svg") 2x, url("sub/blue20.svg") 0.5x); }
#type { left: 100px; background-image: image-set(url("sub/red20.svg") 1x type("image/invalid"), url("sub/green20.svg") 2x type("image/svg+xml")); }
#zero { left: 150px; background-color: #ffffff; background-image: image-set(url("sub/red20.svg") 0x); }
#negcalc { left: 200px; background-color: #ffffff; background-image: image-set(url("sub/red20.svg") calc(-1x)); }
#grad { left: 250px; background-image: -webkit-image-set(linear-gradient(#00ff00, #00ff00) 1x); }
#mask { left: 300px; background-color: #0000ff; mask-image: image-set(url("sub/halfmask.svg") 1x); }
#bi { left: 350px; width: 20px; height: 20px; border: 10px solid transparent; border-image: image-set(url("sub/green20.svg") 1x) 5 fill; }
#ct_el { position: absolute; left: 0; top: 50px; content: image-set(url("sub/green20.svg") 0.5x); }
#ct_ps { position: absolute; left: 60px; top: 50px; }
#ct_ps::before { content: image-set(url("sub/red20.svg") 0.5x); }
#ct_dpr { position: absolute; left: 120px; top: 50px; content: image-set(url("sub/red20.svg") 1x, url("sub/blue20.svg") 2x); }
</style>
<div class="box" id="dpr"></div>
<div class="box" id="tie"></div>
<div class="box" id="type"></div>
<div class="box" id="zero"></div>
<div class="box" id="negcalc"></div>
<div class="box" id="grad"></div>
<div class="box" id="mask"></div>
<div class="box" id="bi"></div>
<div id="ct_el"></div>
<div id="ct_ps"></div>
<div id="ct_dpr"></div>
HTML

cat > "$work/expected.values" <<'WANT'
SHEET | image-set(url("sub/red20.svg") 1dppx, url("sub/blue20.svg") 2dppx)
CCGRAD | image-set(linear-gradient(rgb(0, 255, 0), rgb(0, 0, 255)) 1dppx)
basic | image-set(url("a.png") 1x, url("b.png") 2x) | image-set(url("a.png") 1dppx, url("b.png") 2dppx)
webkit | -webkit-image-set(url("a.png") 1x, url("b.png") 2dppx) | image-set(url("a.png") 1dppx, url("b.png") 2dppx)
order | image-set(url("a.png") type("image/png") 2x, url("b.png") type("image/webp")) | image-set(url("a.png") 2dppx type("image/png"), url("b.png") 1dppx type("image/webp"))
unsup | image-set(url("a.png") 1x type("image/bogus"), url("b.png") 2x type("image/png")) | image-set(url("a.png") 1dppx type("image/bogus"), url("b.png") 2dppx type("image/png"))
units | image-set(url("a.png") 96dpi, url("b.png") 100dpi, url("c.png") calc(2dppx), url("d.png") calc(-2dppx)) | image-set(url("a.png") 1dppx, url("b.png") 1.04167dppx, url("c.png") 2dppx, url("d.png") 0dppx)
grad | image-set(linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 1x, repeating-radial-gradient(green, yellow) 2x type("image/png")) | image-set(linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 1dppx, repeating-radial-gradient(rgb(0, 128, 0), rgb(255, 255, 0)) 2dppx type("image/png"))
multi | url("a.png"), -webkit-image-set(url("b.png") 2x) | url("a.png"), image-set(url("b.png") 2dppx)
mask1 | image-set(url("a.png") 1x, linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 2x) | image-set(url("a.png") 1dppx, linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 2dppx)
mask2 | url("a.png"), -webkit-image-set(url("b.png") 2x) | url("a.png"), image-set(url("b.png") 2dppx)
masksh | -webkit-image-set(url("a.png") 1x) no-repeat | image-set(url("a.png") 1dppx) no-repeat
MASKSH_IMG | image-set(url("a.png") 1dppx)
bisrc | image-set(url("a.png") 2x, linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 1x) | image-set(url("a.png") 2dppx, linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)) 1dppx)
BISH | image-set(url("a.png") 1dppx)
content1 | image-set(url("a.png") 2x) | image-set(url("a.png") 2dppx)
content2 | -webkit-image-set(url("a.png") 1x, url("b.png") 2x type("image/png")) / "alt" | image-set(url("a.png") 1dppx, url("b.png") 2dppx type("image/png")) / "alt"
BAD_BG | false false false false false false false false false false false
BAD_CT | false false
KEEP_NEG | url("keep.png")
WANT

timeout 60 "$browser" --run --width=800 --height=600 "file://$work/values.html" > "$work/values.out" 2>&1
rc_val=$?
grep -E '^(SHEET|CCGRAD|basic|webkit|order|unsup|units|grad|multi|mask1|mask2|masksh|MASKSH_IMG|bisrc|BISH|content1|content2|BAD_BG|BAD_CT|KEEP_NEG) ' "$work/values.out" > "$work/values.got"

timeout 60 "$browser" --render --device-scale=1 --width=420 --height=110 --output="$work/r1.ppm" "file://$work/render.html" > "$work/r1.out" 2>&1
rc_r1=$?
timeout 60 "$browser" --render --device-scale=2 --width=840 --height=220 --output="$work/r2.ppm" "file://$work/render.html" > "$work/r2.out" 2>&1
rc_r2=$?

/usr/bin/python3 -I - "$work/r1.ppm" "$work/r2.ppm" > "$work/render.got" <<'PY'
import sys

def read_ppm(path):
    data = open(path, "rb").read()
    fields = data.split(b"\n", 3)
    w, h = [int(x) for x in fields[1].split()]
    return w, h, fields[3]

def color_at(img, x, y):
    w, _, px = img
    i = (y * w + x) * 3
    r, g, b = px[i], px[i + 1], px[i + 2]
    if r > 220 and g > 220 and b > 220:
        return "white"
    if r > 200 and g < 60 and b < 60:
        return "red"
    if g > 200 and r < 60 and b < 60:
        return "green"
    if b > 200 and r < 60 and g < 60:
        return "blue"
    return f"other({r},{g},{b})"

i1 = read_ppm(sys.argv[1])
i2 = read_ppm(sys.argv[2])

print("R1 dpr", color_at(i1, 10, 10))
print("R2 dpr", color_at(i2, 20, 20))
print("R1 tie", color_at(i1, 60, 10))
print("R1 type", color_at(i1, 110, 10))
print("R1 zero", color_at(i1, 160, 10))
print("R1 negcalc", color_at(i1, 210, 10))
print("R1 grad", color_at(i1, 260, 10))
print("R1 mask", color_at(i1, 310, 10), color_at(i1, 330, 10))
print("R1 bi", color_at(i1, 355, 10), color_at(i1, 370, 20))
print("R1 ct_el", color_at(i1, 35, 85), color_at(i1, 45, 85))
print("R1 ct_ps", color_at(i1, 95, 85), color_at(i1, 105, 85))
print("R1 ct_dpr", color_at(i1, 130, 60))
print("R2 ct_dpr", color_at(i2, 250, 110))
PY

cat > "$work/expected.render" <<'WANT'
R1 dpr red
R2 dpr blue
R1 tie green
R1 type green
R1 zero white
R1 negcalc white
R1 grad green
R1 mask blue white
R1 bi green green
R1 ct_el green white
R1 ct_ps red white
R1 ct_dpr red
R2 ct_dpr blue
WANT

ok=0
if [ "$rc_val" -eq 0 ] && diff -u "$work/expected.values" "$work/values.got"; then
	echo "PASS values"
else
	echo "FAIL values"
	ok=1
fi
if [ "$rc_r1" -eq 0 ] && [ "$rc_r2" -eq 0 ] && diff -u "$work/expected.render" "$work/render.got"; then
	echo "PASS render"
else
	echo "FAIL render"
	ok=1
fi
if [ "$ok" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
