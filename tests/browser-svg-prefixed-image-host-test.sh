#!/bin/sh
# Checks that SVG images using XML namespace prefixes (such as <s:svg xmlns:s=...>)
# decode and render with their declared SVG namespace, while non-SVG namespaces
# do not.
# Last line: browser-svg-prefixed-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-prefixed-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-prefixed-image-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-prefixed-image.XXXXXX") || exit 1
fi

cat > "$work/prefixed.svg" <<'SVG'
<?xml version="1.0" encoding="UTF-8"?>
<s:svg xmlns:s="http://www.w3.org/2000/svg" width="40" height="40">
  <s:rect x="0" y="0" width="40" height="40" fill="red"/>
</s:svg>
SVG

cat > "$work/mixed.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" xmlns:s="http://www.w3.org/2000/svg" width="40" height="40">
  <s:rect x="0" y="0" width="40" height="40" fill="blue"/>
</svg>
SVG

cat > "$work/other.svg" <<'SVG'
<s:svg xmlns:s="http://example.invalid/ns" width="40" height="40">
  <s:rect width="40" height="40" fill="green"/>
</s:svg>
SVG

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>svg-prefixed-image</title>
<style>body{margin:0;background:white}img{display:block}</style>
<img id="i1" src="prefixed.svg">
<img id="i2" src="mixed.svg">
<img id="i3" src="other.svg">
<script>
window.addEventListener('load', () => {
	const a = document.getElementById('i1');
	const b = document.getElementById('i2');
	const c = document.getElementById('i3');
	console.log('SIZES ' + a.naturalWidth + 'x' + a.naturalHeight + ' ' +
		b.naturalWidth + 'x' + b.naturalHeight + ' ' +
		c.naturalWidth + 'x' + c.naturalHeight);
});
</script>
PAGE

"$browser" --run --settle-ms=300 "$work/page.html" > "$work/run.out" 2>&1 || {
	echo "browser-svg-prefixed-image-host-test: FAIL (run)"
	exit 1
}
"$browser" --render --settle-ms=300 --width=60 --height=100 --output="$work/out.ppm" "$work/page.html" >/dev/null 2>&1 || {
	echo "browser-svg-prefixed-image-host-test: FAIL (render)"
	exit 1
}

python3 - "$work/run.out" "$work/out.ppm" <<'PY' || { echo "browser-svg-prefixed-image-host-test: FAIL"; exit 1; }
import sys
out = open(sys.argv[1]).read()
if 'SIZES 40x40 40x40 0x0' not in out:
    print('bad sizes:', out)
    sys.exit(1)
with open(sys.argv[2], 'rb') as f:
    f.readline()
    l = f.readline()
    while l.startswith(b'#'):
        l = f.readline()
    w, h = map(int, l.split())
    f.readline()
    data = f.read()
def px(x, y):
    i = (y * w + x) * 3
    return (data[i], data[i+1], data[i+2])
p1 = px(20, 20)
p2 = px(20, 60)
if p1 != (255, 0, 0):
    print('bad p1:', p1)
    sys.exit(1)
if p2 != (0, 0, 255):
    print('bad p2:', p2)
    sys.exit(1)
PY
echo "browser-svg-prefixed-image-host-test: PASS"
