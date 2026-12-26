#!/bin/sh
# Checks that out-of-flow children inside a fieldset with a rendered legend
# are offset below the legend overhang in both grid and block layouts.
# Last line: browser-fieldset-grid-abspos-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fieldset-grid-abspos-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-fieldset-grid-abspos.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-fieldset-grid-abspos-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>fieldset-grid-abspos</title>
<body style="margin:0">
<fieldset id="fg" style="display:grid;position:relative;grid-template-columns:100px;grid-template-rows:100px;padding:10px;border:2px solid;margin:0">
  <legend style="height:20px;padding:0">L</legend>
  <div id="g1" style="position:absolute;grid-column:1;grid-row:1;top:0;left:0;width:20px;height:20px"></div>
  <div id="g2" style="position:absolute;grid-column:1;grid-row:1/2;bottom:0;left:0;width:20px;height:20px"></div>
  <div id="g3" style="position:absolute;grid-column:1;top:0;left:0;width:20px;height:20px"></div>
  <div id="g4" style="position:absolute;top:0;left:0;width:20px;height:20px"></div>
  <div id="g5" style="position:absolute;width:20px;height:20px"></div>
  <div style="grid-column:1;grid-row:1"><div id="g6" style="position:absolute;grid-column:1;grid-row:1;top:0;left:0;width:20px;height:20px"></div></div>
</fieldset>
<fieldset id="fb" style="position:relative;padding:10px;border:2px solid;margin:0;height:100px">
  <legend style="height:20px;padding:0">L</legend>
  <div id="b1" style="position:absolute;top:0;left:0;width:20px;height:20px"></div>
  <div id="b2" style="position:absolute;bottom:0;left:0;width:20px;height:20px"></div>
</fieldset>
<script>
function rel(pid, id) {
	var p = document.getElementById(pid).getBoundingClientRect();
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.x - p.x) + "," + Math.round(r.y - p.y);
}
addEventListener("load", function () {
	var out = [];
	["g1", "g2", "g3", "g4", "g5", "g6"].forEach(function (id) {
		out.push(id + "=" + rel("fg", id));
	});
	["b1", "b2"].forEach(function (id) {
		out.push(id + "=" + rel("fb", id));
	});
	console.log("FSABS " + out.join(" "));
});
</script>
</body>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'FSABS .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FSABS g1=12,30 g2=12,110 g3=12,20 g4=2,20 g5=2,20 g6=12,30 b1=2,20 b2=2,102
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-fieldset-grid-abspos-host-test: PASS"
	exit 0
fi
echo "browser-fieldset-grid-abspos-host-test: FAIL"
exit 1
