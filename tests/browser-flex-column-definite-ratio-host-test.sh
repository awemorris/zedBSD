#!/bin/sh
# Checks the width an aspect-ratio gives an item of a column from the height the
# column gives it, and which heights count as definite inside: an item that is
# as wide as its content takes its width from its ratio, in a column of an
# automatic height too; a row that such a column holds does not stretch an item
# into its ratio; and a column with a ratio is definite for what is in it.  The
# kept layouts are checked against new ones as well.
# Last line: browser-flex-column-definite-ratio-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-column-definite-ratio-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-flex-column-definite-ratio-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each line is a container and, in it, the box that is measured (t), which holds a box of 7 by 16.
cat > "$work/ratio.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>column-ratio</title>
<style>body{margin:0;font:16px/20px monospace}.c{display:flex;flex-direction:column}.w{width:300px}.r{display:flex}i{display:block;width:7px;height:16px}.f{width:fit-content;aspect-ratio:2/1}.m{width:max-content;aspect-ratio:2/1}.a{aspect-ratio:2/1}</style>
<div class="c w"><div class="t f" id=column><i></i></div></div>
<div class="c w"><div class=c><div class="t f" id=nested><i></i></div></div></div>
<div class="c w"><div class=c><div class="t m" id=nested-max><i></i></div></div></div>
<div class="c w"><div class=c><div class=c><div class="t f" id=nested-twice><i></i></div></div></div></div>
<div class="c w"><div class=c style="height:max-content"><div class="t f" id=nested-height><i></i></div></div></div>
<div class="c w"><div class=c><div class="t f" id=no-minimum style="min-height:0"><i></i></div></div></div>
<div class="c w"><div><div class="t f" id=block><i></i></div></div></div>
<div class="c w"><div class=c><div class=r><div class="t a" id=row><i></i></div></div></div></div>
<div class="c w"><div class=c><div class=r style="height:16px"><div class="t a" id=row-height><i></i></div></div></div></div>
<div class="c w"><div class=c><div class="t a" id=stretched><i></i></div></div></div>
<div class="c w"><div class="c a"><div><div class=t style="height:100%" id=percent></div><i></i></div></div></div>
<div class=r><div class=c style="aspect-ratio:1/2"><div style="width:max-content;height:50%;aspect-ratio:1"><div class=t id=measured style="height:120px;width:80px"></div></div></div></div>
<div class=r><div class="c t" style="aspect-ratio:1/2" id=measured-min><div style="width:min-content;aspect-ratio:2/1"><i></i></div></div></div>
<script>for (const e of document.querySelectorAll('.t')) { const r = e.getBoundingClientRect(), p = e.parentNode.getBoundingClientRect(); console.log('RATIO ' + e.id + ' ' + r.width.toFixed(1) + ',' + r.height.toFixed(1) + ' in ' + p.width.toFixed(1) + ',' + p.height.toFixed(1)); }</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/ratio.html" 2>&1 |
	    grep -o 'RATIO .*' | sed "s/^/$verify /" >> "$work/actual"
done

# The sizes, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
RATIO column 32.0,16.0 in 300.0,16.0
RATIO nested 32.0,16.0 in 300.0,16.0
RATIO nested-max 32.0,16.0 in 300.0,16.0
RATIO nested-twice 32.0,16.0 in 300.0,16.0
RATIO nested-height 32.0,16.0 in 300.0,16.0
RATIO no-minimum 7.0,3.5 in 300.0,3.5
RATIO block 7.0,16.0 in 300.0,16.0
RATIO row 7.0,16.0 in 300.0,16.0
RATIO row-height 32.0,16.0 in 300.0,16.0
RATIO stretched 300.0,150.0 in 300.0,150.0
RATIO percent 300.0,16.0 in 300.0,16.0
RATIO measured 80.0,120.0 in 80.0,80.0
RATIO measured-min 7.0,16.0 in 1024.0,16.0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
