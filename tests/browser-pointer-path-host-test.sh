#!/bin/sh
# Checks where the events of the mouse and of a tap go: each CASE.steps of tests/browser-pointer-path names a page there
# and the steps to run on it, and CASE.want is Chromium's output for them (the page prints its lines with TT).
# Last line: browser-pointer-path-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-pointer-path-host-test.sh [CASE...]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-pointer-path-host-test
pages=tests/browser-pointer-path
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")
[ $# -gt 0 ] || set -- $(cd $pages && ls *.steps | sed 's/\.steps$//')
result=PASS
for case in "$@"; do
	read -r page steps < "$pages/$case.steps"
	timeout 60 "$browser" --run --threads --width=800 --height=600 --settle-ms=4000 --steps="$steps" "$pages/$page" 2>/dev/null | sed -n 's/^.*TT //p' > "$out/$case"
	if diff "$pages/$case.want" "$out/$case"; then
		echo "$case: ok"
	else
		echo "$case: differs"
		result=FAIL
	fi
done
echo "$name: $result"
[ $result = PASS ]
