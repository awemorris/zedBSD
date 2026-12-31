#!/bin/sh
# Checks that a row gap in percentages of a flex container is that of the
# height it ends with, in a column and in a wrapping row that are stretched or
# have a height of their own, also with the kept layouts checked against new
# ones.
# Last line: browser-flex-percent-row-gap-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-percent-row-gap-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-flex-percent-row-gap-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-flex-percent-row-gap.XXXXXX") || exit 1
fi
: > "$work/actual"

# Each case is a box with a row gap of 10% and the second of its two children;
# the script tells the height of the box and how far down the second stands.
cat > "$work/gap.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>percent-row-gap</title>
<style>body{margin:0;font:10px/10px monospace}i,b{font-style:normal;font-weight:400}.r{display:flex;width:300px}.c{display:flex;flex-direction:column}.w{display:flex;flex-wrap:wrap;align-content:flex-start;width:100px}.w i{width:60px;height:10px;display:block}</style>
<div class=r><div class=c style="gap:10%" id=a><b>x</b><i id=at>tail</i></div><div style="height:100px;width:9px"></div></div>
<div class=r><div class=c style="gap:10%" id=b><b>x</b><i id=bt>tail</i></div><div style="height:20px;width:9px"></div></div>
<div class=r><div class=w style="row-gap:10%" id=c><i></i><i id=ct></i></div><div style="height:100px;width:9px"></div></div>
<div class=r><div class=w style="row-gap:10%;align-content:center" id=d><i></i><i id=dt></i></div><div style="height:100px;width:9px"></div></div>
<div class=c style="height:200px;row-gap:10%" id=e><b>x</b><i id=et>tail</i></div>
<div class=r><div class=c style="height:80px;row-gap:10%" id=f><b>x</b><i id=ft>tail</i></div><div style="height:100px;width:9px"></div></div>
<div class=w style="height:100px;row-gap:10%" id=g><i></i><i id=gt></i></div>
<div class=r><div class=c id=h><div class=c style="row-gap:10%;flex:1" id=hh><b>x</b><i id=ht>tail</i></div></div><div style="height:100px;width:9px"></div></div>
<script>for (const [p,c] of [['a','at'],['b','bt'],['c','ct'],['d','dt'],['e','et'],['f','ft'],['g','gt'],['hh','ht']]) { const A=document.getElementById(p).getBoundingClientRect(),B=document.getElementById(c).getBoundingClientRect(); console.log('GAP '+p+' '+A.height.toFixed(1)+' '+(B.y-A.y).toFixed(1)); }</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/gap.html" 2>&1 |
	    grep -o 'GAP .*' | sed "s/^/$verify /" >> "$work/actual"
done

for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
GAP a 100.0 20.0
GAP b 20.0 12.0
GAP c 100.0 20.0
GAP d 100.0 55.0
GAP e 200.0 30.0
GAP f 80.0 18.0
GAP g 100.0 20.0
GAP hh 100.0 20.0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-percent-row-gap-host-test: PASS"
	exit 0
fi
echo "browser-flex-percent-row-gap-host-test: FAIL"
exit 1
