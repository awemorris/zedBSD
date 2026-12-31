#!/bin/sh
# Checks size containment and contain-intrinsic-size on replaced elements, in blocks, flex and
# grid containers, and on form controls, against the sizes Chromium gives them.
# Last line: browser-contain-replaced-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-contain-replaced-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-contain-replaced-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-contain-replaced.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in replaced items controls far; do
	timeout 60 "$browser" --run --settle-ms=1500 "$root/tests/browser-contain-replaced/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-contain-replaced/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "browser-contain-replaced-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-contain-replaced-host-test: PASS"
