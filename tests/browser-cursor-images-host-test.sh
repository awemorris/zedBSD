#!/bin/sh
# Checks the image syntax of cursor: url() and image-set() with and without a hotspot before a keyword, read, computed
# and inherited; a list without its keyword is invalid.  The pointer takes the keyword.
# Last line: browser-cursor-images-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cursor-images-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-cursor-images-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cursor-images.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>cursor images</title>
<style>
#sheet{cursor:url(a.png) 4 4, url("b.png"), pointer}
#bad{cursor:help; cursor:url(a.png)}
</style>
<div id="sheet"><span id="child">x</span></div>
<div id="bad">y</div>
<div id="set" style="cursor:image-set(url(a.png) 2x) 1.5 2, move">z</div>
<p id="specified"></p>
<script>
const computed = id => getComputedStyle(document.getElementById(id)).cursor;
for (const id of ['sheet', 'child', 'bad', 'set'])
	console.log('CI ' + id + ' ' + computed(id));
const s = document.getElementById('specified').style;
s.cursor = 'url(a.png) 4 4, grab';
console.log('CI set ' + s.cursor);
s.cursor = 'url(a.png)';
console.log('CI kept ' + s.cursor);
console.log('CI supports ' + ['url(a.png), auto', 'url(a.png) 4, auto', 'url(a.png) 4 4', 'pointer, url(a.png)', 'none, auto',
	'url(a.png), url(b.png), text'].map(v => CSS.supports('cursor', v)).join(' '));
s.cursor = 'crosshair';
console.log('CI plain ' + computed('specified'));
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=300 --height=300 "$work/page.html" > "$work/out" 2>&1
grep -o 'CI .*' "$work/out" | sed "s|file://$(cd "$work" && pwd)/|DIR/|g" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
CI sheet url("DIR/a.png") 4 4, url("DIR/b.png"), pointer
CI child url("DIR/a.png") 4 4, url("DIR/b.png"), pointer
CI bad help
CI set url("DIR/a.png") 1.5 2, move
CI set url("a.png") 4 4, grab
CI kept url("a.png") 4 4, grab
CI supports true false false false false true
CI plain crosshair
EXPECTED

if diff -u "$work/expected" "$work/actual"; then
	echo "browser-cursor-images-host-test: PASS"
	exit 0
fi
echo "browser-cursor-images-host-test: FAIL"
exit 1
