#!/bin/sh
# Checks the columns an automatic repeat makes in a grid container whose width its aspect-ratio makes from its height or its minimum height.
# Last line: browser-grid-ratio-repeat-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-ratio-repeat-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-grid-ratio-repeat-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-grid-ratio-repeat}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>div { display: inline-grid; aspect-ratio: 1/1; grid-template-columns: repeat(auto-fill, 50px); }</style>
<div style="min-height: 60px"></div><div style="height: 110px"></div><div style="height: 110px; max-width: 70px"></div>
<div style="height: 110px; padding: 7px; box-sizing: border-box; aspect-ratio: 3/2"></div><div style="float: left; height: 110px"></div>
<script>for (const e of document.querySelectorAll('div')) console.log('CHK', e.offsetWidth, e.offsetHeight, getComputedStyle(e).gridTemplateColumns);</script>
HTML
cat > "$work/want" <<'WANT'
CHK 100 100 50px 50px
CHK 110 110 50px 50px
CHK 70 110 50px
CHK 165 110 50px 50px 50px
CHK 110 110 50px 50px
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
