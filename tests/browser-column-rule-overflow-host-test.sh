#!/bin/sh
# Checks that the lines between columns (column-rule) are drawn between the
# columns past the box's end edge too, as in a box wide enough for all of them.
# Last line: browser-column-rule-overflow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-column-rule-overflow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-column-rule-overflow}
name=browser-column-rule-overflow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Draws a body (its text is the second argument) to the picture of a name.
draw()
{
	printf '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 10px; font: 16px/28px sans-serif }</style>%s\n' "$2" > "$work/$1.html"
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
same ltr '<div style="width:180px;height:28px;column-width:80px;column-gap:20px;column-rule:4px solid red;column-fill:auto;">aa bb cc dd ee ff gg hh ii jj kk ll mm nn oo</div>' '<div style="width:480px;height:28px;column-width:80px;column-gap:20px;column-rule:4px solid red;column-fill:auto;">aa bb cc dd ee ff gg hh ii jj kk ll mm nn oo</div>'
same rtl '<div dir=rtl style="margin-left:300px;width:180px;height:28px;column-width:80px;column-gap:20px;column-rule:4px solid red;column-fill:auto;">aa bb cc dd ee ff gg hh ii jj kk ll mm nn oo</div>' '<div dir=rtl style="width:480px;height:28px;column-width:80px;column-gap:20px;column-rule:4px solid red;column-fill:auto;">aa bb cc dd ee ff gg hh ii jj kk ll mm nn oo</div>'
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
