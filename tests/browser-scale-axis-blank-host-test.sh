#!/bin/sh
# Checks that a box scaled along one axis has sharp edges, whether or not there are spaces between its tags.
# Last line: browser-scale-axis-blank-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scale-axis-blank-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-scale-axis-blank-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-scale-axis-blank}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>div { position: absolute; width: 100px; height: 100px; background: #008000; }</style>
<div style="left: 100px; top: 50px; transform: scaleX(2)">
</div><div style="left: 400px; top: 100px; transform: scaleY(2)">
	</div>
HTML
timeout 60 "$browser" --run --settle-ms=200 --width=600 --height=400 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1
if [ $? -eq 0 ] && /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
pixels = open(sys.argv[1], 'rb').read()[-600 * 400 * 3:]
points = [(49, 100), (50, 100), (249, 100), (250, 100), (450, 49), (450, 50), (450, 249), (450, 250)]
colors = [pixels[(y * 600 + x) * 3:(y * 600 + x + 1) * 3].hex() for x, y in points]
print(colors)
sys.exit(colors != ['ffffff', '008000', '008000', 'ffffff'] * 2)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
