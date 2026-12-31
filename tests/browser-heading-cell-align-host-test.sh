#!/bin/sh
# Checks the text-align of a th: centred with the initial alignment, and the
# alignment of its row when one is inherited.
# Last line: browser-heading-cell-align-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-heading-cell-align-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-heading-cell-align}
name=browser-heading-cell-align-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<div id="place"></div>
<script>
// The alignment of the block, of the table, of the cell, and the one computed.
const cases = [
  ["", "", "", "center"], ["start", "", "", "center"], ["left", "", "", "left"], ["right", "", "", "right"],
  ["end", "", "", "end"], ["justify", "", "", "justify"], ["-webkit-center", "", "", "center"],
  ["", "left", "", "left"], ["left", "start", "", "center"], ["right", "", "center", "center"],
  ["right", "", "initial", "start"], ["right", "", "revert", "right"], ["left", "", "unset", "left"]
];
for (const [block, table, cell, want] of cases) {
  place.innerHTML = `<div style="text-align:${block}"><table style="text-align:${table}"><tr><th style="text-align:${cell}">a</table></div>`;
  const got = getComputedStyle(place.querySelector("th")).textAlign;
  if (got !== want)
    console.log("WRONG", block, table, cell, got);
}
console.log("DONE");
</script>
HTML

# The page says whether each place is the wanted one.
timeout 30 "$browser" --run --settle-ms=300 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
failed=0
grep -q "DONE" "$work/log" || failed=1
grep -q "WRONG" "$work/log" && failed=1
grep -E "WRONG" "$work/log"
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
