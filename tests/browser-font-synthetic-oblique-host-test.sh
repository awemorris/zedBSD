#!/bin/sh
# Checks that italic and oblique text leans when the font has no italic face:
# in the default faces, bold, a web font and SVG text, and that upright text,
# a face declared as italic, the advances and the line heights do not change.
# Last line: browser-font-synthetic-oblique-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-synthetic-oblique-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-font-synthetic-oblique-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-synthetic-oblique.XXXXXX") || exit 1
fi
font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
[ -r "$font" ] || { echo "$name: FAIL (missing font $font)"; exit 1; }

# One text a row of 60 pixels: its name, how it leans (1 or 0), and its markup.
cat > "$work/page.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>oblique</title>
<style>
@font-face { font-family: R; src: url(file://$font); }
@font-face { font-family: I; src: url(file://$font); font-style: italic; }
@font-face { font-family: V; src: url(file://$font); font-weight: 700; }
body { margin: 0; background: #fff; color: #000; }
div { position: absolute; left: 40px; font: 40px/60px sans-serif; white-space: nowrap; }
svg { display: block; }
</style>
<script>
const rows = [
	['plain', '<span>HHHH</span>'],
	['i', '<i>HHHH</i>'],
	['em bold', '<b><em>HHHH</em></b>'],
	['oblique', '<span style="font-style: oblique">HHHH</span>'],
	['mono', '<i style="font-family: monospace">HHHH</i>'],
	['web normal face', '<i style="font-family: R">HHHH</i>'],
	['web italic face', '<i style="font-family: I">HHHH</i>'],
	['web bold', '<i style="font-family: V; font-weight: 700">HHHH</i>'],
	['web upright', '<span style="font-family: R">HHHH</span>'],
	['normal in italic', '<i><span style="font-style: normal">HHHH</span></i>'],
	['svg style', '<svg width="300" height="60"><text y="44" font-size="40" style="font-style: italic">HHHH</text></svg>'],
	['svg attribute', '<svg width="300" height="60"><text y="44" font-size="40" font-style="italic">HHHH</text></svg>'],
	['large', '<i style="font-size: 50px">HHHH</i>']
];
rows.forEach((row, index) => document.write('<div style="top:' + index * 60 + 'px">' + row[1] + '</div>'));
const wide = (index) => document.querySelectorAll('div')[index].getBoundingClientRect();
onload = () => document.fonts.ready.then(() => {
	const same = wide(0).width === wide(1).width && wide(0).height === wide(1).height && wide(5).width === wide(8).width;
	console.log(same ? 'BOXES SAME' : 'BOXES DIFFER ' + wide(0).width + ' ' + wide(1).width);
});
</script>
HTML
timeout 60 "$browser" --run --settle-ms=1500 --output="$work/page.ppm" --width=400 --height=780 "file://$work/page.html" > "$work/out" 2>&1
failed=0
grep -q 'BOXES SAME' "$work/out" || { echo "FAIL: the advances changed"; tail -3 "$work/out"; failed=1; }
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || failed=1
import sys
from PIL import Image

# How each row leans: the middle of its ink moves left by this for each pixel down.
LEANS = [('plain', 0), ('i', 1), ('em bold', 1), ('oblique', 1), ('mono', 1), ('web normal face', 1), ('web italic face', 0),
         ('web bold', 1), ('web upright', 0), ('normal in italic', 0), ('svg style', 1), ('svg attribute', 1), ('large', 1)]
image = Image.open(sys.argv[1]).convert('L')
failed = 0
for row, (name, leans) in enumerate(LEANS):
    points = []
    for y in range(row * 60, row * 60 + 60):
        line = [255 - v for v in image.crop((0, y, 400, y + 1)).tobytes()]
        ink = sum(line)
        if ink > 1500:
            points.append((y, sum(x * v for x, v in enumerate(line)) / ink))
    if len(points) < 15:
        print('FAIL %s: no text' % name)
        failed = 1
        continue
    # Without the first and the last row, whose ink is a part of a pixel's.
    points = points[1:-1]
    mean_y = sum(p[0] for p in points) / len(points)
    mean_x = sum(p[1] for p in points) / len(points)
    slope = -sum((p[0] - mean_y) * (p[1] - mean_x) for p in points) / sum((p[0] - mean_y) ** 2 for p in points)
    good = abs(slope - 0.249 * leans) < 0.02
    print('%s %s: leans %.3f' % ('ok' if good else 'FAIL', name, slope))
    failed |= not good
sys.exit(failed)
PY
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
