#!/bin/sh
# Checks -webkit-cross-fade() of two gradients: read and computed (the share held within 0 and 1, currentcolor, a
# nested one, lengths in ems), refused when an argument is not a gradient or it is nested too deep, and drawn as the two
# mixed, in a background, the shorthand, image-set(), a border image, a mask and a list-style-image, and over a box of
# more pixels than one bitmap may have, by the CPU and by the GPU.
# Last line: browser-cross-fade-gradient-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cross-fade-gradient-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cross-fade-gradient-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cross-fade-gradient.XXXXXX") || exit 1
fi

# The values are written by the script of the page, so that the two plain gradients are named once.  The boxes are
# 100 by 50 and stacked from the top in the order of the list, then the list item.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>cross-fade of gradients</title>
<style>
body{margin:0;font:20px/20px monospace;background:#fff}
div{width:100px;height:50px}
.none{height:0}
#list{margin:0;padding:0 0 0 40px}
</style>
<div id="basic"></div>
<div id="share"></div>
<div id="current" style="color:rgb(0,0,255)"><div id="child" style="color:rgb(255,0,0);background-image:inherit;height:0"></div></div>
<div id="nested"></div>
<div id="ems" style="font-size:16px"></div>
<div id="short"></div>
<div id="set"></div>
<div id="border" style="border:10px solid;box-sizing:border-box"></div>
<div id="mask" style="background:#000"></div>
<ul id="list"><li id="item">ab</li></ul>
<div class="none" id="high"></div>
<div class="none" id="low"></div>
<script>
const red = 'linear-gradient(red,red)', blue = 'linear-gradient(blue,blue)', lime = 'linear-gradient(lime,lime)';
const fade = (from, to, share) => '-webkit-cross-fade(' + from + ', ' + to + ', ' + share + ')';
const set = (id, property, value) => { document.getElementById(id).style[property] = value; };
set('basic', 'backgroundImage', fade(red, blue, '.5'));
set('share', 'backgroundImage', fade('linear-gradient(90deg,red,lime)', blue, '25%'));
set('current', 'backgroundImage', fade('linear-gradient(transparent,transparent)', 'linear-gradient(currentcolor,currentcolor)', '.5'));
set('nested', 'backgroundImage', fade(fade(red, blue, '.5'), lime, '.5'));
set('ems', 'backgroundImage', fade(red, 'radial-gradient(circle 1em, lime, lime 1em, blue 1em)', '1'));
set('short', 'background', fade(red, blue, '.5') + ' 0 0/50px 50px no-repeat');
set('set', 'backgroundImage', 'image-set(' + fade(red, blue, '.5') + ' 1x)');
set('border', 'borderImage', fade(red, blue, '.5') + ' 1');
set('mask', 'maskImage', fade('linear-gradient(#000,#000)', 'linear-gradient(transparent,transparent)', '.5'));
set('item', 'listStyleImage', fade(red, blue, '.5'));
set('high', 'backgroundImage', fade(red, blue, '1.5'));
set('low', 'backgroundImage', fade(red, blue, '-1'));
window.onload = () => {
	for (const [id, property] of [['basic', 'backgroundImage'], ['share', 'backgroundImage'], ['current', 'backgroundImage'],
		['child', 'backgroundImage'], ['nested', 'backgroundImage'], ['ems', 'backgroundImage'], ['short', 'backgroundImage'],
		['set', 'backgroundImage'], ['border', 'borderImageSource'], ['mask', 'maskImage'], ['item', 'listStyleImage'],
		['high', 'backgroundImage'], ['low', 'backgroundImage']])
		console.log('CF ' + id + ' ' + getComputedStyle(document.getElementById(id))[property]);
	const nest = (levels) => levels ? fade(nest(levels - 1), blue, '.5') : red;
	console.log('CF content ' + CSS.supports('content', fade(red, blue, '.5')));
	console.log('CF refused ' + [fade(red, blue, '.5').replace(', .5', ''), fade(red, blue, '.5, .5'), fade(red, 'red', '.5'),
		fade(red, 'url(a.png)', '.5'), '-webkit-cross-fade(' + red + ' ' + blue + ', .5)'].map(v => CSS.supports('background-image', v)).join(' '));
	console.log('CF depth ' + [8, 9].map(levels => CSS.supports('background-image', nest(levels))).join(' '));
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=600 --width=300 --height=500 "$work/page.html" > "$work/out" 2>&1
grep -o 'CF .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
CF basic -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5)
CF share -webkit-cross-fade(linear-gradient(90deg, rgb(255, 0, 0), rgb(0, 255, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.25)
CF current -webkit-cross-fade(linear-gradient(rgba(0, 0, 0, 0), rgba(0, 0, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5)
CF child -webkit-cross-fade(linear-gradient(rgba(0, 0, 0, 0), rgba(0, 0, 0, 0)), linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), 0.5)
CF nested -webkit-cross-fade(-webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5), linear-gradient(rgb(0, 255, 0), rgb(0, 255, 0)), 0.5)
CF ems -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), radial-gradient(16px, rgb(0, 255, 0), rgb(0, 255, 0) 16px, rgb(0, 0, 255) 16px), 1)
CF short -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5)
CF set image-set(-webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5) 1dppx)
CF border -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5)
CF mask -webkit-cross-fade(linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0)), linear-gradient(rgba(0, 0, 0, 0), rgba(0, 0, 0, 0)), 0.5)
CF item -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0.5)
CF high -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 1)
CF low -webkit-cross-fade(linear-gradient(rgb(255, 0, 0), rgb(255, 0, 0)), linear-gradient(rgb(0, 0, 255), rgb(0, 0, 255)), 0)
CF content true
CF refused false false false false false
CF depth true false
EXPECTED
failed=0
diff -u "$work/expected" "$work/actual" || failed=1

