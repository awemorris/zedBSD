#!/bin/sh
# Checks a negative number before an item of a right-to-left list: the minus sign
# is at the marker's right end in every style whose range the number is out of, and
# counts among the two characters of decimal-leading-zero.
# Last line: browser-list-marker-negative-rtl-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-negative-rtl-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-negative-rtl}
name=browser-list-marker-negative-rtl-host-test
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
same roman '<ol dir=rtl start=-3 style="list-style-type:lower-roman"><li>abc<li>x</ol>' '<ol dir=rtl start=-3><li>abc<li>x</ol>'
same zero '<ol dir=rtl start=-3 style="list-style-type:decimal-leading-zero"><li>abc</ol>' '<ol dir=rtl start=-3><li>abc</ol>'
same zero-left '<ol start=-3 style="list-style-type:decimal-leading-zero"><li>abc</ol>' '<ol start=-3><li>abc</ol>'
same sign '<ol dir=rtl start=-3><li>abc</ol>' '<ol dir=rtl style="list-style-type:&quot;.3-&#92;20&quot;"><li>abc</ol>'
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
