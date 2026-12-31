#!/bin/sh
# Checks that a page key stops at every snap position it reaches (page.html), and where a
# scroller on a long snap area rests as its areas change, as Chromium does (rest.html).
# Last line: browser-snap-page-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-snap-page-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-snap-page-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-snap-page.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in rest; do
	timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-snap-page/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-snap-page/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done

# The keys: where the scroll begins, the key, and where it comes to rest.
while read -r from key to; do
	at=$(timeout 60 "$browser" --run --threads --settle-ms=2000 --key="$key,q" "$root/tests/browser-snap-page/page.html?from=$from" 2> /dev/null | grep -o 'TT at .*' | tail -n 1)
	if [ "$at" != "TT at $to" ]; then
		echo "$key from $from: $at, not $to"
		failed=1
	fi
done << EOF
0 PageDown 325
325 PageDown 675
675 PageDown 1175
1500 PageUp 1025
675 PageUp 325
325 ArrowDown 675
0 End 1500
EOF
if [ $failed -ne 0 ]; then
	echo "browser-snap-page-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-snap-page-host-test: PASS"
