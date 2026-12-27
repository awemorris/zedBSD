#!/bin/sh
# Checks that a border-box flex item whose padding and border exceed its
# definite flex-basis or preferred main size clamps its content base to zero
# instead of falling back to content measurement.
# Last line: browser-flex-border-box-basis-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-border-box-basis-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-flex-border-box-basis.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-flex-border-box-basis-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-border-box-basis</title>
<style>
body{margin:0}
i{display:inline-block;width:20px;height:10px;vertical-align:top}
</style>
<div style="display:flex;width:200px">
  <div id="a" style="box-sizing:border-box;flex:0 1 0;padding:16px 42px;border:3px solid;width:80px"><i></i></div>
</div>
<div style="display:flex;width:188px">
  <div id="b" style="box-sizing:border-box;flex:0 2 auto;padding:4px 22px;border:2px solid;width:20px"><i></i></div>
</div>
<div style="display:flex;width:218px">
  <div id="c" style="box-sizing:border-box;flex:0 0 30%;padding:4px 43px;border:1px solid;width:20px"><i></i></div>
</div>
<div style="display:flex;width:212px">
  <div id="d1" style="box-sizing:border-box;flex:1 0 50px;padding:4px 22px;border:0px solid;width:80px"><i></i><i></i></div>
  <div id="d2" style="box-sizing:border-box;flex:1 0 50px;padding:12px 46px;border:0px solid;width:auto"><i></i><i></i></div>
</div>
<div style="display:flex;flex-direction:column;width:100px;height:200px">
  <div id="e" style="box-sizing:border-box;flex:0 1 0;padding:30px 4px;border:2px solid;height:20px"><i></i></div>
</div>
<script>
addEventListener("load", function () {
	var a = Math.round(document.getElementById("a").getBoundingClientRect().width);
	var b = Math.round(document.getElementById("b").getBoundingClientRect().width);
	var c = Math.round(document.getElementById("c").getBoundingClientRect().width);
	var d1 = Math.round(document.getElementById("d1").getBoundingClientRect().width);
	var d2 = Math.round(document.getElementById("d2").getBoundingClientRect().width);
	var e = Math.round(document.getElementById("e").getBoundingClientRect().height);
	console.log("FXBB a=" + a + " b=" + b + " c=" + c + " d1=" + d1 + " d2=" + d2 + " e=" + e);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'FXBB .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
FXBB a=90 b=48 c=88 d1=85 d2=127 e=64
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-border-box-basis-host-test: PASS"
	exit 0
fi
echo "browser-flex-border-box-basis-host-test: FAIL"
exit 1
