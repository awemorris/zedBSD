#!/bin/sh
# Checks widths that come from a measurement of the content and a limit at once:
# a box as wide as its content whose padding is a percentage, with a maximum of
# its border box; the items of a row that shrink, one held at its maximum and
# one at its minimum; and a block with a maximum in an anonymous table cell.
# Last line: browser-measured-width-limits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-measured-width-limits-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-measured-width-limits-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
: > "$work/actual"

# Each line is a case; the marked boxes (m) are measured.  The content is three pieces of 30 by 10, one of which fits a line of 30.
cat > "$work/limits.html" <<'PAGE'
<!DOCTYPE html><meta charset=utf-8><title>limits</title>
<style>body{margin:0;font-size:0;line-height:20px}i{display:inline-block;width:30px;height:10px}.T{height:80px}.g{display:flex;width:70px;gap:10px}</style>
<div class=T style="width:50px"><div class=m style="float:left;padding:0 10%;max-width:50px;box-sizing:border-box"><i></i> <i></i> <i></i></div></div>
<div class=T style="width:50px"><div class=m style="display:inline-block;padding:0 10%;max-width:50px;box-sizing:border-box"><i></i> <i></i> <i></i></div></div>
<div class=T style="width:200px"><div class=m style="float:left;padding:0 10%;max-width:80px;box-sizing:border-box"><i></i> <i></i> <i></i></div></div>
<div class=T style="width:50px"><button class=m style="border:0;margin:0;font-size:0;padding:0 10%"><i></i> <i></i></button></div>
<div class=T><div class="g m"><div class=m style="max-width:50px"><i></i> <i></i> <i></i></div><div class=m><i></i></div></div></div>
<div class=T><div class="g m"><div class=m style="max-width:50%"><i></i> <i></i> <i></i></div><div class=m><i></i></div></div></div>
<div class=T><div class="g m" style="gap:0;width:75px"><div class=m style="max-width:50px"><i></i> <i></i> <i></i></div><div class=m><i></i></div></div></div>
<div class=T><div class="g m" style="gap:0;width:65px"><div class=m style="max-width:50px"><i></i> <i></i> <i></i></div><div class=m><i></i></div></div></div>
<div class=T><div style="display:table" class=m><div class=m style="max-width:50px"><i></i> <i></i> <i></i></div></div></div>
<script>document.querySelectorAll('.T').forEach((t, i) => { let s = ''; for (const e of t.querySelectorAll('.m')) { const r = e.getBoundingClientRect(); s += ' ' + r.width.toFixed(1) + ',' + r.height.toFixed(1); } console.log('CASE ' + i + s); });</script>
PAGE

# The page, plain and with the kept layouts checked against new ones.
for verify in 0 1; do
	BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=1024 --height=768 "$work/limits.html" 2>&1 |
	    grep -o 'CASE .*' | sed "s/^/$verify /" >> "$work/actual"
done

# The sizes, the same both ways.
for verify in 0 1; do
	sed "s/^/$verify /" <<'CASES'
CASE 0 50.0,60.0
CASE 1 50.0,60.0
CASE 2 80.0,60.0
CASE 3 50.0,20.0
CASE 4 70.0,60.0 30.0,60.0 30.0,60.0
CASE 5 70.0,60.0 30.0,60.0 30.0,60.0
CASE 6 75.0,60.0 45.0,60.0 30.0,60.0
CASE 7 65.0,60.0 35.0,60.0 30.0,60.0
CASE 8 50.0,60.0 50.0,60.0
CASES
done > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
