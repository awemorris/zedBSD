#!/bin/sh
# Checks the cells whose lines run down in a table of horizontal rows: their lines are as long as the row is high, and
# vertical-align moves their content across the cell; and a column narrower than such a cell's paragraphs side by side grows to them.
# Last line: browser-table-vertical-cells-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-vertical-cells-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-table-vertical-cells.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-table-vertical-cells-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>cells</title>
<style>
body{margin:0;font:20px/20px sans-serif}
table{border-spacing:0;margin-bottom:10px}
td{padding:0}
.v{writing-mode:vertical-rl}
.l{writing-mode:vertical-lr}
i{display:inline-block;width:20px;height:20px}
div{width:20px;height:20px}
p{margin:10px}
b{display:inline-block;width:20px;height:20px}
</style>
<table><tr><td style="width:10px;height:100px"><td class=v style="text-align:center"><i></i><td class=v style="text-align:right"><i></i>
<td class=v style="width:80px"><i></i><td class=v style="width:80px;vertical-align:top"><i></i><td class=v style="width:80px;vertical-align:bottom"><i></i>
<td class=l style="width:80px;vertical-align:bottom"><i></i><td class=v style="width:80px"><div></div><div></div>
<td class=l style="width:80px;vertical-align:middle"><div></div></table>
<table><tr><td class=v style="height:40px"><i></i><i></i><i></i><td><div></div></table>
<table><tr><td class=v id=narrow style="width:30px"><p><b></b><p><b></b><p><b></b></table>
<script>
let out = "CELLS";
for (const e of document.querySelectorAll("i,div")) {
	const b = e.getBoundingClientRect(), c = e.closest("td").getBoundingClientRect();
	out += " " + Math.round(b.left - c.left) + "," + Math.round(b.top - c.top);
}
console.log(out + " " + document.querySelectorAll("table")[1].offsetHeight + " " + narrow.offsetWidth);
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'CELLS .*' "$work/out" > "$work/actual"
printf 'CELLS 0,40 0,80 30,0 60,0 0,0 60,0 40,0 20,0 30,0 20,0 20,20 0,0 0,10 40 100\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-table-vertical-cells-host-test: PASS"
	exit 0
fi
echo "browser-table-vertical-cells-host-test: FAIL"
exit 1
