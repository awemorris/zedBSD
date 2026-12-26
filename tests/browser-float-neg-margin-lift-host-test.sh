#!/bin/sh
# Checks that when a child block's top margin collapses with its own first
# child's negative margin and lifts the block above its estimated position,
# floats placed inside that block are shifted in the float context so later
# sibling floats align with the lifted position.
# Last line: browser-float-neg-margin-lift-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-float-neg-margin-lift-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-float-neg-margin-lift.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-float-neg-margin-lift-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>float-neg-margin-lift</title>
<style>
body{margin:0}
.w{position:relative;width:300px}
i{display:inline-block;width:20px;height:10px;vertical-align:top}
</style>
<div id="t1" class="w" style="padding-top:60px">
  <div style="border:1px solid;margin-top:1px">
    <div style="margin-top:-5px;height:0"><div style="margin-top:-8px"><i id="a1" style="float:left"></i></div></div>
    <i id="b1" style="float:left;height:30px"></i>
  </div>
</div>
<div id="t2" class="w" style="padding-top:60px">
  <div style="border:1px solid;margin-top:19px">
    <div style="margin-top:-11px;height:10px"><div style="margin-top:-18px"><i id="a2" style="float:left"></i></div></div>
    <i id="b2" style="float:left;height:30px"></i>
  </div>
</div>
<div id="t3" class="w" style="padding-top:60px">
  <div style="border:1px solid;margin-top:1px">
    <div style="margin-top:-8px;height:0"><div style="margin-top:-12px"><i id="a3" style="float:left"></i></div></div>
    <i id="b3" style="float:right;height:30px"></i>b
  </div>
</div>
<script>
function xy(tid, id) {
	var t = document.getElementById(tid).getBoundingClientRect();
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.x - t.x) + "," + Math.round(r.y - t.y);
}
addEventListener("load", function () {
	console.log("FLTLIFT " +
		"a1=" + xy("t1", "a1") + " b1=" + xy("t1", "b1") + " " +
		"a2=" + xy("t2", "a2") + " b2=" + xy("t2", "b2") + " " +
		"a3=" + xy("t3", "a3") + " b3=" + xy("t3", "b3"));
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'FLTLIFT .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FLTLIFT a1=1,54 b1=21,54 a2=1,62 b2=1,72 a3=1,50 b3=279,50
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-float-neg-margin-lift-host-test: PASS"
	exit 0
fi
echo "browser-float-neg-margin-lift-host-test: FAIL"
exit 1
