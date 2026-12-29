#!/bin/sh
# Checks the url(#id) and href references of an inline svg to ids that are not
# ASCII, written as they are, percent encoded or with CSS escapes, and that an
# id too long to keep names nothing rather than another element by its start.
# Last line: browser-svg-id-unicode-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-id-unicode-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-id-unicode-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# Squares of 20 pixels in a row, each green when its reference is found right.
/usr/bin/python3 -I - "$work/page.html" <<'PY' || { echo "$name: FAIL (page)"; exit 1; }
import sys

long_id = 'a' * 70
head = '''<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: white; }
svg { position: absolute; top: 0; width: 20px; height: 20px; overflow: hidden; }
.defs { width: 0; height: 0; }
</style>
<svg class=defs>
<linearGradient id="緑"><stop stop-color="lime"/></linearGradient>
<linearGradient id="templated" href="#%E7%B7%91"/>
<clipPath id="切"><rect width="20" height="20"/></clipPath>
<mask id="覆"><rect width="20" height="20" fill="white"/></mask>
<rect id="四角" width="20" height="20" fill="lime"/>
<filter id="流" x="0" y="0" width="1" height="1"><feFlood flood-color="lime"/></filter>
<linearGradient id="''' + long_id[:63] + '''"><stop stop-color="red"/></linearGradient>
</svg>
'''
shapes = [
    '<rect width=20 height=20 fill="url(#緑)"/>',
    '<rect width=20 height=20 fill="url(#%E7%B7%91)"/>',
    '<rect width=20 height=20 style="fill:url(\'#緑\')"/>',
    '<rect width=20 height=20 style="fill:url(#\\7DD1)"/>',
    '<rect width=40 height=40 fill="lime" clip-path="url(#%E5%88%87)"/>',
    '<rect width=40 height=40 fill="lime" style="clip-path:url(#切)"/>',
    '<rect width=20 height=20 fill="lime" mask="url(#%E8%A6%86)"/>',
    '<rect width=20 height=20 fill="url(#templated)"/>',
    '<use href="#%E5%9B%9B%E8%A7%92"/>',
    '<rect width=20 height=20 fill="red" filter="url(#%E6%B5%81)"/>',
    '<rect width=20 height=20 fill="lime"/><rect width=20 height=20 fill="url(#' + long_id + ')"/>',
]
body = ''.join('<svg style="left:%dpx">%s</svg>\n' % (20 * i, s) for i, s in enumerate(shapes))
open(sys.argv[1], 'w', encoding='utf-8').write(head + body)
PY

timeout 30 "$browser" --render --settle-ms=300 --width=240 --height=40 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
names = ['as written', 'percent', 'quoted style', 'css escape', 'clip percent', 'clip style', 'mask percent',
         'gradient href', 'use href', 'filter percent', 'long id']
for index, what in enumerate(names):
    at = (10 * width + index * 20 + 10) * 3
    colour = tuple(data[3][at:at + 3])
    if colour != (0, 255, 0):
        print('%s: %r' % (what, colour))
        failed = 1
sys.exit(failed)
PY
echo "$name: PASS"
