#!/bin/sh
# Checks that what a scroller does not show is left out of the display list (paint/list.c), and that what it shows is drawn as
# when nothing is left out: a shadow, an outline, a large letter and content that reach into the clip from rows far outside it,
# rows that are placed, turned, in columns, upright, after or in a scroller of their own or scrolled across, at several places of the scroll;
# and rows of pictures, controls, cut text, text beside blocks, filters, sticky boxes and snap places.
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

# The rows left out whole: the borders in the list of rows of a kind the lists of applications are made of.
svg='<svg width=24 height=24 viewBox="0 0 24 24"><path d="M4 4h16v16H4z" fill="#36c"/><circle cx=12 cy=12 r=5 fill="#fc3"/></svg>'
img="<img src='data:image/svg+xml,%3Csvg xmlns=%22http://www.w3.org/2000/svg%22 width=%2260%22 height=%2240%22%3E%3Crect width=%2260%22 height=%2240%22 fill=%22teal%22/%3E%3C/svg%3E'>"
count() {
	cut=$("$browser" --dump=paint --width=600 --height=500 "$work/$1-cut.html" | grep -c '#ff123456')
	whole=$("$browser" --dump=paint --width=600 --height=500 "$work/$1-whole.html" | grep -c '#ff123456')
	if [ "$cut" -ge 4 ] && [ "$cut" -le 20 ] && [ "$whole" -ge 200 ]; then
		echo "PASS count $1 $cut $whole"
	else
		echo "FAIL count $1 $cut $whole"
		failed=1
	fi
}
mark='border-bottom: 1px solid #123456'
page mixed '' ".r { height: 50px; $mark }" '<div class=r>row @<p>more</p></div>'
count mixed
page icons '' ".r { height: 50px; $mark }" "<div class=r>$svg row @</div>"
count icons
page images '' ".r { height: 50px; $mark }" "<div class=r>$img row @</div>"
count images
page cutted '' ".r { height: 50px; $mark; display: flex } .t { white-space: nowrap; overflow: hidden; text-overflow: ellipsis }" '<div class=r><div class=t>row @ of a text that is longer than the scroller is wide, so that it ends in an ellipsis</div></div>'
count cutted
page fades '' ".r { height: 50px; $mark; transition: background-color 0.1s }" '<div class=r>row @</div>'
count fades
page relative '' ".r { height: 50px; $mark; position: relative }" '<div class=r>row @</div>'
count relative
same mixed 53,53,900
same icons 53,53,900
same images 53,53,900
same cutted 53,53,900
same fades 53,53,900
same relative 53,53,900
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

# Pictures that pass their boxes, an outline and a control among the rows, and rows of no area with something in them.
page passes '' '.r { height: 50px } .r:nth-child(40) img { width: 60px; height: 40px; overflow: visible; object-fit: none; object-position: 200px -650px }' "<div class=r>$img row @</div>"
same passes 1200
page edge '' '.r { height: 50px } .r:nth-child(40) img { width: 60px; height: 40px; overflow-clip-margin: 900px; object-fit: none; object-position: 200px -650px }' "<div class=r>$img row @</div>"
same edge 1200
page margin '' '.r { height: 50px } .r:nth-child(40) { overflow: clip; overflow-clip-margin: 700px } .r:nth-child(40) p { height: 900px; background: #fee }' '<div class=r>row @<p>more</p></div>'
same margin 2300
page thick '' '.r { height: 50px } .r:nth-child(60) { outline: 900px solid #cfc }' '<div class=r>row @<p>more</p></div>'
same thick 1950
page forms '' '.r { height: 50px }' '<div class=r><input value="v @"> <input type=checkbox checked> <select><option>o @</select> <button>b @</button></div>'
same forms 53,53,900
page flat '' '.r { height: 0 } .r p { height: 30px }' '<div class=r>row @</div><p>after @</p><div class=r><p>in @</p></div>'
same flat 53,900

# Relative rows: one whose filter, shadow or turned content reaches into the clip, ones over and under others, ones with a box placed in them.
page cast '' '.r { height: 50px; position: relative } .r:nth-child(1) { filter: drop-shadow(0 1500px 0 red) } .r:nth-child(2) { box-shadow: 0 1500px 0 blue }' '<div class=r>row @</div>'
same cast 1400
page inner '' '.r { height: 50px; position: relative } .r:nth-child(5) p { transform: translateY(1500px) } .r:nth-child(6) b { position: absolute; top: 1400px } .r:nth-child(7) b { position: relative; top: 1500px }' '<div class=r>row @<p><b>in</b></p></div>'
same inner 1600
page under '' '.r { height: 50px; position: relative } .r:nth-child(3n) { z-index: -1; top: 20px; background: #fee } .r:nth-child(5n) { z-index: 2; top: -30px; background: #eef }' '<div class=r>row @</div>'
same under 53,900
page turned 'position: relative' '#s > div { transform: translateY(-800px) rotate(2deg) } .r { height: 50px; position: relative }' '<div><div class=r>row @</div></div>'
same turned 900

# Relative boxes in a row that stays, and in a box placed out of the scroller.
page held '' '.r { height: 50px } .r:nth-child(10) { position: sticky; top: 0; background: #ffc } .r:nth-child(10) p { position: relative }' '<div class=r>row @<p>more</p></div>'
same held 2500
page beside 'width: 150px; height: 150px' '.r { height: 50px } .r:nth-child(5) b { position: absolute; left: 450px; top: 20px } i { display: block; position: relative }' '<div class=r>row @ <b>out<i>in @</i></b></div>'
same beside 900

# What stays or snaps while the rows pass, a scroller with the look of its own bar, a picture over the rows, and a scroller inside that is moved.
page stays '' '.r { height: 50px } .r:nth-child(10n) { position: sticky; top: 0; background: #ffc } .r:nth-child(10n + 1) { position: sticky; bottom: 0; background: #cff }' '<div class=r>row @<p>more</p></div>'
same stays 53,53,900
same stays 20000
page snaps 'scroll-snap-type: y mandatory' '.r { height: 110px; scroll-snap-align: start; position: relative }' '<div class=r>row @<p>more</p></div>'
same snaps 130,130,900
page bars 'scrollbar-width: thin; scrollbar-color: red blue; border-radius: 40px; padding: 17px' '.r { height: 50px; position: relative }' '<div class=r>row @<p>more</p></div>'
same bars 53,900
page moved '' '.r { height: 120px; overflow: auto; position: relative } .r p { height: 50px; position: relative }' '<div class=r><p>a @</p><p>b</p><p>c</p><p>d</p><p>e</p><p>f</p></div>'
same moved 30,30,300

if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
