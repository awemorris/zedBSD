#!/bin/sh
# Checks that an empty inline box preceding a start edge (padding-left/right)
# of an inline box whose direction differs from its bidi run level stays at
# the logical boundary between runs rather than jumping to the opposite side.
# Last line: browser-inline-bidi-empty-before-edge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-bidi-empty-before-edge-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-bidi-empty-before-edge.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-bidi-empty-before-edge-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>bidi-empty-before-edge</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div dir="ltr">aa <span id="p1">אב</span><span id="e1"></span><b id="b1" style="padding-left:20px">גד</b> cc</div>
<div dir="rtl">אב <span id="p2">aa</span><span id="e2"></span><b id="b2" style="padding-right:20px">bb</b> גד</div>
<script>
addEventListener("load", function () {
	var ok1 = Math.abs(e1.getBoundingClientRect().x - p1.getBoundingClientRect().left) < 1.5;
	var ok2 = Math.abs(e2.getBoundingClientRect().x - p2.getBoundingClientRect().right) < 1.5;
	console.log("BEDGE " + ok1 + " " + ok2);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'BEDGE .*' "$work/out" > "$work/actual"
printf 'BEDGE true true\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-bidi-empty-before-edge-host-test: PASS"
	exit 0
fi
echo "browser-inline-bidi-empty-before-edge-host-test: FAIL"
exit 1
