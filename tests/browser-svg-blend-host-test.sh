#!/bin/sh
# Checks mix-blend-mode and isolation on the groups and shapes of an inline
# svg, drawn by the CPU and by the GPU.
# Last line: browser-svg-blend-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-blend-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-blend-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# Squares of 40 pixels, 50 pixels apart.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style>body { margin: 0; background: white; } svg { position: absolute; top: 0; width: 40px; height: 40px; }</style>
<svg style="left:0"><rect width=40 height=40 fill="#f00"/><g style="mix-blend-mode:multiply"><rect width=40 height=40 fill="#0f0"/></g></svg>
<svg style="left:50px"><rect width=40 height=40 fill="#f00"/><g style="mix-blend-mode:screen"><rect width=40 height=40 fill="#00f"/></g></svg>
<svg style="left:100px"><rect width=40 height=40 fill="#ff0"/><g style="mix-blend-mode:difference"><rect width=40 height=40 fill="#f00"/></g></svg>
<svg style="left:150px"><rect width=40 height=40 fill="#f00"/><rect width=40 height=40 fill="#0f0" style="mix-blend-mode:multiply"/></svg>
<svg style="left:200px"><rect width=40 height=40 fill="#f00"/><g style="isolation:isolate"><g style="mix-blend-mode:multiply"><rect width=40 height=40 fill="#0f0"/></g></g></svg>
<svg style="left:250px"><rect width=40 height=40 fill="#f00"/><rect width=40 height=40 fill="#0f0" style="mix-blend-mode:multiply" opacity=".5"/></svg>
HTML

status=0
for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --settle-ms=300 --width=300 --height=40 --output="$work/$mode.ppm" "$work/page.html" > "$work/$mode.out" 2>&1 || {
		echo "$name: FAIL ($mode)"
		exit 1
	}
	/usr/bin/python3 -I - "$work/$mode.ppm" "$mode" <<'PY' || status=1
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
for index, (what, want) in enumerate([('multiply group', (0, 0, 0)), ('screen group', (255, 0, 255)),
                                      ('difference group', (0, 255, 0)), ('multiply shape', (0, 0, 0)),
                                      ('isolated multiply', (0, 255, 0)), ('half multiply', (128, 0, 0))]):
    at = (20 * width + index * 50 + 20) * 3
    colour = tuple(data[3][at:at + 3])
    if any(abs(a - b) > 1 for a, b in zip(colour, want)):
        print('%s %s: %r, not %r' % (sys.argv[2], what, colour, want))
        failed = 1
sys.exit(failed)
PY
done
[ $status -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
