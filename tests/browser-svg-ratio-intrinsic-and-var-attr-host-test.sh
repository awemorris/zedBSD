#!/bin/sh
# Checks aspect-ratio-only <svg> sizing in min-content/max-content and definite
# containers, plus unresolved var() length attributes versus invalid tokens.
# Last line: browser-svg-ratio-intrinsic-and-var-attr-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-ratio-intrinsic-and-var-attr-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-ratio-intrinsic-and-var-attr.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-ratio-var-attr</title>
<style>body{margin:0}svg{display:block}</style>
<div id="s1" style="width:min-content"><svg style="aspect-ratio:2"></svg></div>
<div id="s2" style="width:min-content"><svg width="50" style="aspect-ratio:2"></svg></div>
<div id="s3" style="width:min-content"><svg viewBox="0 0 2 1"></svg></div>
<div id="s4" style="width:max-content"><svg style="aspect-ratio:2"></svg></div>
<div id="s5" style="width:300px"><svg width="-5" height="var(--a)" style="max-width:30px"></svg></div>
<div id="s6" style="width:300px"><svg height="var(--a)"></svg></div>
<div id="s7" style="width:300px"><svg height="abc"></svg></div>
<div id="s8" style="width:300px;--a:40px"><svg width="60" height="var(--a)"></svg></div>
<div id="s9" style="width:300px;--a:abc"><svg width="60" height="var(--a)"></svg></div>
<div id="s10" style="width:100px"><svg style="aspect-ratio:2"></svg></div>
<div id="s11" style="width:min-content"><svg style="aspect-ratio:2;height:50px"></svg></div>
<script>
for (const d of document.querySelectorAll('div')) {
	const r = d.firstElementChild.getBoundingClientRect();
	console.log('SVG ' + d.id + ' ' + r.width.toFixed(1) + 'x' + r.height.toFixed(1));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'SVG .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
SVG s1 0.0x0.0
SVG s2 50.0x25.0
SVG s3 0.0x0.0
SVG s4 0.0x0.0
SVG s5 0.0x0.0
SVG s6 300.0x0.0
SVG s7 300.0x150.0
SVG s8 60.0x40.0
SVG s9 60.0x0.0
SVG s10 100.0x50.0
SVG s11 100.0x50.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: PASS"
	exit 0
fi
echo "browser-svg-ratio-intrinsic-and-var-attr-host-test: FAIL"
exit 1
