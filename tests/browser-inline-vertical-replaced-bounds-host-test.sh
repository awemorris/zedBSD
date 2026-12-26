#!/bin/sh
# Checks that inline replaced elements (canvas, img, text input) inside a
# vertical writing-mode block report their own border-box dimensions without
# margins or full line width, and that vertical text inputs orient vertically.
# Last line: browser-inline-vertical-replaced-bounds-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-vertical-replaced-bounds-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-vertical-replaced-bounds.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-vertical-replaced-bounds-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>vertical-replaced-bounds</title>
<div style="writing-mode:vertical-rl;width:200px;height:200px">
  <canvas id="cv" width="30" height="20" style="margin:10px"></canvas>
  <input id="inp" type="text" style="margin:10px">
</div>
<script>
addEventListener("load", function () {
	var rc = cv.getBoundingClientRect();
	var ri = inp.getBoundingClientRect();
	var ok1 = Math.round(rc.width) === 30 && Math.round(rc.height) === 20;
	var ok2 = ri.height > ri.width && ri.width < 40;
	console.log("VREP " + ok1 + " " + ok2 + " cv=" + Math.round(rc.width) + "x" + Math.round(rc.height) + " inp=" + Math.round(ri.width) + "x" + Math.round(ri.height));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'VREP true true' "$work/out" > "$work/actual"
printf 'VREP true true\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-vertical-replaced-bounds-host-test: PASS"
	exit 0
fi
cat "$work/out"
echo "browser-inline-vertical-replaced-bounds-host-test: FAIL"
exit 1
