#!/bin/sh
# Checks which legend is drawn on the border of a fieldset: one left in the
# flow, a block whatever its display is; not one with a float, which is an item
# of a flex or grid fieldset.
# Last line: browser-fieldset-legend-float-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fieldset-legend-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fieldset-legend-float}
name=browser-fieldset-legend-float-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0 } fieldset { width: 400px; margin: 0; padding: 30px; border: 2px solid } legend, b { height: 20px; width: 50px; padding: 0 }</style>
<div id="place"></div>
<script>
// The display of the fieldset, the style of the legend, and where the legend and the box after it are.
const cases = [
  ["block", "", "32,0 32,50"], ["block", "display:inline", "32,0 32,50"], ["block", "display:inline-block", "32,0 32,50"],
  ["flex", "", "32,0 32,50"], ["flex", "display:inline", "32,0 32,50"], ["flex", "float:left", "32,32 82,32"],
  ["flex", "float:right", "32,32 82,32"], ["inline-flex", "float:left", "32,32 82,32"], ["grid", "float:left", "32,32 32,52"],
  ["block", "float:left", "32,32 82,32"]
];
for (const [display, legend, want] of cases) {
  place.innerHTML = `<fieldset style="display:${display}"><legend style="${legend}"></legend><b style="display:${legend === "float:left" ? "inline-block" : "block"}"></b></fieldset>`;
  const outer = place.firstChild.getBoundingClientRect();
  const got = [...place.firstChild.children].map(e => { const r = e.getBoundingClientRect(); return Math.round(r.x - outer.x) + "," + Math.round(r.y - outer.y); }).join(" ");
  if (got !== want)
    console.log("WRONG", display, legend, got);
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
