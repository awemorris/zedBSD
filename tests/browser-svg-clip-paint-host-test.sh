#!/bin/sh
# Checks on the Linux host that a clip path takes the area of its shapes'
# fills whatever paints them: fill none, transparent and naming nothing,
# fill-opacity and opacity 0, a stroke, a use and a tspan; that hidden and
# undisplayed shapes still clip everything away; and that a mask's content
# keeps its paints.  Inline, in an <img> and as a CSS background.
# Last line: browser-svg-clip-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-clip-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-clip-paint}
name=browser-svg-clip-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page (without a third argument) or the check of its picture.  Each cell
# is 40 pixels square in a row of 8, 50 pixels apart, red under its clip path;
# the clips are 20 pixels square in the middle.
cat > "$work/cells.py" <<'PY'
import sys, urllib.parse

shape = 'x="10" y="10" width="20" height="20"'
drawn, nothing = 1, 0
cells = [
    ('plain', drawn, '<rect %s/>' % shape),
    ('fill-none', drawn, '<rect fill="none" %s/>' % shape),
    ('fill-transparent', drawn, '<rect fill="transparent" %s/>' % shape),
    ('fill-missing', drawn, '<rect fill="url(#missing)" %s/>' % shape),
    ('fill-opacity', drawn, '<rect fill-opacity="0" %s/>' % shape),
    ('opacity', drawn, '<rect opacity="0" %s/>' % shape),
    ('stroke-only', drawn, '<rect fill="none" stroke="#000" stroke-width="12" %s/>' % shape),
    ('stroke-wide', drawn, '<rect stroke="#000" stroke-width="12" %s/>' % shape),
    ('style', drawn, '<rect style="fill:none" %s/>' % shape),
    ('path', drawn, '<path fill="none" d="M10 10h20v20h-20z"/>'),
    ('use', drawn, '<use href="#s" fill="none"/>'),
    ('text', drawn, '<text x="0" y="36" font-size="44" fill="none">\u2588<tspan fill="none">\u2588</tspan></text>'),
    ('hidden', nothing, '<rect visibility="hidden" %s/>' % shape),
    ('display', nothing, '<rect display="none" %s/>' % shape),
    ('mask', drawn, None),
    ('mask-fill-none', nothing, None),
    ('img', drawn, None),
    ('background', drawn, None),
]

def svg(number, content, extra=''):
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40" %s><defs><rect id="s" fill="none" %s/>'
        '<clipPath id="c%d">%s</clipPath></defs><g clip-path="url(#c%d)"><rect width="40" height="40" fill="#f00"/></g></svg>'
        % (extra, shape, number, content, number))

def masked(number, content, extra):
    return ('<svg width="40" height="40" %s><mask id="c%d">%s</mask><g mask="url(#c%d)">'
        '<rect width="40" height="40" fill="#f00"/></g></svg>' % (extra, number, content, number))

if len(sys.argv) < 3:
    html = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}'
        'svg,img,i{position:absolute;width:40px;height:40px}</style><body>']
    for index, (label, shown, content) in enumerate(cells):
        place = 'style="left:%dpx;top:%dpx' % (index % 8 * 50, index // 8 * 50)
        url = 'data:image/svg+xml;charset=utf-8,' + urllib.parse.quote(svg(index, cells[1][2]))
        if label == 'mask':
            html.append(masked(index, '<rect fill="#fff" %s/>' % shape, place + '"'))
        elif label == 'mask-fill-none':
            html.append(masked(index, '<rect fill="none" %s/>' % shape, place + '"'))
        elif label == 'img':
            html.append('<img src="%s" %s">' % (url, place))
        elif label == 'background':
            html.append("<i %s;background-image:url('%s')\"></i>" % (place, url))
        else:
            html.append(svg(index, content, place + '"'))
    open(sys.argv[1], 'w').write('\n'.join(html))
    sys.exit(0)

width, height = 400, 150
data = open(sys.argv[2], 'rb').read()
pixels = data[len(data) - width * height * 3:]
status = 0
for index, (label, shown, content) in enumerate(cells):
    left, top = index % 8 * 50, index // 8 * 50
    # The middle of the clip and a point just outside it (the text's block covers more than the clips do).
    for x, y, red in ((20, 20, shown), (7, 20, 0)):
        if label == 'text' and x == 7:
            continue
        offset = ((top + y) * width + left + x) * 3
        got = pixels[offset:offset + 3].hex()
        if got != ('ff0000' if red else 'ffffff'):
            print(label, x, y, got)
            status = 1
sys.exit(status)
PY
/usr/bin/python3 -I "$work/cells.py" "$work/clip.html" || { echo "$name: FAIL (page)"; exit 1; }

# Draws the page with the CPU and with the GPU (skipped where there is none).
status=0
for way in render render-gpu; do
	if ! timeout 60 "$browser" "--$way" --output="$work/$way.ppm" --width=400 --height=150 "$work/clip.html" > "$work/$way.log" 2>&1; then
		case $way in
		render-gpu) echo "SKIP $way" ;;
		*) echo "FAIL $way"; status=1 ;;
		esac
		continue
	fi
	if /usr/bin/python3 -I "$work/cells.py" "$work/clip.html" "$work/$way.ppm"; then
		echo "PASS $way"
	else
		echo "FAIL $way"
		status=1
	fi
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
