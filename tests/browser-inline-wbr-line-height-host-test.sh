#!/bin/sh
# Checks that a line containing only a word-break opportunity element (wbr)
# receives its strut line height in LTR, RTL, and vertical writing modes.
# Last line: browser-inline-wbr-line-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-wbr-line-height-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-wbr-line-height.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-wbr-line-height-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>wbr-line-height</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="w1"><wbr></div>
<div id="w2"><span><wbr></span></div>
<div id="w3"><wbr><wbr></div>
<div id="w4"><span></span></div>
<div id="w5">a<br><wbr></div>
<div id="w6"><wbr><br></div>
<div id="w7"><span style="font-size:40px;line-height:50px"><wbr></span></div>
<div id="w8" style="writing-mode:vertical-rl;height:100px"><wbr></div>
<div id="w9" style="writing-mode:vertical-rl;height:100px"><span><wbr></span></div>
<div id="w10" dir="rtl"><wbr></div>
<script>
function r(id) {
	var e = document.getElementById(id).getBoundingClientRect();
	return Math.round(e.width) + "x" + Math.round(e.height);
}
addEventListener("load", function () {
	var out = [];
	for (var i = 1; i <= 10; i++)
		out.push("w" + i + "=" + r("w" + i));
	console.log("WBR " + out.join(" "));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'WBR .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
WBR w1=800x20 w2=800x20 w3=800x20 w4=800x0 w5=800x40 w6=800x20 w7=800x50 w8=20x100 w9=20x100 w10=800x20
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-wbr-line-height-host-test: PASS"
	exit 0
fi
echo "browser-inline-wbr-line-height-host-test: FAIL"
exit 1
