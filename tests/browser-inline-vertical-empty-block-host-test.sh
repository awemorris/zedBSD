#!/bin/sh
# Checks that an empty inline box in a vertical writing-mode block with no
# lines is placed at the block-start and inline-start corner.
# Last line: browser-inline-vertical-empty-block-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-vertical-empty-block-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-vertical-empty-block.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-vertical-empty-block-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>vertical-empty-block</title>
<style>body{margin:0}</style>
<div id="d1" style="writing-mode:vertical-rl;width:400px;height:100px"><span id="s1"></span></div>
<div id="d2" style="writing-mode:vertical-lr;width:400px;height:100px"><span id="s2"></span></div>
<div id="d3" dir="rtl" style="writing-mode:vertical-rl;width:400px;height:100px"><span id="s3"></span></div>
<script>
function rel(id, pid) {
	var r = document.getElementById(id).getBoundingClientRect();
	var p = document.getElementById(pid).getBoundingClientRect();
	return Math.round(r.x - p.x) + "," + Math.round(r.y - p.y);
}
addEventListener("load", function () {
	console.log("VEMP " + rel("s1", "d1") + " " + rel("s2", "d2") + " " + rel("s3", "d3"));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'VEMP .*' "$work/out" > "$work/actual"
printf 'VEMP 400,0 0,0 400,100\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-vertical-empty-block-host-test: PASS"
	exit 0
fi
echo "browser-inline-vertical-empty-block-host-test: FAIL"
exit 1
