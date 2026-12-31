#!/bin/sh
# Checks that a relative URL a value gets through var() is the one of the sheet that uses it: the computed values, and the pictures painted.
# Last line: browser-var-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-var-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-var-url-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-var-url.XXXXXX") || exit 1
fi
failures=0

# The computed values.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-var-url/values.html" > "$work/values.log" 2>&1
grep -o 'TT .*' "$work/values.log" > "$work/values.got"
if ! diff "$root/tests/browser-var-url/values.want" "$work/values.got" > "$work/values.diff"; then
	echo "FAIL: values ($work/values.diff)"
	head -n 12 "$work/values.diff"
	failures=$((failures + 1))
fi

# The squares: the pictures of the second sheet's directory are blue, the one named by a path is purple, the document's is red.
timeout 60 "$browser" --run --settle-ms=500 --output="$work/paint.ppm" "$root/tests/browser-var-url/paint.html" > "$work/paint.log" 2>&1
got=$(/usr/bin/python3 -I - "$work/paint.ppm" <<'P'
import sys
data = open(sys.argv[1], 'rb').read()
parts = data.split(None, 4)
width = int(parts[1])
pixels = data[len(data) - width * int(parts[2]) * 3:]
print(' '.join(pixels[(width * (10 + 30 * i) + 10) * 3:][:3].hex() for i in range(8)))
P
)
want='0000ff 0000ff 0000ff 0000ff 0000ff 800080 0000ff ff0000'
if [ "$got" != "$want" ]; then
	echo "FAIL: paint (got $got, want $want)"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "browser-var-url-host-test: FAIL ($failures)"
	exit 1
fi
echo "browser-var-url-host-test: PASS"
