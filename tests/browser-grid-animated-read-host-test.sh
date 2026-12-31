#!/bin/sh
# Checks the grid tracks of an element with an animation or a transition read by getComputedStyle before anything else of the page:
# the tracks and the places of the items have the animation, and the layout the read made keeps it.  Then the transitions of lists
# with repeats, line names, minmax() and automatic repeats, on grid containers and on other elements, read again and after the
# shared values were swept, and of a list with line names in a frame whose cascade is made again for style sheets that come.
# Last line: browser-grid-animated-read-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-animated-read-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-animated-read-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-grid-animated-read.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in first block written sheets; do
	timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-grid-animated-read/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-grid-animated-read/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "browser-grid-animated-read-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-grid-animated-read-host-test: PASS"