# The pixels: half red and half blue; a quarter of blue over red to green; half blue over nothing; a quarter each of red
# and blue with half lime; the mask half clear over white; the list marker left of the item's text.
timeout 60 "$browser" --render --settle-ms=600 --output="$work/page.ppm" --width=300 --height=500 "$work/page.html" > /dev/null 2>&1
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || failed=1
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
checks = [
    ('basic', (50, 25), (128, 0, 128), 2),
    ('share left', (2, 75), (186, 5, 64), 3),
    ('share middle', (50, 75), (95, 97, 64), 3),
    ('share right', (97, 75), (5, 186, 64), 3),
    ('currentcolor', (50, 125), (127, 127, 255), 2),
    ('nested', (50, 175), (64, 128, 64), 2),
    ('ems', (50, 225), (0, 255, 0), 2),
    ('shorthand', (25, 275), (128, 0, 128), 2),
    ('shorthand edge', (75, 275), (255, 255, 255), 2),
    ('image-set', (50, 325), (128, 0, 128), 2),
    ('border', (5, 375), (128, 0, 128), 2),
    ('border middle', (50, 375), (255, 255, 255), 2),
    ('mask', (50, 425), (127, 127, 127), 2),
    ('marker', (20, 460), (128, 0, 128), 2),
]
failed = 0
for name, point, want, slack in checks:
    got = image.getpixel(point)
    if any(abs(g - w) > slack for g, w in zip(got, want)):
        print('%s %s: %s, want %s' % (name, point, got, want))
        failed = 1
sys.exit(failed)
PY

# A box of 400 by 200000 pixels, more than one bitmap may have, shown where it is red and where it is lime, each half
# mixed with blue.
cat > "$work/huge.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8">
<style>
body{margin:0;background:#fff}
.s{position:absolute;top:0;width:100px;height:100px;overflow:hidden}
.b{width:400px;height:200000px;background:-webkit-cross-fade(linear-gradient(170deg,red 0 100000px,lime 100000px),linear-gradient(blue,blue),.5)}
</style>
<div class="s" style="left:0"><div class="b"></div></div>
<div class="s" style="left:100px"><div class="b"></div></div>
<script>
document.querySelectorAll('.s').forEach(function (s, i) { s.scrollTop = i === 0 ? 20000 : 170000; });
</script>
PAGE

for mode in render render-gpu; do
	if ! timeout 120 "$browser" --$mode --settle-ms=500 --width=200 --height=100 --output="$work/huge-$mode.ppm" "$work/huge.html" 2> "$work/huge-$mode.log"; then
		echo "$mode: did not draw"
		failed=1
		continue
	fi
	/usr/bin/python3 -I - "$work/huge-$mode.ppm" "$mode" <<'PY' || failed=1
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
failed = 0
for point, want in [((50, 50), (128, 0, 128)), ((150, 50), (0, 128, 128))]:
    got = image.getpixel(point)
    if any(abs(g - w) > 2 for g, w in zip(got, want)):
        print('%s huge %s: %s, want %s' % (sys.argv[2], point, got, want))
        failed = 1
sys.exit(failed)
PY
done

if [ $failed -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
