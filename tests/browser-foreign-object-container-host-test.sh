#!/bin/sh
# Checks that an svg foreignObject is no size container, whatever its container-type and display, while the HTML in it is one.
# Last line: browser-foreign-object-container-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-foreign-object-container-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-foreign-object-container-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-foreign-object-container}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>foreignObject { display: block; width: 100px; height: 100px; container-type: size; } #in { container-type: inline-size; width: 60px; } p { color: rgb(0, 0, 0); }
@container (width = 100px) { p { color: rgb(255, 0, 0); } } @container (width = 60px) { p { color: rgb(0, 128, 0); } }</style>
<svg><foreignObject><p id="a">a</p><div id="in"><p id="b">b</p></div></foreignObject></svg>
<script>console.log('CHK', getComputedStyle(a).color, getComputedStyle(b).color);</script>
HTML
cat > "$work/want" <<'WANT'
CHK rgb(0, 0, 0) rgb(0, 128, 0)
WANT
timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/page.out" 2>&1
ran=$?
grep -o 'CHK .*' "$work/page.out" > "$work/got"
if [ "$ran" -eq 0 ] && diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
