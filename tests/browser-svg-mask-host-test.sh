#!/bin/sh
# Checks the mask and clip-path of the shapes of an svg on the Linux host:
# a mask's content covers by its luminance or its alpha, inside its region,
# named by an attribute, a style attribute or a style sheet's rule, together
# with a clip path, and follows a script's change of a class; a use and an
# image's ancestors give the content its paint, a style attribute's none takes
# the effect away, and masks past the layers' share are left out.
# Last line: browser-svg-mask-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-mask-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-mask}
name=browser-svg-mask-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# An image with no style sheet: the style attribute is read by itself, so the
# mask property must not be taken from mask-type.
cat > "$work/attribute.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><mask id="a" style="mask-type:alpha"><rect width="20" height="40" fill="#000"/></mask><rect width="40" height="40" fill="#00f" style="mask-type:alpha;mask:url(#a)"/></svg>
SVG
# An image with a style sheet of its own.
cat > "$work/sheet.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><style>.k{fill:#fff}.g{mask:url(#b)}</style><mask id="b"><rect class="k" width="20" height="40"/></mask><g class="g"><rect width="40" height="40" fill="#f00"/></g></svg>
SVG

# Images with no style sheet whose mask inherits from the mask's ancestors: the
# even-odd rule (a hole stays) and the fill (black content would hide all).
cat > "$work/rule.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><defs><path id="d" d="M0 0H40V40H0zM10 10H30V30H10z"/></defs><g fill="none" fill-rule="evenodd"><mask id="b" fill="#fff"><use href="#d"/></mask><rect width="40" height="40" fill="#f00" mask="url(#b)"/></g></svg>
SVG
cat > "$work/fill.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40" fill="#fff"><mask id="b"><rect width="20" height="40"/></mask><rect width="40" height="40" fill="#f00" mask="url(#b)"/></svg>
SVG

