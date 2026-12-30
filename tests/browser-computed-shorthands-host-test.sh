#!/bin/sh
# Checks the shorthands getComputedStyle puts together: background, border-image, columns, place-content, place-self, marker and the legacy names.
# Last line: browser-computed-shorthands-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-shorthands-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-computed-shorthands-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-computed-shorthands.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-computed-shorthands/shorthands.html" > "$work/shorthands.log" 2>&1
grep -o 'TT .*' "$work/shorthands.log" > "$work/shorthands.got"
if ! diff "$root/tests/browser-computed-shorthands/shorthands.want" "$work/shorthands.got" > "$work/shorthands.diff"; then
	head -n 12 "$work/shorthands.diff"
	echo "browser-computed-shorthands-host-test: FAIL ($work/shorthands.diff)"
	exit 1
fi
echo "browser-computed-shorthands-host-test: PASS"
