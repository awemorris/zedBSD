#!/bin/sh
# A border of a very great width or length makes a display list of a bounded length: the corner where two such borders meet, a
# corner of a box of borders alone, and the dashes along a side.
# Last line: browser-long-border-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-long-border-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-long-border-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-long-border}
mkdir -p "$work" || exit 1
failed=0

# check WHAT MOST STYLE: the box makes some items, and at most so many.
check() {
	printf '<!DOCTYPE html><style>body{margin:0}</style><div style="%s"></div>' "$3" > "$work/page.html"
	made=$(timeout 60 "$browser" --dump=paint --width=300 --height=200 "$work/page.html" | wc -l)
	if [ "$made" -gt 2 ] && [ "$made" -le "$2" ]; then
		echo "ok: $1 ($made)"
	else
		echo "FAIL: $1 ($made, at most $2)"
		failed=1
	fi
}

check "a corner of an ordinary triangle" 100 "width:0;border-left:20px solid red;border-top:20px solid blue"
check "a corner of two very wide borders" 70000 "height:5px;border-left:1e6px solid red;border-top:1e6px solid blue"
check "a box of very wide borders alone" 70000 "width:0;border:1e6px solid red;border-top-color:blue"
check "the dashes of a very long side" 270000 "height:8e6px;border-left:1px dashed red"
if [ $failed -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
