#!/bin/sh
# Checks which events of the mouse, a touch and the keys belong to one interaction (interactionId), the
# count of the interactions, and which event is the first input.
# Last line: browser-event-interaction-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-interaction-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-event-interaction-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-event-interaction.XXXXXX") || exit 1
fi
failures=0

# Drives a page with the steps of input and compares what it logs (from the last "TT begin" on, when there is one): the case, the page, the steps.
check() {
	timeout 120 "$browser" --run --threads ${BROWSER_FONT:+"--font=$BROWSER_FONT"} --settle-ms=12000 --steps="$3" \
	    "$root/tests/browser-event-interaction/$2.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" | awk '/^TT begin/ { n = 0 } { line[n++] = $0 } END { for (i = 0; i < n; i++) print line[i] }' > "$work/$1.got"
	if ! diff "$root/tests/browser-event-interaction/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check count count 'click:40,40;key:Escape'
check mouse-keys order 'move:300,300;move:40,40;click:40,40;down:40,40,m;up:40,40,m;down:40,40,r;up:40,40,r;click:40,160;key:k;key:Tab;key:Space;key:Tab;key:Enter;click:40,340;click:40,400;click:40,460;click:40,40;key:hold+j,Escape'
check touch order 'touch:1,40,100,down;touch:1,40,100,cancel;touch:2,40,100,down;touch:2,40,100,up;tap:2,40,100;touch:3,40,100,down;touch:3,40,100,cancel;key:Escape'
check menu order 'move:40,100;down:40,100,r;key:Escape'
check key-first order 'key:a;click:40,100'

if [ "$failures" -ne 0 ]; then
	echo "browser-event-interaction-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-event-interaction-host-test: PASS"
