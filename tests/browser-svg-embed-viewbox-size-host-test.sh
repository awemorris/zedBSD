#!/bin/sh
# Checks that an <embed> pointing to a viewBox-only SVG fills its containing
# block width with the viewBox aspect ratio (and shrinks to 0 inside a float),
# and that inline <svg> with only a viewBox inside a float also sizes to 0.
# Last line: browser-svg-embed-viewbox-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-embed-viewbox-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-embed-viewbox-size-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-embed-viewbox-size.XXXXXX") || exit 1
fi

cat > "$work/vb2x1.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 2 1"><rect width="2" height="1" fill="purple"/></svg>
SVG

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-embed-viewbox-size</title>
<style>body{margin:0;background:white}</style>
<div style="width:400px">
  <div id="f1" style="float:left"><svg viewBox="0 0 2 1"></svg></div>
  <div id="f2" style="float:left"><svg viewBox="0 0 2 1" style="display:block"></svg></div>
  <div id="f3" style="float:left"><embed src="vb2x1.svg"></div>
</div>
<div style="clear:both;width:400px">
  <embed id="e1" src="vb2x1.svg">
</div>
<script>
window.addEventListener('load', () => {
	const r1 = document.getElementById('f1').firstElementChild.getBoundingClientRect();
	const r2 = document.getElementById('f2').firstElementChild.getBoundingClientRect();
	const r3 = document.getElementById('f3').firstElementChild.getBoundingClientRect();
	const re = document.getElementById('e1').getBoundingClientRect();
	console.log('SIZES ' +
		r1.width.toFixed(1) + 'x' + r1.height.toFixed(1) + ' ' +
		r2.width.toFixed(1) + 'x' + r2.height.toFixed(1) + ' ' +
		r3.width.toFixed(1) + 'x' + r3.height.toFixed(1) + ' ' +
		re.width.toFixed(1) + 'x' + re.height.toFixed(1));
});
</script>
PAGE

"$browser" --run --settle-ms=300 --width=500 --height=400 "$work/page.html" > "$work/run.out" 2>&1 || {
	echo "browser-svg-embed-viewbox-size-host-test: FAIL (run)"
	exit 1
}

python3 - "$work/run.out" <<'PY' || { echo "browser-svg-embed-viewbox-size-host-test: FAIL"; exit 1; }
import sys
out = open(sys.argv[1]).read()
if 'SIZES 0.0x0.0 0.0x0.0 0.0x0.0 400.0x200.0' not in out:
    print('bad sizes:', out)
    sys.exit(1)
PY
echo "browser-svg-embed-viewbox-size-host-test: PASS"
