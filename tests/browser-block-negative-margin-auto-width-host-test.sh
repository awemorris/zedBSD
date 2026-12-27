#!/bin/sh
# Checks that an extreme negative horizontal margin on an auto-width block
# saturates at the layout coordinate maximum rather than overflowing 32-bit
# signed arithmetic and collapsing to zero.
# Last line: browser-block-negative-margin-auto-width-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-block-negative-margin-auto-width-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-block-negative-margin-auto-width.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-block-negative-margin-auto-width-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>neg-margin-auto-width</title>
<style>body{margin:0}</style>
<div id="d1" style="margin-left:-1e38px">x</div>
<div id="d2" style="margin-right:-1e38px">y</div>
<div id="d3" dir="rtl" style="margin-right:-1e38px">z</div>
<script>
addEventListener("load", function () {
	console.log("NEG " + d1.offsetWidth + " " + d2.offsetWidth + " " + d3.offsetWidth);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'NEG .*' "$work/out" > "$work/actual"
printf 'NEG 33554432 33554432 33554432\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-block-negative-margin-auto-width-host-test: PASS"
	exit 0
fi
echo "browser-block-negative-margin-auto-width-host-test: FAIL"
exit 1
