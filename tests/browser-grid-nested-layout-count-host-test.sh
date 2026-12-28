#!/bin/sh
# Checks that grids nested in each other are laid out a number of times that
# does not double with each level: the layouts of the innermost grid, counted
# in the layout profile, of 14 levels are no more than a few over those of 10,
# for items that stretch, that have a percentage height, that have a
# percentage maximum height, and that hold a vertical box each; and that the sizes of such nests are right, also
# with the kept layouts checked against new ones.
# Last line: browser-grid-nested-layout-count-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-nested-layout-count-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-nested-layout-count-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-nested-layout-count.XXXXXX") || exit 1
fi
: > "$work/actual"

# Writes a page of grids nested to a number of levels, each with a line of text
# before the next one; the script tells the sizes of the two outermost and the
# innermost.  The style "vertical" has a sized box and the next grid in a
# vertical box, and tells the innermost alone.
page() {
	style=$1
	levels=$2
	nest=
	ends=
	last=z
	[ "$style" = vertical ] && last='<p></p>'
	level=0
	while [ "$level" -lt "$levels" ]; do
		if [ "$style" = vertical ]; then
			nest="$nest<div class=\"g\"><div class=\"v\"><p></p>"
			ends="$ends</div></div>"
		else
			nest="$nest<div class=\"g\" style=\"$style\"><p>x</p>"
			ends="$ends</div>"
		fi
		level=$((level + 1))
	done
	cat <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>grid-nested-count</title>
<style>body{margin:0;font:16px/20px monospace}.g{display:grid;writing-mode:horizontal-tb}.v{writing-mode:vertical-rl}p{margin:0}.v p{width:20px;height:10px}</style>
$nest$last$ends
<script>
const all = document.querySelectorAll('.g');
const of = e => e.getBoundingClientRect().width.toFixed(1) + ',' + e.getBoundingClientRect().height.toFixed(1);
const told = document.querySelector('.v') ? [] : [all[0], all[1]];
console.log('NEST ' + [...told, all[all.length - 1]].map(of).join(' '));
</script>
PAGE
}

# Counts the layouts of the innermost grid of a page, never while they are checked, which makes them all (none means that the profile's lines are no longer the ones read here).
count() {
	BROWSER_LAYOUT_MEMO_VERIFY=0 BROWSER_LAYOUT_PAR_PROFILE=1 timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$1" 2>&1 |
	    awk '/^layout-profile: grid/{split($3,a,"=");c[a[2]]++;if(a[2]+0>m)m=a[2]+0}END{print c[m]+0}'
}

# A shape: its counts at two depths, and its sizes at a small one, plain and checked.
shape() {
	name=$1
	style=$2
	page "$style" 10 > "$work/$name-10.html"
	page "$style" 14 > "$work/$name-14.html"
	page "$style" 4 > "$work/$name-4.html"
	less=$(count "$work/$name-10.html")
	more=$(count "$work/$name-14.html")
	if [ "$less" -gt 0 ] && [ "$more" -gt 0 ] && [ "$more" -le $((less + 20)) ]; then
		echo "$name count ok"
	else
		echo "$name count $less at 10 levels, $more at 14"
	fi >> "$work/actual"
	for verify in 0 1; do
		BROWSER_LAYOUT_MEMO_VERIFY=$verify timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/$name-4.html" 2>&1 |
		    grep -o 'NEST .*' | sed "s/^/$name $verify /" >> "$work/actual"
	done
}
shape stretch ''
shape height 'height:90%'
shape maximum 'max-height:90%'
shape vertical vertical

cat > "$work/expected" <<'EXPECTED'
stretch count ok
stretch 0 NEST 400.0,100.0 400.0,80.0 400.0,40.0
stretch 1 NEST 400.0,100.0 400.0,80.0 400.0,40.0
height count ok
height 0 NEST 400.0,100.0 400.0,72.0 400.0,36.0
height 1 NEST 400.0,100.0 400.0,72.0 400.0,36.0
maximum count ok
maximum 0 NEST 400.0,100.0 400.0,72.0 400.0,36.0
maximum 1 NEST 400.0,100.0 400.0,72.0 400.0,36.0
vertical count ok
vertical 0 NEST 40.0,10.0
vertical 1 NEST 40.0,10.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-nested-layout-count-host-test: PASS"
	exit 0
fi
echo "browser-grid-nested-layout-count-host-test: FAIL"
exit 1
