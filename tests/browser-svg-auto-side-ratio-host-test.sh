#!/bin/sh
# Checks that an svg whose width or height a style makes auto takes that side from the other through its ratio,
# not from its attribute (the attributes are only the lowest styles, and the svg's natural size).
# Last line: browser-svg-auto-side-ratio-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-auto-side-ratio-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-svg-auto-side-ratio.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-svg-auto-side-ratio-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>* { margin: 0 } .row { width: 400px; clear: both } .flex { display: flex } .float { float: left; width: auto }</style>
<div id="all"></div>
<script>
/* The svg's attributes, its style, and the size it takes in a block, a flex container and a float of its own. */
var cases = [
	['width="1525" height="192" viewBox="0 0 1525 192"', "width: auto; height: 24px", "190.6 24"],
	['width="300" height="60" viewBox="0 0 300 60"', "width: 100px; height: auto", "100 20"],
	['width="300" height="60" viewBox="0 0 100 60"', "width: 100px; height: auto", "100 20"],
	['width="300" height="60"', "width: auto; height: 24px", "120 24"],
	['width="300" height="60" viewBox="0 0 300 60"', "width: auto; height: auto", "300 60"],
	['width="300" height="60" viewBox="0 0 300 60"', "width: auto; height: auto; max-height: 30px", "150 30"],
	['width="300" height="60" viewBox="0 0 300 60"', "", "300 60"]
];
var kinds = ["", "flex", "float"];
cases.forEach(function (item) {
	kinds.forEach(function (kind) {
		var row = document.createElement("div"), box, got;
		row.className = "row " + kind;
		row.innerHTML = '<svg ' + item[0] + ' style="' + item[1] + '"></svg>';
		all.appendChild(row);
		box = row.firstChild.getBoundingClientRect();
		got = Math.round(box.width * 10) / 10 + " " + Math.round(box.height * 10) / 10;
		console.log((got === item[2] ? "PASS " : "FAIL ") + item[0].replace(/"/g, "") + " {" + item[1] + "} " + (kind || "block") + ": " + got + (got === item[2] ? "" : " (wanted " + item[2] + ")"));
	});
});
console.log("done");
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
