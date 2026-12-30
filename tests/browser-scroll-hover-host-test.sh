#!/bin/sh
# Checks that a wheel under a mouse that does not move takes the mouse to what the scroll brought under it
# (mouseover and :hover, with no mousemove), for the page's scroll and for a scroller in it.
# Last line: browser-scroll-hover-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-hover-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-scroll-hover-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-scroll-hover.XXXXXX") || exit 1
fi
failures=0

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>body { margin: 0; height: 4000px } #rows div { height: 40px } #box { position: absolute; left: 400px; top: 0; width: 200px; height: 300px; overflow-y: scroll } #box div { height: 40px } div:hover { outline-color: red }</style>
<div id="rows"></div>
<div id="box"></div>
<script>
var overs = [], moves = 0, i, row;
for (i = 0; i < 60; i++) {
	row = document.createElement("div"); row.id = "r" + i; row.textContent = "row " + i; rows.appendChild(row);
	row = document.createElement("div"); row.id = "b" + i; row.textContent = "box " + i; box.appendChild(row);
}
addEventListener("mouseover", function (e) { overs.push(e.target.id); });
addEventListener("mousemove", function () { moves++; });
/* What the mouse was over, how often it moved, and what :hover matches, once the wheel is over. */
addEventListener("wheel", function () {
	setTimeout(function () {
		var hovered = document.querySelector("#rows div:hover, #box div:hover");
		console.log("over " + overs.join() + " moves " + moves + " hover " + (hovered ? hovered.id : "none"));
	}, 1500);
});
</script>
HTML

# Runs the page with the steps of input and compares its last line: the case, the steps, the line.
check() {
	got=$(timeout 60 "$browser" --run --threads --settle-ms=4000 --width=800 --height=600 --steps="$2" "$work/test.html" 2>&1 | grep '^over ' | tail -n 1)
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1: $got (wanted $3)"
		failures=$((failures + 1))
	fi
}

check page 'move:10,100;wheel:10,100,400' 'over r2,r12 moves 1 hover r12'
check scroller 'move:450,100;wheel:450,100,200' 'over b2,b7 moves 1 hover b7'
check held 'move:10,100;down:10,100;wheel:10,100,400' 'over r2 moves 1 hover r2'

if [ "$failures" -ne 0 ]; then
	echo "browser-scroll-hover-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-scroll-hover-host-test: PASS"
