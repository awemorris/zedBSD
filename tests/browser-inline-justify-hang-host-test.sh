#!/bin/sh
# Checks that text-align:justify expands preserved spaces before trailing
# hanging white space in white-space:pre-wrap across LTR, RTL, and vertical-rl.
# Last line: browser-inline-justify-hang-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-justify-hang-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-justify-hang.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-justify-hang-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>justify-hang</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
.j{width:50px;white-space:pre-wrap;text-align:justify}
</style>
<div id="j1" class="j">ab <span id="s1">cd</span>      ef</div>
<div id="j2" class="j">ab <span id="s2">cd</span> ef</div>
<div id="j3" class="j" style="width:70px">a  <span id="s3">b</span>   ccccccc</div>
<div id="j4" dir="rtl" class="j">ab <span id="s4">cd</span>      ef</div>
<div id="j5" style="writing-mode:vertical-rl;height:50px;white-space:pre-wrap;text-align:justify">ab <span id="s5">cd</span>      ef</div>
<script>
function endPos(id, pid, vertical) {
	var e = document.getElementById(id).getBoundingClientRect();
	var p = document.getElementById(pid).getBoundingClientRect();
	if (vertical)
		return Math.round((e.bottom - p.top) * 10) / 10;
	return Math.round((e.right - p.left) * 10) / 10;
}
addEventListener("load", function () {
	console.log("JUST " +
	    endPos("s1", "j1", false) + " " +
	    endPos("s2", "j2", false) + " " +
	    endPos("s3", "j3", false) + " " +
	    endPos("s4", "j4", false) + " " +
	    endPos("s5", "j5", true));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'JUST .*' "$work/out" > "$work/actual"
printf 'JUST 50 50 70 50 50\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-justify-hang-host-test: PASS"
	exit 0
fi
echo "browser-inline-justify-hang-host-test: FAIL"
exit 1
