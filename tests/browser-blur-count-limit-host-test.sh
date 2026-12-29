#!/bin/sh
# Checks that filtered boxes keep their blur on the GPU when the frame's
# filters have taken all but one of their parameter blocks: a box that no
# longer fits is drawn another way rather than on a picture so small that
# its blur is lost.
# Last line: browser-blur-count-limit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-blur-count-limit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-blur-count-limit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# The GPU on a CPU device has 256 blocks a frame.  84 boxes take 3 each, one
# box 2 and the filtered parent 1: one block is left for the 10 boxes inside
# it, each of which needs 2.
/usr/bin/python3 -I - "$work/page.html" <<'PY'
import sys

out = '<!DOCTYPE html><style>body{margin:0;background:#fff}div{position:absolute;width:20px;height:20px;background:#000}</style>\n'
for i in range(84):
    out += ('<div style="left:%dpx;top:%dpx;background:rgb(%d,0,0);filter:grayscale(1) blur(2px) drop-shadow(0 0 3px blue)"></div>\n'
            % (10 + (i % 17) * 28, 10 + (i // 17) * 28, i * 3))
out += '<div style="left:458px;top:122px;filter:grayscale(1) blur(2px)"></div>\n'
out += '<div style="left:0;top:150px;width:460px;height:40px;background:none;filter:brightness(1)">\n'
for i in range(10):
    out += '<div style="left:%dpx;top:10px;filter:grayscale(1) blur(1px);background:rgb(0,%d,0)"></div>\n' % (10 + i * 40, i)
out += '</div>\n'
open(sys.argv[1], 'w').write(out)
PY

status=0
for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --settle-ms=200 --width=500 --height=200 --output="$work/$mode.ppm" "$work/page.html" > "$work/$mode.out" 2>&1 || {
		echo "$name: FAIL ($mode)"
		exit 1
	}
	/usr/bin/python3 -I - "$work/$mode.ppm" "$mode" <<'PY' || status=1
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
for index in range(10):
    # One pixel left of the box: a blurred edge is grey there, a lost blur leaves it near white.
    at = (170 * width + 9 + index * 40) * 3
    colour = data[3][at]
    if colour < 160 or colour > 180:
        print('%s box %d: %d, not about 171' % (sys.argv[2], index, colour))
        failed = 1
sys.exit(failed)
PY
done
[ $status -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
