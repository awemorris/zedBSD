#!/bin/sh
# Checks where the marker of a list item hangs when floats are beside its first
# line: from the item's edge past the item's own floats, and from the edge of a
# float that was there before the item.
# Last line: browser-list-marker-float-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-float-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-float}
name=browser-list-marker-float-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Draws a body (its text is the second argument) to the picture of a name.
draw()
{
	printf '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 20px; font: 20px/28px sans-serif } ul, ol { margin: 0 }</style>%s\n' "$2" > "$work/$1.html"
	timeout 60 "$browser" --render --settle-ms=200 --width=500 --height=200 --output="$work/$1.ppm" "file://$work/$1.html" > "$work/$1.log" 2>&1
}

# Checks that two bodies are drawn the same, and not as an empty page is.
same()
{
	draw "$1" "$2"
	draw "$1-ref" "$3"
	if ! cmp -s "$work/$1.ppm" "$work/$1-ref.ppm" || cmp -s "$work/$1.ppm" "$work/empty.ppm"; then
		echo "WRONG $1"
		failed=1
	fi
}

draw empty ''
same own '<ul><li><div style="float:left;width:50px;height:20px"></div>abc</ul>' '<ul><li><span style="padding-left:50px">abc</span></ul>'
same own-block '<ul><li><div style="float:left;width:50px;height:20px"></div><p style="margin:0">abc</ul>' '<ul><li><span style="padding-left:50px">abc</span></ul>'
same own-rtl '<ul dir=rtl><li><div style="float:right;width:50px;height:20px"></div>abc</ul>' '<ul dir=rtl><li><span style="padding-right:50px">abc</span></ul>'
same before '<div style="float:left;width:100px;height:60px"></div><ul><li>abc</ul>' '<ul style="margin-left:60px"><li>abc</ul>'
same before-rtl '<div style="float:right;width:100px;height:60px"></div><ul dir=rtl><li>abc</ul>' '<ul dir=rtl style="margin-right:60px"><li>abc</ul>'
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
