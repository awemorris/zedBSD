#!/bin/sh
# Checks the AudioContexts of a page kept for Back and Forward (tests/browser-webaudio/kept.html, which goes to
# away.html and comes back): they stand still while the page is away and go on when it is shown again.  On the Linux
# host, as the collector usually runs and as it moves every young cell.  The answers are those of Chromium 156.
# Last line: browser-webaudio-kept-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webaudio-kept-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webaudio-kept}
name=browser-webaudio-kept-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1
failures=0

# Runs the page with the environment the arguments after its name add, and counts its lines.
run() {
	label=$1
	shift
	(cd "$work" && env HOME="$work/home" XDG_DATA_HOME="$work/home" XDG_CONFIG_HOME="$work/home" \
		XDG_CACHE_HOME="$work/home" XDG_RUNTIME_DIR="$work/home" BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 "$@" \
		timeout 120 "$browser" --run --threads --follow=3 --settle-ms=5000 --output=kept.ppm --width=200 --height=200 \
		"$root/tests/browser-webaudio/kept.html" >"$label.log" 2>"$label.err")
	status=$?
	passes=$(grep -c 'WEBAUDIO PASS ' "$work/$label.log")
	fails=$(grep -c 'WEBAUDIO FAIL ' "$work/$label.log")
	ends=$(grep -c 'WEBAUDIO DONE' "$work/$label.log")
	if [ "$status" -eq 0 ] && [ "$passes" -eq 12 ] && [ "$fails" -eq 0 ] && [ "$ends" -eq 1 ]; then
		echo "ok: $label ($passes checks)"
	else
		echo "FAIL: $label (status $status, $passes passed, $fails failed, done $ends)"
		grep 'WEBAUDIO FAIL ' "$work/$label.log"
		failures=$((failures + 1))
	fi
}

run usual
run moving VM_GC_MOVE=64 VM_GC_BODIES=1

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
