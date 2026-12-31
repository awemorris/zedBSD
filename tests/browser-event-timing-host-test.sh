#!/bin/sh
# Checks the entries of the events of a real input (PerformanceEventTiming): their times, the thresholds of
# the observers, the buffer, the first input, the target, and that each frame has its own.
# Last line: browser-event-timing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-timing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-event-timing-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-event-timing.XXXXXX") || exit 1
fi
failures=0

# Drives a page with the steps of input and compares what it logs (from the last "TT begin" on, when there is one): the case, the page, the steps.
check() {
	timeout 120 "$browser" --run --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} --settle-ms=4000 --steps="$3" \
	    "$root/tests/browser-event-timing/$2.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" | awk '/^TT begin/ { n = 0 } { line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' > "$work/$1.got"
	if ! diff "$root/tests/browser-event-timing/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check entry entry 'click:40,40;click:40,160;key:k;move:300,300;move:300,310;move:300,320'
check frame frame 'click:40,40;click:40,140;click:40,240;move:300,300'

if [ "$failures" -ne 0 ]; then
	echo "browser-event-timing-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-event-timing-host-test: PASS"
