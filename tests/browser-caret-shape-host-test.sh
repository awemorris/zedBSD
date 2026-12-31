#!/bin/sh
# Checks caretPositionFromPoint() and caretRangeFromPoint() over an SVG shape and a canvas: the start of the element there.
# Last line: browser-caret-shape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-caret-shape-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-caret-shape-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-caret-shape.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-caret-shape/shape.html" > "$work/shape.log" 2>&1
grep -o 'TT .*' "$work/shape.log" > "$work/shape.got"
if ! diff "$root/tests/browser-caret-shape/shape.want" "$work/shape.got" > "$work/shape.diff"; then
	head -n 12 "$work/shape.diff"
	echo "browser-caret-shape-host-test: FAIL ($work/shape.diff)"
	exit 1
fi
echo "browser-caret-shape-host-test: PASS"
