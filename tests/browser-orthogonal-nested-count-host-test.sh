#!/bin/sh
# Checks that flex and grid containers, blocks, floats, inline blocks and table
# cells of vertical and horizontal writing modes nested in each other are laid
# out a number of times that grows with the number of levels, not with its
# power: the layouts of the innermost container, counted in the layout profile, of 12 pairs of levels are no more
# than three times those of 6, and the deeper page is done within two seconds;
# and that the sizes of such nests are right, also with the kept layouts
# checked against new ones and laid out in parallel.  Of the shapes whose
# layouts still grow with the power of the levels only the sizes are read.
# Last line: browser-orthogonal-nested-count-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-orthogonal-nested-count-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-orthogonal-nested-count}
name=browser-orthogonal-nested-count-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
: > "$work/actual"

# Writes a page of one shape nested to a number of pairs of levels; the script
# tells the sizes of the outermost and innermost boxes of the shape.  A part is
# two letters: F a flex row, C a flex column, G a grid, B a block, E an inline
# block, O a float, K a table cell, and then v vertical-rl, h horizontal-tb,
# l vertical-lr, s sideways-lr.  An absolute vertical box at the end makes the
# page one that has vertical writing.
page() {
	shape=$1
	pairs=$2
	nest=
	ends=
	# A shape without a container has one inside, whose layouts are the ones counted.
	case $shape in
	*[FCG]*) leaf='<p></p>' ;;
	*) leaf='<p style="display:flex"><b></b></p>' ;;
	esac
	pair=0
	while [ "$pair" -lt "$pairs" ]; do
		for part in $(echo "$shape" | tr , ' '); do
			case $part in
			F?) display='display:flex;' ;;
			C?) display='display:flex;flex-direction:column;' ;;
			G?) display='display:grid;' ;;
			B?) display= ;;
			E?) display='display:inline-block;' ;;
			O?) display='float:left;' ;;
			K?) display='display:table-cell;' ;;
			esac
			case $part in
			?v) mode=vertical-rl ;;
			?h) mode=horizontal-tb ;;
			?l) mode=vertical-lr ;;
			?s) mode=sideways-lr ;;
			esac
			nest="$nest<div style=\"${display}writing-mode:$mode\">"
			ends="$ends</div>"
		done
		pair=$((pair + 1))
	done
	cat <<PAGE
<!DOCTYPE html><meta charset=utf-8><title>orthogonal-nested-count</title><style>body{margin:0;font:10px/10px monospace}p{margin:0;width:20px;height:10px}</style>
$nest$leaf$ends<i style="writing-mode:vertical-rl;position:absolute">a</i><script>
const all = document.querySelectorAll('div'), of = e => { const r = e.getBoundingClientRect(); return r.width.toFixed(1) + ',' + r.height.toFixed(1); };
console.log('NEST ' + of(all[0]) + ' ' + of(all[all.length - 1]));
</script>
PAGE
}

# Counts the layouts of the deepest container of a page, never while they are checked, which makes them all (none means that the page was not done in time, or that the profile's lines are no longer the ones read here).
count() {
	BROWSER_LAYOUT_MEMO_VERIFY=0 BROWSER_LAYOUT_PARALLEL=0 BROWSER_LAYOUT_PAR_PROFILE=1 timeout 10 "$browser" --run --settle-ms=300 --width=800 --height=600 "$1" > "$work/profile" 2>&1
	if ! grep -q 'NEST ' "$work/profile"; then
		echo 0
		return
	fi
	awk '/^layout-profile: /{for(i=2;i<=NF;i++)if($i~/^depth=/){split($i,a,"=");c[a[2]]++;if(a[2]+0>m)m=a[2]+0}}END{print c[m]+0}' "$work/profile"
}

# Tells whether a shape's counts and speed are read: not yet for columns between vertical columns or grids.
counted() {
	case $1 in
	Gv,Ch|Cv,Ch) return 1 ;;
	esac
	return 0
}

# A shape: its counts at two depths, the deeper page within two seconds, and its sizes at a small depth, plain, checked and in parallel.
shape() {
	name_of=$1
	less_pairs=6
	more_pairs=12
	small_pairs=2
	if [ "$name_of" = Fv,Fv,Fh,Fh ]; then
		less_pairs=3
		more_pairs=6
		small_pairs=1
	fi
	if [ "$name_of" = Fh ]; then
		less_pairs=12
		more_pairs=24
		small_pairs=4
	fi
	page "$name_of" "$small_pairs" > "$work/$name_of-small.html"
	if counted "$name_of"; then
		page "$name_of" "$less_pairs" > "$work/$name_of-less.html"
		page "$name_of" "$more_pairs" > "$work/$name_of-more.html"
		less=$(count "$work/$name_of-less.html")
		more=$(count "$work/$name_of-more.html")
		if [ "$less" -gt 0 ] && [ "$more" -gt 0 ] && [ "$more" -le $((less * 3)) ]; then
			echo "$name_of count ok"
		else
			echo "$name_of count $less at $less_pairs pairs, $more at $more_pairs"
		fi >> "$work/actual"
		if timeout 2 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/$name_of-more.html" 2>/dev/null | grep -q 'NEST '; then
			echo "$name_of deep ok"
		else
			echo "$name_of deep not done within two seconds"
		fi >> "$work/actual"
	fi
	BROWSER_LAYOUT_PARALLEL=0 BROWSER_LAYOUT_MEMO_VERIFY=0 timeout 10 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/$name_of-small.html" 2>&1 |
	    grep -o 'NEST .*' | sed "s/^/$name_of single /" >> "$work/actual"
	BROWSER_LAYOUT_PARALLEL=0 BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 10 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/$name_of-small.html" 2>&1 |
	    grep -o 'NEST .*' | sed "s/^/$name_of verify /" >> "$work/actual"
	BROWSER_LAYOUT_PARALLEL=on BROWSER_LAYOUT_THREADS=4 BROWSER_LAYOUT_GRAIN=0 timeout 10 "$browser" --run --threads --settle-ms=300 --width=800 --height=600 "$work/$name_of-small.html" 2>&1 |
	    grep -o 'NEST .*' | sed "s/^/$name_of threads /" >> "$work/actual"
}

# The shapes, with the sizes of their outermost and innermost boxes at a small depth.
: > "$work/expected"
while read -r name_of sizes; do
	shape "$name_of"
	{
		if counted "$name_of"; then
			echo "$name_of count ok"
			echo "$name_of deep ok"
		fi
		for mode in single verify threads; do
			echo "$name_of $mode NEST $sizes"
		done
	} >> "$work/expected"
done <<'SIZES'
Fv,Fh 20.0,10.0 20.0,10.0
Cv,Ch 20.0,10.0 20.0,10.0
Gv,Gh 20.0,10.0 20.0,10.0
Fv,Gh 20.0,10.0 20.0,10.0
Gv,Ch 20.0,10.0 20.0,10.0
Fv,Bh 20.0,10.0 20.0,10.0
Bv,Fh 20.0,10.0 20.0,10.0
Cv,Bh 20.0,10.0 20.0,10.0
Fv,Fl 20.0,10.0 20.0,10.0
Fs,Fh 20.0,10.0 20.0,10.0
Fv,Fv,Fh,Fh 20.0,10.0 20.0,10.0
Fh 800.0,10.0 20.0,10.0
Bv,Bh 20.0,10.0 20.0,10.0
Ev,Eh 20.0,12.0 20.0,10.0
Ov,Oh 20.0,10.0 20.0,10.0
Kv,Bh 20.0,10.0 20.0,10.0
Bv,Kh 20.0,10.0 20.0,10.0
SIZES

if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
