#!/bin/sh
# Checks where the contents of an anchored box are when the box is placed more
# than once: the first position area overflows, so the box is put back and
# placed again by its fallback, and what is in its grid's or flex container's
# items must stand in the box as after one placing.  The items stretch, have a
# percentage height, and are a flex container's; a vertical item, whose page
# keeps fewer layouts, has a page of its own.
# Last line: browser-position-try-contents-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-position-try-contents-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-position-try-contents-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-position-try-contents.XXXXXX") || exit 1
fi

# Writes a page of the anchored boxes given.
page() {
	cat <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>position-try-contents</title>
<style>
body{margin:0}
p{margin:0;width:20px;height:10px}
#a{position:absolute;left:50px;top:350px;width:60px;height:20px;anchor-name:--a}
.b{position:absolute;position-anchor:--a;position-area:bottom;position-try-fallbacks:flip-block;width:120px;height:100px}
.g{display:grid}
.f{display:flex}
</style>
<div id="a"></div>
$1
<script>
for (const b of document.querySelectorAll('.b')) {
	const out = [];
	for (const e of [b, ...b.querySelectorAll('*')]) {
		const r = e.getBoundingClientRect();
		out.push([r.x, r.y, r.width, r.height].join(','));
	}
	console.log('TRY ' + b.id + ' ' + out.join(' '));
}
</script>
PAGE
}
page '<div class="b g" id="stretch"><div><div><p></p></div></div></div>
<div class="b g" id="percent"><div style="height:50%"><div><p></p></div></div></div>
<div class="b g" id="nested"><div class="g"><div class="g"><p></p></div></div></div>
<div class="b f" id="flex"><div style="height:40px;width:80px"><div><p></p></div></div></div>' > "$work/plain.html"
page '<div class="b g" id="vertical"><div style="writing-mode:vertical-rl"><div><p></p></div></div></div>' > "$work/vertical.html"

cat > "$work/expected" <<'EXPECTED'
TRY stretch 20,250,120,100 20,250,120,100 20,250,120,10 20,250,20,10
TRY percent 20,250,120,100 20,250,120,50 20,250,120,10 20,250,20,10
TRY nested 20,250,120,100 20,250,120,100 20,250,120,100 20,250,20,10
TRY flex 20,250,120,100 20,250,80,40 20,250,80,10 20,250,20,10
TRY vertical 20,250,120,100 20,250,120,100 120,250,20,100 120,250,20,10
EXPECTED
for verify in 0 1; do
	for name in plain vertical; do
		BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=500 --height=400 "$work/$name.html" 2>&1 |
		    grep -o 'TRY .*'
	done > "$work/actual-$verify"
done
if diff -u "$work/expected" "$work/actual-0" && diff -u "$work/expected" "$work/actual-1"; then
	echo "browser-position-try-contents-host-test: PASS"
	exit 0
fi
echo "browser-position-try-contents-host-test: FAIL"
exit 1
