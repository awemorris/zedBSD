#!/bin/sh
# Checks the narrowest width of a box that holds a replaced element of a
# percentage width (position_measured_width of layout/position.c) on the
# Linux host: the percentage is of nothing there, so a flex item with a wide
# <svg> of width 100% shrinks into its container as the inline one does.
# Last line: browser-replaced-min-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-replaced-min-width-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-replaced-min-width}
[ -x "$browser" ] || { echo "browser-replaced-min-width-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The page: rows of 12 pixels with an item of 24, and boxes as narrow as their content.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>narrow</title>
<style>.row{display:flex;width:12px;height:12px}.item{width:24px;height:24px}.fill{display:block;width:100%;height:100%}.min{width:min-content}</style>
<div class="row"><div class="item" id="svg"><svg class="fill" width="24" height="24" viewBox="0 0 24 24"></svg></div></div>
<div class="row"><div class="item" id="canvas"><canvas class="fill" width="24" height="24"></canvas></div></div>
<div class="row"><div class="item" id="inline"><svg style="width:100%" width="24" height="24" viewBox="0 0 24 24"></svg></div></div>
<div class="row"><div class="item" id="fixed"><svg style="display:block" width="24" height="24" viewBox="0 0 24 24"></svg></div></div>
<div class="min" id="min"><svg style="display:block;width:100%" width="24" height="24"></svg></div>
<div class="min" id="least"><canvas style="display:block;width:50%;min-width:6px" width="24" height="24"></canvas></div>
<script>
onload = function () {
	['svg', 'canvas', 'inline', 'fixed', 'min', 'least'].forEach(function (id) {
		console.log('WIDTH ' + id + ' ' + document.getElementById(id).getBoundingClientRect().width);
	});
};
</script>
PAGE

# The widths, against the ones the page must have.
timeout 60 "$browser" --run --width=500 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'WIDTH .*' "$work/out" > "$work/widths"
printf 'WIDTH %s\n' 'svg 12' 'canvas 12' 'inline 12' 'fixed 24' 'min 0' 'least 6' > "$work/expected"
if diff "$work/expected" "$work/widths"; then
	echo "browser-replaced-min-width-host-test: PASS"
	exit 0
fi
echo "browser-replaced-min-width-host-test: FAIL"
exit 1
