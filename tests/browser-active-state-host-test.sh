#!/bin/sh
# Checks :active: what a mouse button, a tap and Space press, the elements around it and the control of a label,
# from when to when, and the styles that hang on it.
# Last line: browser-active-state-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-active-state-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-active-state-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-active-state.XXXXXX") || exit 1
fi
failures=0

# Drives a page with the steps of input and compares what it logs (from the last "TT begin" on, when there is one): the case, the page, the steps.
check() {
	timeout 120 "$browser" --run --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} --settle-ms=4000 --steps="$3" \
	    "$root/tests/browser-active-state/$2.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" | awk '/^TT begin/ { n = 0 } { sub(/ *$/, ""); line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' > "$work/$1.got"
	if ! diff "$root/tests/browser-active-state/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check targets targets 'move:20,10;down:20,10;move:200,300;up:70,10;down:70,10;up:70,10;click:20,50;click:20,90;click:20,130;click:20,170;click:20,210;click:20,250;down:20,50,r;up:20,50,r;down:20,50,m;up:20,50,m'
check styles styles 'move:300,400;down:10,10;move:300,300;up:10,10;down:50,90;up:50,90;down:10,210;up:10,210;down:10,330;up:10,330'
check keys keys 'key:Space;key:Tab;key:Space;key:Tab;key:a;key:Tab;key:Tab;key:Space;key:Tab;key:Space;key:Enter'
check tap tap 'tap:1,20,50;tap:1,20,10'

if [ "$failures" -ne 0 ]; then
	echo "browser-active-state-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-active-state-host-test: PASS"
