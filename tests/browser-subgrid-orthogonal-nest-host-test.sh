#!/bin/sh
# Checks that subgrids nested in alternating writing modes, each orthogonal to its parent, are laid out in bounded
# time: the layouts of the grids of 8 and of 20 such levels, counted in the layout profile, stay under a limit, and the
# outer grid has the height its two items (30px by 40px, on the diagonal) or its own style give it.
# Last line: browser-subgrid-orthogonal-nest-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-subgrid-orthogonal-nest-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-subgrid-orthogonal-nest-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-subgrid-orthogonal-nest.XXXXXX") || exit 1
fi

# Writes a page of subgrids nested to a number of levels, vertical and horizontal by turns, in a grid of the tracks and
# the height given; its script tells the outer grid's height.
page() {
	levels=$1
	tracks=$2
	height=$3
	nest='<i style="grid-area:1/1"></i><i style="grid-area:2/2"></i>'
	level=$levels
	while [ "$level" -gt 0 ]; do
		level=$((level - 1))
		mode=vertical-lr
		[ $((level % 2)) -eq 1 ] && mode=horizontal-tb
		nest="<div style=\"display:grid;grid:subgrid/subgrid;grid-area:1/1/3/3;writing-mode:$mode\">$nest</div>"
	done
	cat <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>subgrid-orthogonal-nest</title>
<style>body{margin:0}i{display:block;width:30px;height:40px}</style>
<div style="display:grid;width:400px;${height}grid-template:$tracks">$nest</div>
<script>
console.log('NEST ' + document.body.querySelector('div').getBoundingClientRect().height);
</script>
PAGE
}

# Each depth, with rows as tall as their items and with flexible rows of a grid with a height.
failed=0
limit=100000
for levels in 8 20; do
	for rows in auto fr; do
		case $rows in
		auto) page "$levels" 'auto auto/auto auto' '' > "$work/$rows-$levels.html"; want='NEST 80' ;;
		fr) page "$levels" '1fr 1fr/auto auto' 'height:300px;' > "$work/$rows-$levels.html"; want='NEST 300' ;;
		esac

		# The layouts are counted while none is made again to check a kept one.
		BROWSER_LAYOUT_MEMO_VERIFY=0 BROWSER_LAYOUT_PAR_PROFILE=1 timeout 30 "$browser" --run --settle-ms=300 "$work/$rows-$levels.html" > "$work/$rows-$levels.log" 2>&1
		status=$?
		got=$(grep -o 'NEST .*' "$work/$rows-$levels.log")
		layouts=$(grep -c '^layout-profile: grid' "$work/$rows-$levels.log")
		if [ $status -ne 0 ] || [ "$got" != "$want" ] || [ "$layouts" -eq 0 ] || [ "$layouts" -gt $limit ]; then
			echo "$rows, $levels levels: status $status, $layouts layouts (limit $limit), got '$got' want '$want'"
			failed=1
		fi
	done
done
if [ $failed -ne 0 ]; then
	echo "browser-subgrid-orthogonal-nest-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-subgrid-orthogonal-nest-host-test: PASS"
