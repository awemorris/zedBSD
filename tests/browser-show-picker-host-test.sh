#!/bin/sh
# Checks showPicker() of each type of input from a click's listener: which refuse a readonly input, and that the
# person's action is used up when the picker may open and kept when it is refused.
# Last line: browser-show-picker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-show-picker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-show-picker-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-show-picker.XXXXXX") || exit 1
fi
failures=0

# Drives a page with the steps of input and compares what it logs (from the last "TT begin" on, when there is one): the case, the page, the steps.
check() {
	timeout 120 "$browser" --run --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} --settle-ms=4000 --steps="$3" \
	    "$root/tests/browser-show-picker/$2.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" | awk '/^TT begin/ { n = 0 } { line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' > "$work/$1.got"
	if ! diff "$root/tests/browser-show-picker/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check types types 'click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40;click:40,40'

if [ "$failures" -ne 0 ]; then
	echo "browser-show-picker-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-show-picker-host-test: PASS"
