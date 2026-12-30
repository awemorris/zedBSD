#!/bin/sh
# Checks the box of a marquee: as wide as its container unless its width says
# another, its other attributes, and its text on one line unless it goes up or
# down.
# Last line: browser-marquee-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-marquee-box-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-marquee-box}
name=browser-marquee-box-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body{margin:0}</style>
<div id="place" style="width:500px"></div>
<script>
// The attributes, and the width, the height (0 for any), the background, the margin, the white-space and the alignment.
const none = "rgba(0, 0, 0, 0)";
const cases = [
  ["", 500, 0, none, "0px", "nowrap"], ["width=300 height=50", 300, 50, none, "0px", "nowrap"],
  ["width=50%", 250, 0, none, "0px", "nowrap"], ["bgcolor=yellow hspace=5 vspace=6", 490, 0, "rgb(255, 255, 0)", "6px 5px", "nowrap"],
  ["direction=up height=60", 500, 60, none, "0px", "normal"], ["direction=DOWN", 500, 0, none, "0px", "normal"],
  ["direction=right align=middle", 500, 0, none, "0px", "nowrap"], ["style=width:120px;white-space:normal", 120, 0, none, "0px", "normal"]
];
for (const [attributes, width, height, background, margin, space] of cases) {
  place.innerHTML = `<marquee ${attributes}>text</marquee>`;
  const box = place.firstChild, style = getComputedStyle(box);
  if (box.offsetWidth !== width || (height !== 0 && box.offsetHeight !== height) || style.backgroundColor !== background ||
      style.margin !== margin || style.whiteSpace !== space || style.textAlign !== "start")
    console.log("WRONG", attributes, box.offsetWidth, box.offsetHeight, style.backgroundColor, style.margin, style.whiteSpace, style.textAlign);
}
// The width of its content where the container has none.
place.innerHTML = '<div style="float:left"><marquee><i style="display:inline-block;width:70px"></i></marquee></div>';
if (place.querySelector("marquee").offsetWidth !== 70)
  console.log("WRONG float", place.querySelector("marquee").offsetWidth);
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
