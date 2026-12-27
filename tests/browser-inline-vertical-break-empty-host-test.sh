#!/bin/sh
# Checks that an empty inline box after a trailing forced line break in a
# vertical writing-mode block is placed at the start of the next empty line
# with zero width.
# Last line: browser-inline-vertical-break-empty-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-vertical-break-empty-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-vertical-break-empty.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-vertical-break-empty-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>vertical-break-empty</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="d1" style="writing-mode:vertical-rl;width:400px;height:200px">a<br><span id="e1"></span></div>
<div id="d2" style="writing-mode:vertical-lr;width:400px;height:200px">a<br><span id="e2"></span></div>
<script>
function rel(id, pid) {
	var r = document.getElementById(id).getBoundingClientRect();
	var p = document.getElementById(pid).getBoundingClientRect();
	return Math.round(r.x - p.x) + "," + Math.round(r.y - p.y) + "," + Math.round(r.width);
}
addEventListener("load", function () {
	console.log("VBRK " + rel("e1", "d1") + " " + rel("e2", "d2"));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'VBRK .*' "$work/out" > "$work/actual"
printf 'VBRK 380,0,0 20,0,0\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-vertical-break-empty-host-test: PASS"
	exit 0
fi
echo "browser-inline-vertical-break-empty-host-test: FAIL"
exit 1
