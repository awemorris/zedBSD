#!/bin/sh
# Checks the memory that scripts take outside the heap (each page of tests/browser-js-memory): that the counters of
# the browser have it, that the collector sees what has gone, and that what is kept takes no more than it should.
# Last line: browser-js-memory-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-memory}
[ -x "$browser" ] || { echo "browser-js-memory-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# check PAGE COUNTER LEAST MOST: runs a page and looks at the last value of a counter.
check() {
	timeout 120 "$browser" --run --stats --settle-ms=10 "tests/browser-js-memory/$1.html" > "$work/$1.log" 2>&1
	value=$(grep -o "$2=[0-9]*" "$work/$1.log" | tail -n 1 | cut -d= -f2)
	if ! grep -q "$1: done" "$work/$1.log" || [ "${value:-0}" -lt "$3" ] || [ "${value:-0}" -gt "$4" ]; then
		echo "FAIL $1 $2=${value:-none}, not $3 to $4"
		failed=1
		return
	fi
	echo "ok $1 $2=$value"
}

check shapes js.shape.bytes 500000 4000000
check code js.code.bytes 3000000 6400000
check paths mem.heap.bytes 1000000 30000000
# Shapes made again for each change of an attribute go before the run ends, so they show in the number of collections and not in the bytes left.
check attributes js.gc.count 1 10
check reactive js.gc.count 1 10
check layout js.shape.bytes 400000 1000000
if [ "$failed" -ne 0 ]; then
	echo "browser-js-memory-host-test: FAIL"
	exit 1
fi
echo "browser-js-memory-host-test: PASS"