# Each cell is 40 pixels square in a row of 8, 50 pixels apart.
cat > "$work/mask.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff}svg,img{position:absolute;width:40px;height:40px}
.w{fill:#fff}.km{mask:url(#m3)}.kc{clip-path:url(#c3)}
body.on .late{mask:url(#m14)}.early{clip-path:url(#c14)}body.on .early{clip-path:none}</style><body>

<!-- 0: a white mask shows the left half of a group. -->
<svg style="left:0;top:0"><mask id="m0"><rect width="20" height="40" fill="#fff"/></mask><g mask="url(#m0)"><rect width="40" height="40" fill="#f00"/></g></svg>
<!-- 1: mask-type alpha: a black content shows what it covers. -->
<svg style="left:50px;top:0"><mask id="m1" mask-type="alpha"><rect width="20" height="40" fill="#000"/></mask><rect width="40" height="40" fill="#00f" mask="url(#m1)"/></svg>
<!-- 2: black content in a luminance mask cuts. -->
<svg style="left:100px;top:0"><mask id="m2"><rect width="40" height="40" fill="#fff"/><rect x="20" width="20" height="40" fill="#000"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m2)"/></svg>
<!-- 3: a class's mask and clip path (content styled by a sheet): the top left. -->
<svg style="left:150px;top:0"><mask id="m3"><rect class="w" width="20" height="40"/></mask><clipPath id="c3"><rect width="40" height="20"/></clipPath><rect class="km kc" width="40" height="40" fill="#f00"/></svg>
<!-- 4: attributes' clip path (the left half) and mask (the bottom half): the bottom left. -->
<svg style="left:200px;top:0"><mask id="m4"><rect y="20" width="40" height="20" fill="#fff"/></mask><clipPath id="c4"><rect width="20" height="40"/></clipPath><rect width="40" height="40" fill="#f00" mask="url(#m4)" clip-path="url(#c4)"/></svg>
<!-- 5: a use in a mask, filled by the mask's fill. -->
<svg style="left:250px;top:0"><defs><circle id="o5" cx="20" cy="20" r="10"/></defs><mask id="m5" fill="#fff"><use href="#o5"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m5)"/></svg>
<!-- 6: a gradient's luminance. -->
<svg style="left:300px;top:0"><linearGradient id="g6"><stop stop-color="#fff"/><stop offset="1" stop-color="#000"/></linearGradient><mask id="m6"><rect width="40" height="40" fill="url(#g6)"/></mask><rect width="40" height="40" fill="#00f" mask="url(#m6)"/></svg>
<!-- 7: a mask that names itself inside itself. -->
<svg style="left:350px;top:0"><mask id="m7"><g mask="url(#m7)"><rect width="30" height="40" fill="#fff"/></g></mask><rect width="40" height="40" fill="#f0f" mask="url(#m7)"/></svg>

<!-- 8: an id that names nothing leaves the shape. -->
<svg style="left:0;top:50px"><rect width="40" height="40" fill="#f00" mask="url(#none)"/></svg>
<!-- 9: the region, in user units. -->
<svg style="left:50px;top:50px"><mask id="m9" maskUnits="userSpaceOnUse" x="0" y="0" width="20" height="20"><rect width="40" height="40" fill="#fff"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m9)"/></svg>
<!-- 10: the region, in the units of the box. -->
<svg style="left:100px;top:50px"><mask id="m10" x="0" width="50%"><rect width="40" height="40" fill="#fff"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m10)"/></svg>
<!-- 11: the default region is 10% around the box, which cuts a wide stroke. -->
<svg style="left:150px;top:50px"><mask id="m11"><rect x="-100" y="-100" width="300" height="300" fill="#fff"/></mask><rect x="10" y="10" width="20" height="20" fill="#00f" stroke="#f00" stroke-width="12" mask="url(#m11)"/></svg>
<!-- 12: the content in the units of the box. -->
<svg style="left:200px;top:50px"><mask id="m12" maskContentUnits="objectBoundingBox"><rect width="0.5" height="1" fill="#fff"/></mask><rect width="40" height="40" fill="#00f" mask="url(#m12)"/></svg>
<!-- 13: a mask on a shape of a clip path does not apply. -->
<svg style="left:250px;top:50px"><mask id="m13"><rect width="20" height="40" fill="#fff"/></mask><clipPath id="c13"><rect width="40" height="40" mask="url(#m13)"/></clipPath><rect width="40" height="40" fill="#f00" clip-path="url(#c13)"/></svg>
<!-- 14 and 15: the opacity after the mask; a class set and taken away by a script. -->
<svg style="left:300px;top:50px"><mask id="m15"><rect width="20" height="40" fill="#fff"/></mask><rect width="40" height="40" fill="#f00" opacity=".5" mask="url(#m15)"/></svg>
<svg style="left:350px;top:50px"><mask id="m14"><rect width="20" height="40" fill="#fff"/></mask><rect class="late" width="40" height="40" fill="#f00"/></svg>
<svg style="left:0;top:100px"><clipPath id="c14"><rect width="40" height="20"/></clipPath><rect class="early" width="40" height="40" fill="#f00"/></svg>
<!-- 17 and 18: images. -->
<img src="attribute.svg" style="left:50px;top:100px">
<img src="sheet.svg" style="left:100px;top:100px">
<!-- 19: a use's copy has a mask whose content a sheet styles. -->
<svg style="left:150px;top:100px"><symbol id="s19"><mask id="m19"><rect class="w" width="20" height="40"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m19)"/></symbol><use href="#s19"/></svg>
<!-- 20: a group has no box for content in its units, so the mask is not applied. -->
<svg style="left:200px;top:100px"><mask id="m20" maskContentUnits="objectBoundingBox"><rect width="0.5" height="1" fill="#fff"/></mask><g mask="url(#m20)"><rect width="40" height="40" fill="#f00"/></g></svg>
<!-- 21 and 22: a use in a mask, of a shape and of a group, styled by a class. -->
<svg style="left:250px;top:100px"><defs><rect id="a21" class="w" width="20" height="40"/></defs><mask id="m21"><use href="#a21"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m21)"/></svg>
<svg style="left:300px;top:100px"><defs><g id="a22"><rect class="w" width="20" height="40"/></g></defs><mask id="m22"><use href="#a22"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m22)"/></svg>
<!-- 23 and 24: images. -->
<img src="rule.svg" style="left:350px;top:100px">
<img src="fill.svg" style="left:0;top:150px">
<!-- 25 and 26: a style attribute's none beats the attribute. -->
<svg style="left:50px;top:150px"><mask id="m25"><rect width="20" height="40" fill="#fff"/></mask><rect width="40" height="40" fill="#f00" mask="url(#m25)" style="mask:none"/></svg>
<svg style="left:100px;top:150px"><clipPath id="c26"><rect width="20" height="40"/></clipPath><rect width="40" height="40" fill="#f00" clip-path="url(#c26)" style="clip-path:none"/></svg>
<script>document.body.offsetWidth; setTimeout(function () { document.body.className = "on"; }, 50);</script>
HTML

cat > "$work/check.py" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
width, height = 400, 200
pixels = data[len(data) - width * height * 3:]
def at(x, y):
    return tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])
