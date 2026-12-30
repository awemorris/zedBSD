#!/bin/sh
# Checks which tables of table-layout: fixed take the fixed layout: those with a
# width of their own, not one that is as wide as its content or its container.
# Last line: browser-table-fixed-auto-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-fixed-auto-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-fixed-auto-width}
name=browser-table-fixed-auto-width-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body{margin:0}table{table-layout:fixed;border-spacing:0}td{padding:0}i{display:inline-block;height:10px}</style>
<div id="place"></div>
<script>
// The style of the container and of the table, and whether its two columns are as wide.
const cases = [
  ["", "", false], ["", "width:300px", true], ["", "width:50%", true], ["", "width:max-content", false], ["", "min-width:400px", false],
  ["display:flex", "", false], ["display:flex", "flex:1", false], ["display:flex", "width:300px;flex:none", true],
  ["display:flex", "width:100%", true], ["display:flex;flex-direction:column", "", false], ["display:grid", "", false],
  ["display:grid", "width:300px", true], ["", "float:left", false], ["", "float:left;width:300px", true],
  ["", "display:inline-table", false], ["position:relative", "position:absolute;left:0;right:0", false]
];
for (const [outer, own, equal] of cases) {
  place.innerHTML = `<div style="width:600px;${outer}"><table style="${own}"><tr><td><i style="width:10px"></i><td><i style="width:100px"></i></table></div>`;
  const cells = place.querySelectorAll("td");
  if ((Math.abs(cells[0].offsetWidth - cells[1].offsetWidth) < 2) !== equal)
    console.log("WRONG", outer, own, cells[0].offsetWidth, cells[1].offsetWidth);
}
// A width given later.
const table = place.querySelector("table");
table.style.cssText = "width:300px";
if (place.querySelector("td").offsetWidth !== 150)
  console.log("WRONG later", place.querySelector("td").offsetWidth);
table.style.cssText = "float:left";
if (place.querySelector("td").offsetWidth !== 10)
  console.log("WRONG taken", place.querySelector("td").offsetWidth);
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
