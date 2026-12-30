#!/bin/sh
# Checks what custom properties and attributes that refer to each other in a ring give, and registered ones that wait for each other.
# Last line: browser-substitution-rings-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-substitution-rings-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-substitution-rings-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-substitution-rings.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-substitution-rings/cycle.html" > "$work/cycle.log" 2>&1
grep -o 'TT .*' "$work/cycle.log" > "$work/cycle.got"
if ! diff "$root/tests/browser-substitution-rings/cycle.want" "$work/cycle.got" > "$work/cycle.diff"; then
	head -n 12 "$work/cycle.diff"
	echo "browser-substitution-rings-host-test: FAIL ($work/cycle.diff)"
	exit 1
fi
echo "browser-substitution-rings-host-test: PASS"
