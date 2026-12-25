#!/bin/sh
# Checks scrollHeight includes trailing empty lines from preserved newlines and
# <br> elements of the box that scrolls (also a contenteditable one), not those of
# a child or of a box that does not scroll,
# while a single trailing <br>/newline or empty block adds no extra height.
# Last line: browser-scroll-height-empty-lines-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-height-empty-lines-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-height-empty-lines}
[ -x "$browser" ] || { echo "browser-scroll-height-empty-lines-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>scroll-empty-lines</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div id="pre" style="width:100px;height:60px;overflow:auto;white-space:pre-wrap">a




</div>
<div id="br" style="width:100px;height:60px;overflow:auto">a<br><br><br><br><br></div>
<div id="br_ce" contenteditable style="width:100px;height:20px;overflow:auto">a<br><br></div>
<div id="vis" style="width:100px;height:60px;overflow:auto"><div style="height:20px;overflow:visible">a<br><br><br><br><br></div></div>
<div id="noscroll" style="width:100px;height:20px;white-space:pre-wrap">a<br><br><br></div>
<div id="pre1" style="width:100px;height:20px;overflow:auto;white-space:pre">a
</div>
<div id="br1" style="width:100px;height:20px;overflow:auto">a<br></div>
<div id="empty" style="width:100px;height:60px;overflow:auto"></div>
<div id="dyn" style="width:100px;height:60px;overflow:auto">a<br><br></div>
<script>
function sh(id) { return document.getElementById(id).scrollHeight; }
document.fonts.load('16px M').then(function () {
	setTimeout(function () {
		['pre','br','br_ce','vis','noscroll','pre1','br1','empty'].forEach(function (id) {
			console.log('SH ' + id + ' ' + sh(id));
		});
		console.log('SH dyn_before ' + sh('dyn'));
		document.getElementById('dyn').innerHTML = 'a<br><br><br><br><br>';
		console.log('SH dyn_after ' + sh('dyn'));
	}, 100);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=500 --width=400 --height=600 "$work/page.html" > "$work/out" 2>&1
grep -o 'SH .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SH pre 100
SH br 100
SH br_ce 40
SH vis 60
SH noscroll 20
SH pre1 20
SH br1 20
SH empty 60
SH dyn_before 60
SH dyn_after 100
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-scroll-height-empty-lines-host-test: PASS"
	exit 0
fi
echo "browser-scroll-height-empty-lines-host-test: FAIL"
exit 1
