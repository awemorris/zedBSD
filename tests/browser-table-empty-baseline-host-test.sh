#!/bin/sh
# Checks the baseline of a table row whose cells have no line: the lowest of its cells' content boxes' bottoms, not the first cell's.
# Last line: browser-table-empty-baseline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-empty-baseline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-table-empty-baseline-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-table-empty-baseline}
mkdir -p "$work" || exit 1
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>.t { display: flex; position: relative; } table { border-spacing: 0; } td { padding: 5px; } .t > div { width: 10px; height: 10px; }</style>
<div class="t" style="align-items: first baseline"><div></div><table><tr><td style="border: solid 10px"><td style="border: solid 5px"><td style="border: solid 20px"></table></div>
<div class="t" style="align-items: last baseline"><div></div><table><tr><td><tr><td style="border: solid 10px"><td style="border: solid 5px"><td style="border: solid 20px"></table></div>
<div class="t" style="align-items: first baseline"><div></div><table><tr><td rowspan="2" style="border: solid 1px"><td style="border: solid 20px"><tr><td></table></div>
<script>document.querySelectorAll('.t > div').forEach((e, i) => console.log('CHK', i, e.offsetTop));</script>
HTML
cat > "$work/want" <<'WANT'
CHK 0 30
CHK 1 40
CHK 2 34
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
