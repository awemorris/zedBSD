#!/bin/sh
# Checks that flex containers nested in each other, with blocks, columns, grids,
# ratio boxes, percentage heights or a taller sibling between them, are laid
# out a number of times that does not double with each level: the layouts of
# the innermost flex container, counted in the layout profile, of 14 levels are
# no more than a few over those of 10 (or than a fixed number a level, for one
# shape), and a page of 40 levels is done within a second; and that the sizes of
# such nests are right, also with the kept layouts checked against new ones.
# Last line: browser-flex-nested-layout-count-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-nested-layout-count-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-flex-nested-layout-count-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-flex-nested-layout-count.XXXXXX") || exit 1
fi
: > "$work/actual"

# Writes a page of one shape nested to a number of levels; the script tells the
# sizes of the outermost box and of the innermost box with a child.  A level is
# the parts of the shape, one inside the other: "flex", "col" (a column), "iflex",
# "flow" (a flow-root), "grid", "block", "R" (a height and a ratio), "RA" (a
# ratio), "RW" (a width and a ratio), "T" (a row with a taller item), "P" (a
# block of the whole height), "H" (a row of the whole height, the outermost of
# 400px), "W" (a wrapping column) or "M" (a column with a least height that is a
# percentage).
page() {
	shape=$1
	levels=$2
	nest=
	ends=
	level=0
	while [ "$level" -lt "$levels" ]; do
		for part in $(echo "$shape" | tr , ' '); do
			case $part in
			flex) open='<div style="display:flex">' ;;
			col) open='<div style="display:flex;flex-direction:column">' ;;
			iflex) open='<div style="display:inline-flex">' ;;
			flow) open='<div style="display:flow-root">' ;;
			grid) open='<div style="display:grid">' ;;
			block) open='<div style="">' ;;
			R) open='<div style="height:30px;aspect-ratio:3">' ;;
			RA) open='<div style="aspect-ratio:3">' ;;
			RW) open='<div style="width:90px;aspect-ratio:3">' ;;
			T) open="<div style=\"display:flex\"><i style=\"height:$((200 - level * 2))px;width:3px\"></i>" ;;
			P) open='<div style="height:100%">' ;;
			H)
				open='<div style="display:flex;height:100%">'
				[ "$level" -eq 0 ] && open='<div style="display:flex;height:400px">'
				;;
			W) open='<div style="display:flex;flex-direction:column;flex-wrap:wrap">' ;;
			M) open='<div style="display:flex;flex-direction:column;min-height:50%">' ;;
			esac
			nest="$nest$open"
			ends="$ends</div>"
		done
		level=$((level + 1))
	done
	cat <<PAGE
<!DOCTYPE html><meta charset=utf-8><title>flex-nested-count</title><body style="margin:0;font:10px/10px monospace">$nest x$ends<script>
const all = document.querySelectorAll('div'), of = e => { const r = e.getBoundingClientRect(); return r.width.toFixed(1) + ',' + r.height.toFixed(1); };
console.log('NEST ' + of(all[0]) + ' ' + of(all[all.length - 1]));
</script>
PAGE
}

# Counts the layouts of the innermost flex container of a page, never while they are checked, which makes them all (none means that the profile's lines are no longer the ones read here).
count() {
	BROWSER_LAYOUT_MEMO_VERIFY=0 BROWSER_LAYOUT_PAR_PROFILE=1 timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$1" 2>&1 |
	    awk '/^layout-profile: flex/{split($3,a,"=");c[a[2]]++;if(a[2]+0>m)m=a[2]+0}END{print c[m]+0}'
}

# A shape: its counts at two depths, a page of 40 levels within a second, and its sizes at a small depth, plain and checked.
# The second argument is what of the sizes is read.
shape() {
	name=$1
	told=$2
	# How many more layouts 14 levels may take than 10.  The row with a taller
	# item (T) takes a fixed number more at each level (12, so 48 more for 4
	# levels), which is linear; the others take no more at all, or a few.
	few=20
	if [ "$name" = T ]; then
		few=60
	fi
	page "$name" 10 > "$work/$name-10.html"
	page "$name" 14 > "$work/$name-14.html"
	page "$name" 40 > "$work/$name-40.html"
	page "$name" 4 > "$work/$name-4.html"
	less=$(count "$work/$name-10.html")
	more=$(count "$work/$name-14.html")
	if [ "$less" -gt 0 ] && [ "$more" -gt 0 ] && [ "$more" -le $((less + few)) ]; then
		echo "$name count ok"
	else
		echo "$name count $less at 10 levels, $more at 14"
	fi >> "$work/actual"
	if timeout 1 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/$name-40.html" 2>/dev/null | grep -q 'NEST '; then
		echo "$name deep ok"
	else
		echo "$name deep not done within a second"
	fi >> "$work/actual"
	for verify in 0 1; do
		BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/$name-4.html" 2>&1 |
		    grep -o "$told" | sed "s/^/$name $verify /" >> "$work/actual"
	done
}
# Of the column's ratio items only the outermost box is read: the width of a stretched one is not checked here.
shape col,R 'NEST [^ ]*'
for name in flex,block,R flex,flow,R flex,col,R flex,RA flex,RW col,RA col,RW iflex,RA T T,block T,col flex,grid flex,grid,block flex,block,P H W M; do
	shape "$name" 'NEST .*'
done

# The sizes of the outermost and innermost boxes of each shape, as they are laid out at 4 levels.
while read -r name sizes; do
	echo "$name count ok"
	echo "$name deep ok"
	for verify in 0 1; do
		echo "$name $verify NEST $sizes"
	done
done > "$work/expected" <<'SIZES'
col,R 800.0,30.0
flex,block,R 800.0,30.0 90.0,30.0
flex,flow,R 800.0,30.0 90.0,30.0
flex,col,R 800.0,30.0 90.0,30.0
flex,RA 800.0,10.0 6.0,10.0
flex,RW 800.0,30.0 90.0,30.0
col,RA 800.0,266.7 800.0,266.7
col,RW 800.0,30.0 90.0,30.0
iflex,RA 6.0,10.0 6.0,10.0
T 800.0,200.0 9.0,200.0
T,block 800.0,200.0 6.0,194.0
T,col 800.0,200.0 6.0,194.0
flex,grid 800.0,10.0 6.0,10.0
flex,grid,block 800.0,10.0 6.0,10.0
flex,block,P 800.0,10.0 6.0,10.0
H 800.0,400.0 6.0,400.0
W 800.0,10.0 800.0,10.0
M 800.0,10.0 800.0,10.0
SIZES
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-flex-nested-layout-count-host-test: PASS"
	exit 0
fi
echo "browser-flex-nested-layout-count-host-test: FAIL"
exit 1
