#!/bin/sh
# Checks that the animation frames of a page shown by --run --threads come at
# the pace of a display (60 a second), whether or not each changes the page.
# Last line: browser-frame-pace-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-pace-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-pace}
name=browser-frame-pace-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/change.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Frames</title>
<div id="box" style="width:100px;height:100px;background:red"></div>
<script>
var count = 0;
var box = document.getElementById('box');
function frame() {
	count++;
	box.style.marginLeft = (count % 200) + 'px';
	requestAnimationFrame(frame);
}
requestAnimationFrame(frame);
setTimeout(function () { console.log('frames ' + count); }, 2000);
</script>
HTML
sed 's/box.style.marginLeft/window.unused/' "$work/change.html" > "$work/still.html"

# Two seconds are 120 frames; a busy host may drop some, and none may come faster than the display.
failed=0
for page in change still; do
	timeout 60 "$browser" --run --threads --settle-ms=2500 "$work/$page.html" > "$work/$page.out" 2>&1
	frames=$(sed -n 's/^frames //p' "$work/$page.out")
	echo "$page: ${frames:-none} frames"
	if [ -z "$frames" ] || [ "$frames" -lt 30 ] || [ "$frames" -gt 135 ]; then
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
