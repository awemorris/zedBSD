#!/bin/sh
# Checks the repeated tracks of a grid that has a percentage limit of its width:
# in a box that is as wide as its content the limit bounds nothing while that
# width is measured, and when the box around the grid changes its width the grid
# is measured again.  The kept layouts are checked against new ones as well.
# Last line: browser-grid-percent-limit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-percent-limit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-grid-percent-limit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# The first five grids follow the width of the box around them; the others are in a box as wide as its content.
cat > "$work/limit.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>grid-limit</title>
<style>body{margin:0;font:16px/20px monospace}.g{display:grid;grid-template-columns:repeat(auto-fill,40px)}.g i{height:10px}.t{width:400px;height:60px}.s{float:left}</style>
<div class=t><div class="g s" id=float style="max-width:100%"><i></i></div></div>
<div class=t><div class=g id=max style="width:max-content;max-width:calc(50% + 10px)"><i></i></div></div>
<div class=t><div class=g id=min style="width:min-content;max-width:50%"><i></i></div></div>
<div class=t style="display:flex"><div class=g id=item style="max-width:50%"><i></i></div></div>
<div class=t><div class=g id=inline style="display:inline-grid;min-width:50%"><i></i></div></div>
<div class=t><div class=s><div class=g id=whole style="max-width:100%"><i></i></div></div></div>
<div class=t><div class=s><div class=g id=half style="max-width:50%"><i></i><i></i></div></div></div>
<div class=t><div class=s><div class=g id=least style="min-width:50%"><i></i></div></div></div>
<div class=t><div class=s style="width:200px"><div class=g id=given style="max-width:100%"><i></i></div></div></div>
<div class=t><div class=s style="display:flex"><div class=g id=row style="max-width:100%"><i></i></div></div></div>
<script>for (const w of [400, 800, 300, 400]) { let s = ''; for (const t of document.querySelectorAll('.t')) t.style.width = w + 'px'; for (const g of document.querySelectorAll('.g')) { const r = g.getBoundingClientRect(); s += ' ' + g.id + ' ' + r.width.toFixed(1) + ',' + r.height.toFixed(1); } console.log('LIMIT ' + w + s); }</script>
PAGE

# The page plain, with the kept layouts checked, and with the layouts kept from one tree to the next checked.
for mode in PLAIN=1 BROWSER_LAYOUT_MEMO_VERIFY=1 BROWSER_LAYOUT_CACHE=verify; do
	env "$mode" timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/limit.html" > "$work/out" 2>&1
	grep -o 'LIMIT .*' "$work/out" | sed "s/^/$mode /" >> "$work/actual"
	grep 'mismatch line=' "$work/out" >> "$work/actual"
done

# The sizes, the same each way.
for mode in PLAIN=1 BROWSER_LAYOUT_MEMO_VERIFY=1 BROWSER_LAYOUT_CACHE=verify; do
	sed "s/^/$mode /" <<'CASES'
LIMIT 400 float 400.0,10.0 max 200.0,10.0 min 200.0,10.0 item 200.0,60.0 inline 200.0,10.0 whole 40.0,10.0 half 20.0,20.0 least 40.0,10.0 given 200.0,10.0 row 40.0,10.0
LIMIT 800 float 800.0,10.0 max 400.0,10.0 min 400.0,10.0 item 400.0,60.0 inline 400.0,10.0 whole 40.0,10.0 half 20.0,20.0 least 40.0,10.0 given 200.0,10.0 row 40.0,10.0
LIMIT 300 float 280.0,10.0 max 160.0,10.0 min 120.0,10.0 item 120.0,60.0 inline 160.0,10.0 whole 40.0,10.0 half 20.0,20.0 least 40.0,10.0 given 200.0,10.0 row 40.0,10.0
LIMIT 400 float 400.0,10.0 max 200.0,10.0 min 200.0,10.0 item 200.0,60.0 inline 200.0,10.0 whole 40.0,10.0 half 20.0,20.0 least 40.0,10.0 given 200.0,10.0 row 40.0,10.0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
