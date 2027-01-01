#!/bin/sh
# Checks that what a scroller does not show is left out of the display list (paint/list.c), and that what it shows is drawn as
# when nothing is left out: a shadow, an outline, a large letter and content that reach into the clip from rows far outside it,
# rows that are placed, turned, in columns, upright, after or in a scroller of their own or scrolled across, at several places of the scroll.
# A page is compared with the same one whose text has an underline offset of its own, which keeps everything in the list.
# Last line: browser-scroller-list-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroller-list-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroller-list}
name=browser-scroller-list-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Writes a page of a name whose scroller has a style, a CSS for its rows, and the markup of one row (@: its number) 200 times.
page() {
	for kind in cut whole; do
		offset=
		[ "$kind" = whole ] && offset='text-underline-offset: 0px;'
		{
			printf '<!DOCTYPE html><meta charset=utf-8><style>body { margin: 0; font: 16px sans-serif } p, h1 { margin: 0 }'
			printf '#s { %s width: 400px; height: 300px; overflow: auto; %s } %s</style><div id=s>' "$offset" "$2" "$3"
			n=0
			while [ "$n" -lt 200 ]; do
				printf '%s' "$4" | sed "s/@/$n/g"
				n=$((n + 1))
			done
			printf '</div>'
		} > "$work/$1-$kind.html"
	done
}

# Compares the pictures of a page's two kinds with the wheel turned by distances (DY[,DY...]), or by one down and one across.
same() {
	turns=--wheel=100,100,$2
	[ $# -ge 3 ] && turns=--steps=wheel:100,100,$2,$3
	for kind in cut whole; do
		timeout 60 "$browser" --run --settle-ms=200 --width=600 --height=500 "$turns" \
		    "--output=$work/$1-$kind.ppm" "$work/$1-$kind.html" > "$work/$1-$kind.log" 2>&1
	done
	if [ -s "$work/$1-cut.ppm" ] && cmp -s "$work/$1-cut.ppm" "$work/$1-whole.ppm"; then
		echo "PASS $1 $2"
	else
		echo "FAIL $1 $2"
		failed=1
	fi
}

# The texts in the list of a page: what is near the scroller's clip, or all.
page rows '' '.r { height: 50px; border-bottom: 1px solid #888 }' '<div class=r>row @ <b>bold</b></div>'
cut=$("$browser" --dump=paint --width=600 --height=500 "$work/rows-cut.html" | grep -c 'row')
whole=$("$browser" --dump=paint --width=600 --height=500 "$work/rows-whole.html" | grep -c 'row')
if [ "$cut" -ge 6 ] && [ "$cut" -le 20 ] && [ "$whole" -ge 200 ]; then
	echo "PASS list $cut $whole"
else
	echo "FAIL list $cut $whole"
	failed=1
fi
same rows 53,53,53
same rows 4000
same rows 20000

# Painting that reaches into the clip from a row far outside it.
page shadow '' '.r { height: 50px } .r:nth-child(1) { box-shadow: 0 1500px 0 red } .r:nth-child(2) { text-shadow: 0 1500px 0 blue }' '<div class=r>row @</div>'
same shadow 1400
page outline '' '.r { height: 50px } .r:nth-child(60) { outline: 900px solid #cfc; }' '<div class=r>row @</div>'
same outline 1950
page letter '' '.r { height: 50px } .r:nth-child(40) { font-size: 900px; line-height: 0 }' '<div class=r>row @</div>'
same letter 1350
page over '' '.r { height: 50px } .r:nth-child(5) p { height: 2000px; background: #fee; margin-top: -40px }' '<div class=r><p>row @</p></div>'
same over 1700
page contained '' '.r { height: 50px } .r:nth-child(5) { contain: layout } .r:nth-child(5) p { height: 2000px; background: #fee }' '<div class=r><p>row @</p></div>'
same contained 1700

# Rows placed, turned, in columns, upright, across, and with a scroller inside.
page placed '' '.r { height: 50px } .r:nth-child(3n) { position: relative; top: 700px } .r:nth-child(7n) { transform: translateY(-900px) }' '<div class=r>row @</div>'
same placed 2500
page columns 'columns: 3' '.r { height: 50px; } p { height: 120px }' '<div class=r><p>row @</p></div>'
same columns 900
page upright 'writing-mode: vertical-rl' '.r { width: 50px }' '<div class=r>row @</div>'
same upright 10
page lines 'writing-mode: vertical-rl' '' '@<br>'
same lines 0 -1500
page across 'display: flex' '.r { flex: none; width: 90px }' '<div class=r>row @</div>'
same across 10
page after '' '.r { height: 50px } .r:nth-child(1) { height: 30px; overflow: auto }' '<div class=r>row @<p>more</p></div>'
same after 200
page inside '' '.r { height: 200px; overflow: auto }' '<div class=r><p>a @</p><p>b</p><p>c</p><p>d</p><p>e</p><p>f</p><p>g</p><p>h</p><p>i</p><p>j</p><p>k</p><p>l</p><p>m</p><p>n</p></div>'
same inside 53,53,53,53,53,53,53,53,53

if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
