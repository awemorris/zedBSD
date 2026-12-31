#!/bin/sh
# Checks where the boxes across all the columns (column-span: all) stand: their
# margins clear the columns above and below, meet those of each other but not
# those of the columns' content, and the columns after them start in one line
# (CSS Multi-column Layout 1 section 6).
# Last line: browser-multicol-span-margins-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-multicol-span-margins-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-multicol-span-margins}
name=browser-multicol-span-margins-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;font:16px/20px sans-serif}.c{width:320px;column-count:2;column-gap:20px;margin:0}.s{column-span:all;height:10px}p{margin:0;height:20px;break-inside:avoid}</style><body><script>
function t(n,h){var d=document.createElement('div');d.className='c';d.innerHTML=h;document.body.appendChild(d);var b=d.getBoundingClientRect();
console.log('SPAN '+n+' '+[].map.call(d.children,function(e){var r=e.getBoundingClientRect();return r.left+','+(r.top-b.top)}).join(' ')+' h'+b.height);d.remove()}
t('plain','<p></p><p></p><div class=s></div><p></p><p></p>');
t('span-margin','<p></p><p></p><div class=s style="margin:4px 0 6px"></div><p></p><p></p>');
t('both','<p style="margin:12px 0"></p><p style="margin:12px 0"></p><div class=s style="margin:4px 0 6px"></div><p style="margin:12px 0"></p><p style="margin:12px 0"></p>');
t('small-after','<p></p><p></p><div class=s style="margin:4px 0 16px"></div><p style="margin:12px 0"></p><p></p>');
t('two','<div class=s style="margin:4px 0 6px"></div><div class=s style="margin:9px 0 3px"></div><p></p><p></p>');
t('two-b','<p></p><p></p><div class=s style="margin:4px 0 9px"></div><div class=s style="margin:6px 0 3px"></div><p></p>');
t('last','<p></p><p></p><div class=s style="margin:4px 0 6px"></div>');
t('nested','<p></p><p></p><div class=s style="margin:4px 0 6px"></div><div><p style="margin:12px 0"></p></div><p></p>');
t('after-margin','<p style="margin-bottom:8px"></p><p style="margin-bottom:8px"></p><div class=s style="margin:4px 0"></div>');
</script>
HTML

# Each block's left and top in the columns, and the height of the columns.
cat > "$work/expected" <<'TEXT'
SPAN plain 0,0 170,0 0,20 0,30 170,30 h50
SPAN span-margin 0,0 170,0 0,24 0,40 170,40 h60
SPAN both 0,12 170,0 0,42 0,70 170,58 h96
SPAN small-after 0,0 170,0 0,24 0,62 170,50 h82
SPAN two 0,4 0,23 0,36 170,36 h56
SPAN two-b 0,0 170,0 0,24 0,43 0,56 h76
SPAN last 0,0 170,0 0,24 h40
SPAN nested 0,0 170,0 0,24 0,52 170,40 h72
SPAN after-margin 0,0 170,0 0,32 h46
TEXT

timeout 60 "$browser" --dump=layout --width=400 --height=400 "$work/test.html" > "$work/dump.txt" 2>&1
grep -o 'SPAN .*' "$work/dump.txt" | sed 's/"*$//' > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
