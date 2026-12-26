#!/bin/sh
# Checks aspect-ratio: auto <ratio> under box-sizing: border-box (ratio
# applies to the content box, unlike bare <ratio> which applies to the border
# box), across block, float, flex, grid, and post-render dynamic mutation.
# Last line: browser-aspect-ratio-auto-border-box-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-aspect-ratio-auto-border-box-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-aspect-ratio-auto-border-box}
[ -x "$browser" ] || { echo "browser-aspect-ratio-auto-border-box-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>aspect-auto-border-box</title>
<style>body{margin:0}</style>
<div id="blk_auto" style="box-sizing:border-box;padding:10px;border:10px solid;width:100px;aspect-ratio:auto 2/1"></div>
<div style="height:100px"><div id="flt_auto" style="float:left;box-sizing:border-box;padding:10px 5px;border:10px solid;width:100px;aspect-ratio:auto 2/1"></div></div>
<div id="ctrl_bare" style="box-sizing:border-box;padding:10px;border:10px solid;width:100px;aspect-ratio:2/1"></div>
<div id="ctrl_cbox" style="box-sizing:content-box;padding:10px;border:10px solid;width:100px;aspect-ratio:auto 2/1"></div>
<div style="display:flex;align-items:flex-start"><div id="flx_auto" style="box-sizing:border-box;padding:10px;border:10px solid;width:100px;aspect-ratio:auto 2/1"></div></div>
<div style="display:grid;align-items:start"><div id="grd_auto" style="box-sizing:border-box;padding:10px;border:10px solid;width:100px;aspect-ratio:auto 2/1"></div></div>
<div id="dyn" style="box-sizing:border-box;padding:10px;border:10px solid;width:100px;aspect-ratio:2/1"></div>
<script>
function box(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.width) + 'x' + Math.round(r.height);
}
onload = function () {
	['blk_auto','flt_auto','ctrl_bare','ctrl_cbox','flx_auto','grd_auto'].forEach(function (id) {
		console.log('BOX ' + id + ' ' + box(id));
	});
	console.log('BOX dyn_before ' + box('dyn'));
	setTimeout(function () {
		document.getElementById('dyn').style.aspectRatio = 'auto 2 / 1';
		console.log('BOX dyn_after ' + box('dyn'));
	}, 50);
};
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=500 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'BOX .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
BOX blk_auto 100x70
BOX flt_auto 100x75
BOX ctrl_bare 100x50
BOX ctrl_cbox 140x90
BOX flx_auto 100x70
BOX grd_auto 100x70
BOX dyn_before 100x50
BOX dyn_after 100x70
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-aspect-ratio-auto-border-box-host-test: PASS"
	exit 0
fi
echo "browser-aspect-ratio-auto-border-box-host-test: FAIL"
exit 1