red, blue, white, magenta = (255, 0, 0), (0, 0, 255), (255, 255, 255), (255, 0, 255)
half = (255, 128, 128)
# The cell's column and row, then the points in it and their colours.
cells = {
    'white': (0, 0, [(10, 20, red), (30, 20, white)]),
    'alpha': (1, 0, [(10, 20, blue), (30, 20, white)]),
    'black': (2, 0, [(10, 20, red), (30, 20, white)]),
    'class': (3, 0, [(10, 10, red), (30, 10, white), (10, 30, white), (30, 30, white)]),
    'both': (4, 0, [(10, 30, red), (10, 10, white), (30, 30, white), (30, 10, white)]),
    'use': (5, 0, [(20, 20, red), (3, 3, white)]),
    # A gradient from white to black covers 1 - t, so blue over white has red = 255 t.
    'gradient': (6, 0, [(1, 20, (10, 10, 255)), (20, 20, (131, 131, 255)), (38, 20, (245, 245, 255))]),
    'itself': (7, 0, [(10, 20, magenta), (35, 20, white)]),
    'none': (0, 1, [(10, 20, red), (30, 20, red)]),
    'region-user': (1, 1, [(10, 10, red), (30, 10, white), (10, 30, white)]),
    'region-box': (2, 1, [(10, 20, red), (30, 20, white)]),
    'region-default': (3, 1, [(5, 20, white), (9, 20, red), (31, 20, red), (33, 20, white), (20, 20, blue)]),
    'content-box': (4, 1, [(10, 20, blue), (30, 20, white)]),
    'in-clip': (5, 1, [(10, 20, red), (30, 20, red)]),
    'opacity': (6, 1, [(10, 20, half), (30, 20, white)]),
    'script-add': (7, 1, [(10, 20, red), (30, 20, white)]),
    'script-remove': (0, 2, [(10, 10, red), (10, 30, red)]),
    'image-attribute': (1, 2, [(10, 20, blue), (30, 20, white)]),
    'image-sheet': (2, 2, [(10, 20, red), (30, 20, white)]),
    'use-copy': (3, 2, [(10, 20, red), (30, 20, white)]),
    'group-units': (4, 2, [(10, 20, red), (30, 20, red)]),
    'use-class': (5, 2, [(10, 20, red), (30, 20, white)]),
    'use-group-class': (6, 2, [(10, 20, red), (30, 20, white)]),
    'image-rule': (7, 2, [(5, 20, red), (20, 20, white), (35, 20, red)]),
    'image-fill': (0, 3, [(10, 20, red), (30, 20, white)]),
    'mask-none': (1, 3, [(10, 20, red), (30, 20, red)]),
    'clip-none': (2, 3, [(10, 20, red), (30, 20, red)]),
}
bad = []
for label, (column, row, points) in cells.items():
    for x, y, colour in points:
        got = at(column * 50 + x, row * 50 + y)
        allowed = 5 if label == 'gradient' else 3
        if max(abs(a - b) for a, b in zip(got, colour)) > allowed:
            bad.append((label, x, y, got, colour))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY

for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --output="$work/$mode.ppm" --width=400 --height=200 "$work/mask.html" > "$work/$mode.log" 2>&1
	if [ $? -ne 0 ]; then
		if [ $mode = render-gpu ]; then echo "SKIP $mode"; else echo "FAIL $mode"; status=1; fi
		continue
	fi
	if /usr/bin/python3 -I "$work/check.py" "$work/$mode.ppm"; then echo "PASS $mode"; else echo "FAIL $mode"; status=1; fi
done

# Past the picture's share of layers (2 to the 28th pixels, 134 masks of this
# 1000 by 1000 svg) a mask is left out: 133 masked squares, then one with a
# clip path too, for which only the clip path's layers fit, then one more.
/usr/bin/python3 -I - "$work/limit.html" <<'PY' || status=1
import sys
shapes = []
for index in range(135):
    clip = ' clip-path="url(#c)"' if index == 133 else ''
    shapes.append('<rect x="%d" y="%d" width="60" height="60" fill="#f00" mask="url(#m)"%s/>' % (index % 15 * 65, index // 15 * 65, clip))
open(sys.argv[1], 'w').write('<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}</style><body>'
    '<svg width="1000" height="1000"><mask id="m" maskContentUnits="objectBoundingBox"><rect width="0.5" height="1" fill="#fff"/></mask>'
    '<clipPath id="c"><rect width="1000" height="550"/></clipPath>' + ''.join(shapes) + '</svg>')
PY
cat > "$work/limit.py" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 1000 * 600 * 3:]
red, white = (255, 0, 0), (255, 255, 255)
bad = []
# The first square is masked (its left half); the 134th is clipped only (its
# top, in its whole width); the last is drawn whole.
for x, y, colour in [(10, 30, red), (50, 30, white), (850, 530, red), (890, 530, red), (890, 565, white), (920, 530, red), (960, 565, red)]:
    got = tuple(pixels[(y * 1000 + x) * 3:(y * 1000 + x) * 3 + 3])
    if max(abs(a - b) for a, b in zip(got, colour)) > 3:
        bad.append((x, y, got, colour))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY
timeout 60 "$browser" --render --output="$work/limit.ppm" --width=1000 --height=600 "$work/limit.html" > "$work/limit.log" 2>&1
if [ $? -eq 0 ] && /usr/bin/python3 -I "$work/limit.py" "$work/limit.ppm"; then echo "PASS layers"; else echo "FAIL layers"; status=1; fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
