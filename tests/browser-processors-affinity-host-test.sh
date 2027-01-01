#!/bin/sh
# Checks that navigator.hardwareConcurrency is the number of processors the
# process may run on, not of those the machine has.
# Last line: browser-processors-affinity-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-processors-affinity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-processors-affinity-host-test
work=${1:-$root/build/tmp/browser-processors-affinity}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
echo '<script>console.log("PROCESSORS " + navigator.hardwareConcurrency);</script>' > "$work/page.html"

# One processor of those allowed here, then all of them.
first=$(taskset -cp $$ | sed 's/.*: *//; s/[-,].*//')
one=$(taskset -c "$first" timeout 60 "$browser" --run --settle-ms=100 "$work/page.html" 2>&1 | sed -n 's/.*PROCESSORS //p')
all=$(timeout 60 "$browser" --run --settle-ms=100 "$work/page.html" 2>&1 | sed -n 's/.*PROCESSORS //p')
echo "on one: $one, on all: $all of $(nproc)"
if [ "$one" = 1 ] && [ "$all" = "$(nproc)" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
