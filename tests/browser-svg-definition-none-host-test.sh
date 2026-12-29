#!/bin/sh
# Checks that a definition of an inline svg that is display: none itself is
# not used, as Chromium does: a gradient or a pattern paints only the
# fallback, a clip path or a mask is not applied, and a filter leaves the
# element not drawn; a marker still is drawn, and a gradient under a hidden
# group still paints.
# Last line: browser-svg-definition-none-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-definition-none-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-definition-none-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# Squares of 20 pixels in a row, 30 pixels apart.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0; background: white; } svg { position: absolute; top: 0; width: 20px; height: 20px; overflow: hidden; }
.defs { width: 0; height: 0; } .gone { display: none; }</style>
<svg class=defs>
<linearGradient id=gradient style="display:none"><stop stop-color="red"/></linearGradient>
<radialGradient id=radial class=gone><stop stop-color="red"/></radialGradient>
<pattern id=pattern width=20 height=20 patternUnits=userSpaceOnUse display=none><rect width=20 height=20 fill=red /></pattern>
<clipPath id=clip style="display:none"><rect width=10 height=20 /></clipPath>
<mask id=mask display=none><rect width=10 height=20 fill=white /></mask>
<filter id=filter style="display:none" x=0 y=0 width=1 height=1><feFlood flood-color=red /></filter>
<marker id=marker markerWidth=20 markerHeight=20 markerUnits=userSpaceOnUse style="display:none"><rect width=20 height=20 fill=lime /></marker>
<g style="display:none"><linearGradient id=grouped><stop stop-color="lime"/></linearGradient></g>
</svg>
<svg style="left:0"><rect width=20 height=20 fill="url(#gradient) lime"/></svg>
<svg style="left:30px"><rect width=20 height=20 fill="lime"/><rect width=20 height=20 fill="url(#radial)"/></svg>
<svg style="left:60px"><rect width=20 height=20 fill="url(#pattern) lime"/></svg>
<svg style="left:90px"><rect width=20 height=20 fill="lime" clip-path="url(#clip)"/></svg>
<svg style="left:120px"><rect width=20 height=20 fill="lime" mask="url(#mask)"/></svg>
<svg style="left:150px"><rect width=20 height=20 fill="lime"/><rect width=20 height=20 fill="red" filter="url(#filter)"/></svg>
<svg style="left:180px"><path d="M0 0H20" marker-start="url(#marker)" fill="none"/></svg>
<svg style="left:210px"><rect width=20 height=20 fill="url(#grouped)"/></svg>
HTML

timeout 30 "$browser" --render --settle-ms=300 --width=240 --height=30 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
names = ['gradient', 'radial', 'pattern', 'clip path', 'mask', 'filter', 'marker', 'hidden group']
for index, what in enumerate(names):
    for x in (5, 15):
        at = (10 * width + index * 30 + x) * 3
        colour = tuple(data[3][at:at + 3])
        if colour != (0, 255, 0):
            print('%s at %d: %r' % (what, x, colour))
            failed = 1
sys.exit(failed)
PY
echo "$name: PASS"
