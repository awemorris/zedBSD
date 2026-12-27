#!/bin/sh
# Checks that flex items with size containment (or content-visibility:hidden)
# and contain-intrinsic-size can shrink below their intrinsic size because
# size containment gives a zero automatic minimum size.
# Last line: browser-flex-contain-size-shrink-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-contain-size-shrink-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-flex-contain-size-shrink.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-flex-contain-size-shrink-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-contain-size-shrink</title>
<div style="display:flex;width:100px"><div id="i1" style="flex:1 1 auto;contain:size;contain-intrinsic-width:200px;height:20px"></div></div>
<div style="display:flex;width:100px"><div id="i2" style="flex:1 1 auto;contain:inline-size;contain-intrinsic-width:200px;height:20px"></div></div>
<div style="display:flex;flex-direction:column;height:80px;width:100px"><div id="i3" style="flex:1 1 auto;contain:size;contain-intrinsic-height:200px"></div></div>
<div style="display:flex;width:100px"><div id="i4" style="flex:1 1 auto;content-visibility:hidden;contain-intrinsic-width:200px;height:20px"></div></div>
<script>
addEventListener("load", function () {
	var w1 = Math.round(i1.getBoundingClientRect().width);
	var w2 = Math.round(i2.getBoundingClientRect().width);
	var h3 = Math.round(i3.getBoundingClientRect().height);
	var w4 = Math.round(i4.getBoundingClientRect().width);
	console.log("FCS " + w1 + " " + w2 + " " + h3 + " " + w4);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'FCS .*' "$work/out" > "$work/actual"
printf 'FCS 100 200 80 100\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-contain-size-shrink-host-test: PASS"
	exit 0
fi
echo "browser-flex-contain-size-shrink-host-test: FAIL"
exit 1
