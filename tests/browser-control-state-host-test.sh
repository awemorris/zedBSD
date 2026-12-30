#!/bin/sh
# Checks the states of a control the person's doings alone give: :user-valid and :user-invalid after edits that come back to
# the same value, and :open of a select while its picker shows.
# Last line: browser-control-state-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-state-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-control-state-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-control-state.XXXXXX") || exit 1
fi
failures=0

# Drives a page with the steps of input and compares what it logs (from the last "TT begin" on, when there is one): the case, the page, the steps.
check() {
	timeout 120 "$browser" --run --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} --settle-ms=4000 --steps="$3" \
	    "$root/tests/browser-control-state/$2.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" | awk '/^TT begin/ { n = 0 } { line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' > "$work/$1.got"
	if ! diff "$root/tests/browser-control-state/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check user-validity user-validity 'click:50,20;key:a;key:Backspace;click:50,410;click:50,60;key:a;key:Backspace;click:50,410;click:50,100;key:a;key:Backspace;click:50,410;click:50,140;click:50,410;key:Backspace;click:50,140;key:x;key:Backspace;click:50,410;click:50,20;key:Enter;click:50,410'
check open open 'click:20,310;key:Escape;click:20,310;key:ArrowDown;key:Enter;key:a'

if [ "$failures" -ne 0 ]; then
	echo "browser-control-state-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-control-state-host-test: PASS"
