#!/bin/sh
# Checks the rows of a grid that hold items of a vertical writing mode: the least and the most the lines give them,
# percentages of the row, the columns after the rows broke the lines, and lines longer than the viewport.
# Last line: browser-grid-orthogonal-rows-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-orthogonal-rows-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-orthogonal-rows-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-grid-orthogonal-rows.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in rows long; do
	timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-grid-orthogonal-rows/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-grid-orthogonal-rows/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "browser-grid-orthogonal-rows-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-grid-orthogonal-rows-host-test: PASS"
