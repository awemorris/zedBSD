#!/bin/sh
# Checks appearance: menulist-button: a drop-down select is drawn from its own background and border, a list box and any other control
# as auto draws it, and the computed value keeps the keyword.
# Last line: browser-menulist-button-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-menulist-button-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-menulist-button-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-menulist-button}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; } select, input { position: absolute; left: 0; width: 200px; height: 40px; box-sizing: border-box; }
.m { appearance: menulist-button; }
</style>
<select style="top: 0"></select>
<select class="m" style="top: 50px" id="a"></select>
<select multiple style="top: 100px"></select>
<select multiple class="m" style="top: 150px"></select>
<script>console.log('CHK', getComputedStyle(a).appearance, getComputedStyle(document.querySelector('select')).appearance, getComputedStyle(document.body).appearance);</script>
HTML
timeout 60 "$browser" --run --settle-ms=200 --width=300 --height=300 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1
if [ $? -eq 0 ] && grep -q 'CHK menulist-button auto none' "$work/page.out" && /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
pixels = open(sys.argv[1], 'rb').read()[-300 * 300 * 3:]
colors = [pixels[(y * 300 + 20) * 3:(y * 300 + 21) * 3].hex() for y in (20, 70, 120, 170)]
print(colors)
sys.exit(colors != ['ffffff', 'efefef', 'ffffff', 'ffffff'])
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
