#!/bin/sh
# Checks that a vertical writing-mode grid item with aspect-ratio and
# align-self:stretch transfers its stretched block height through the ratio
# to its inline width instead of stretching both axes.
# Last line: browser-grid-ratio-vertical-stretch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-ratio-vertical-stretch-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-grid-ratio-vertical-stretch.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-grid-ratio-vertical-stretch-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-ratio-vertical-stretch</title>
<div style="display:grid;grid-template-columns:200px;grid-template-rows:130px">
  <div id="i1" style="writing-mode:vertical-rl;aspect-ratio:1/1;align-self:stretch"></div>
</div>
<div style="display:grid;grid-template-columns:200px;grid-template-rows:100px">
  <div id="i2" style="writing-mode:vertical-lr;aspect-ratio:3/2;align-self:stretch"></div>
</div>
<div style="display:grid;grid-template-columns:200px;grid-template-rows:100px">
  <div id="i3" style="writing-mode:vertical-rl;aspect-ratio:1/1;align-self:stretch;justify-self:end"></div>
</div>
<script>
function sz(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.width) + "x" + Math.round(r.height);
}
addEventListener("load", function () {
	console.log("VGRID " + sz("i1") + " " + sz("i2") + " " + sz("i3"));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'VGRID .*' "$work/out" > "$work/actual"
printf 'VGRID 130x130 150x100 100x100\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-ratio-vertical-stretch-host-test: PASS"
	exit 0
fi
echo "browser-grid-ratio-vertical-stretch-host-test: FAIL"
exit 1
