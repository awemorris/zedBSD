#!/bin/sh
# Checks a formula's parts in a font with a MATH table: the places of the boxes by the table's constants, the sizes of the scripts, math-shift,
# and the italic letters of text-transform: math-auto.
# Last line: browser-mathml-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mathml-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-mathml-font-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-mathml-font.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in boxes values letters family; do
	timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-mathml-font/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-mathml-font/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "browser-mathml-font-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-mathml-font-host-test: PASS"
