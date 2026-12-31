#!/bin/sh
# Checks null and the priority's letter case in CSSStyleDeclaration.setProperty: null removes the property as an empty value does.
# Last line: browser-style-null-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-style-null-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-style-null-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-style-null.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-style-null/null.html" > "$work/null.log" 2>&1
grep -o 'TT .*' "$work/null.log" > "$work/null.got"
if ! diff "$root/tests/browser-style-null/null.want" "$work/null.got" > "$work/null.diff"; then
	head -n 12 "$work/null.diff"
	echo "browser-style-null-host-test: FAIL ($work/null.diff)"
	exit 1
fi
echo "browser-style-null-host-test: PASS"
