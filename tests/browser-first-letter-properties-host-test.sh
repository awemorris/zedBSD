#!/bin/sh
# Checks that a ::first-letter takes the properties of a letter only: no size, place, order or alignment of its own.
# Last line: browser-first-letter-properties-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-first-letter-properties-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-first-letter-properties-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-first-letter-properties.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-first-letter-properties/letter.html" > "$work/letter.log" 2>&1
grep -o 'TT .*' "$work/letter.log" > "$work/letter.got"
if ! diff "$root/tests/browser-first-letter-properties/letter.want" "$work/letter.got" > "$work/letter.diff"; then
	head -n 12 "$work/letter.diff"
	echo "browser-first-letter-properties-host-test: FAIL ($work/letter.diff)"
	exit 1
fi
echo "browser-first-letter-properties-host-test: PASS"
