#!/bin/sh
# Checks what sees skipped content: innerText and the selection's text have none of it, a selection
# shows the content of content-visibility auto, and a ResizeObserver waits until it is shown.
# Last line: browser-content-visibility-select-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-visibility-select-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-content-visibility-select-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-content-visibility-select.XXXXXX") || exit 1
fi

# Each page logs one line a case; Chromium's lines are kept beside it.
failed=0
for page in text resize; do
	timeout 60 "$browser" --run --settle-ms=5000 "$root/tests/browser-content-visibility-select/$page.html" > "$work/$page.log" 2>&1
	grep -o 'TT .*' "$work/$page.log" > "$work/$page.got"
	if ! diff "$root/tests/browser-content-visibility-select/$page.want" "$work/$page.got" > "$work/$page.diff"; then
		head -n 12 "$work/$page.diff"
		failed=1
	fi
done
if [ $failed -ne 0 ]; then
	echo "browser-content-visibility-select-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-content-visibility-select-host-test: PASS"
