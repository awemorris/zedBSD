#!/bin/sh
# Checks what is inside a box whose height comes from its aspect-ratio: the
# height is definite for percentages, and a flex or grid container of that
# height shares it out among its items, unless its content is taller.
# Last line: browser-aspect-ratio-inside-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-aspect-ratio-inside-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-aspect-ratio-inside}
name=browser-aspect-ratio-inside-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>* { box-sizing: border-box } body { margin: 0 } section { aspect-ratio: 2; width: 200px } b, i, u { display: block } b { height: 100% } i { height: 50% } u { width: 30px; height: 30px } img { display: block; width: 100%; height: 100%; object-fit: cover }</style>
<div id="place"></div>
<script>
const picture = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='160' height='90'/%3E";
const tall = '<u style="height:150px"></u>';
// The style of the box, its content, and the wanted height with the top and the height of each thing in it.
const cases = [
  ["", "<b></b>", "100 0+100"],
  ["", `<img src="${picture}">`, "100 0+100"],
  ["", `<b><img src="${picture}"></b>`, "100 0+100 0+100"],
  ["padding:10px;border:1px solid", "<b></b>", "100 11+78"],
  ["", `<i></i>${tall}`, "200 0+50 50+150"],
  ["max-height:60px", "<b></b>", "60 0+60"],
  ["", '<b style="height:auto;min-height:100%"></b>', "100 0+100"],
  ["display:flex;align-items:center", "<u></u>", "100 35+30"],
  ["display:flex;align-items:center", tall, "150 0+150"],
  ["display:flex", "<p style='margin:0;flex:1'></p><u></u>", "100 0+100 0+30"],
  ["display:flex;flex-direction:column;justify-content:space-between", "<u></u><u></u>", "100 0+30 70+30"],
  ["display:flex;flex-direction:column", `<u></u>${tall}`, "180 0+30 30+150"],
  ["display:grid;place-items:center", "<u></u>", "100 35+30"],
  ["display:inline-grid;place-content:center", "<u></u>", "100 35+30"],
  ["display:grid;place-items:center", tall, "150 0+150"],
  ["display:grid;grid-template-rows:auto 1fr", "<u></u><p style='margin:0'></p>", "100 0+30 30+70"],
  ["display:grid", "<b></b>", "100 0+100"]
];
let index = 0;
for (const [style, content, want] of cases) {
  // As an item of a column, content taller than the ratio's height makes the box taller before its percentages are taken.
  const wraps = /img|<i>/.test(content) ? [""] : ["", "display:flex;flex-direction:column;align-items:flex-start"];
  for (const wrap of wraps) {
    place.innerHTML = `<div style="${wrap}"><section style="${style}">${content}</section></div>`;
    const box = place.querySelector("section");
    const top = box.getBoundingClientRect().top;
    const got = [box.offsetHeight, ...[...box.querySelectorAll("*")].map(e => { const r = e.getBoundingClientRect(); return Math.round(r.top - top) + "+" + Math.round(r.height); })].join(" ");
    if (got !== want)
      console.log("WRONG", index, wrap ? "in a column" : "", style, got);
  }
  index++;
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
