#!/bin/sh
# Checks that a page keeps its scroll through a layout that leaves the place in
# the document, and comes back to the end of what it scrolls over after one
# that does not: down the page, beside it, and past the document's own height
# over a box that overflows it.
# The values are those of Chromium.
# Last line: browser-scroll-shrink-clamp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-shrink-clamp-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-scroll-shrink-clamp-host-test
work=${1:-$root/build/tmp/browser-scroll-shrink-clamp}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><title>scroll-shrink-clamp</title><style>html{scrollbar-width:none}body{margin:0;overflow-anchor:none}#a{height:3000px;width:50px}#b{position:relative;height:10px}#c{position:absolute;width:20px}</style>
<div id=a></div><div id=b><div id=c></div></div>
<script>
onload = () => setTimeout(() => {
	const root = document.documentElement;
	const tell = what => console.log('SS', what, Math.round(scrollX), Math.round(scrollY), Math.round(scrollX + innerWidth - root.scrollWidth) || 0, Math.round(scrollY + innerHeight - root.scrollHeight) || 0);
	scrollTo(0, 1000); a.style.height = '2990px'; tell('stays');
	scrollTo(0, 99999); a.style.height = '2500px'; tell('down');
	a.style.height = '900px'; tell('again');
	a.style.height = '100px'; tell('none');
	c.style.height = '4000px'; scrollTo(0, 2000); a.style.height = '200px'; tell('over');
	c.style.height = '1500px'; tell('over end');
	c.style.height = '0'; a.style.height = '3000px'; a.style.width = '5000px';
	scrollTo(700, 500); a.style.width = '4000px'; tell('beside');
	a.style.width = '1200px'; tell('beside end');
	a.style.width = '50px'; tell('beside none');
}, 100);
</script>
PAGE
cat > "$work/expected" <<'WANT'
SS stays 0 1000 0 -1300
SS down 0 1810 0 0
SS again 0 210 0 0
SS none 0 0 0 0
SS over 0 2000 0 -1500
SS over end 0 1000 0 0
SS beside 700 500 -2300 -1810
SS beside end 200 500 0 -1810
SS beside none 0 500 0 -1810
WANT
timeout 60 "$browser" --run --settle-ms=600 --width=1000 --height=700 "$work/page.html" > "$work/out" 2>&1
grep -o '^SS .*' "$work/out" > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
