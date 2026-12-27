#!/bin/sh
# Checks UAX #9 rule W5 European number terminators (including plus-minus,
# minus sign, and Arabic percent) adjacent to European numbers in RTL text,
# both within a single text run and across inline element boundaries.
# Last line: browser-inline-bidi-et-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inline-bidi-et-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-inline-bidi-et.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-inline-bidi-et-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>bidi-et</title>
<style>
@font-face{font-family:M;src:url(/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf)}
body{margin:0;font:16px/20px M}
</style>
<div dir="rtl">אב <span id="pm">±</span><span id="n1">5</span> גד</div>
<div dir="rtl">אב <span id="mn">−</span><span id="n2">5</span> גד</div>
<div dir="rtl">אב <span id="n3">5</span><span id="ap">٪</span> גד</div>
<script>
addEventListener("load", function () {
	var ok1 = pm.getBoundingClientRect().x < n1.getBoundingClientRect().x;
	var ok2 = mn.getBoundingClientRect().x < n2.getBoundingClientRect().x;
	var ok3 = n3.getBoundingClientRect().x < ap.getBoundingClientRect().x;
	console.log("ET " + ok1 + " " + ok2 + " " + ok3);
});
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=400 "$work/page.html" > "$work/out" 2>&1
grep -o 'ET .*' "$work/out" > "$work/actual"
printf 'ET true true true\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-inline-bidi-et-host-test: PASS"
	exit 0
fi
echo "browser-inline-bidi-et-host-test: FAIL"
exit 1
