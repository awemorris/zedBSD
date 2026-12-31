#!/bin/sh
# Checks the font features halt, palt and pwid across, vhal and vpal down, and font-variant-east-asian: proportional-width:
# the widths, and where the ink is.
# Last line: browser-text-spacing-features-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-spacing-features-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-text-spacing-features
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "$name-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
failures=0

# The pages find the fonts next to them.
"$python" -I "$root/tests/browser-text-spacing-font.py" "$work" || { echo "$name-host-test: FAIL (font)"; exit 1; }
cp "$root/tests/$name/"*.html "$work/" || exit 1

# Compares what a page logs with what is wanted.
check() {
	timeout 120 "$browser" --run --threads --settle-ms=3000 --width=800 --height=600 "$work/$1.html" > "$work/$1.log" 2>&1
	status=$?
	grep -o 'TT .*' "$work/$1.log" > "$work/$1.got"
	if ! diff "$root/tests/$name/$1.want" "$work/$1.got" > "$work/$1.diff"; then
		echo "FAIL: $1 (exit $status, $work/$1.diff)"
		head -n 12 "$work/$1.diff"
		failures=$((failures + 1))
	fi
}

check widths

# Where the ink of a page is along its lines.
timeout 60 "$browser" --run --settle-ms=800 --width=800 --height=600 --output="$work/ink.ppm" "$work/ink.html" > "$work/ink.log" 2>&1
"$python" -I "$root/tests/$name/ink.py" "$work/ink.ppm" > "$work/ink.got"
if ! diff "$root/tests/$name/ink.want" "$work/ink.got" > "$work/ink.diff"; then
	echo "FAIL: ink ($work/ink.diff)"
	head -n 12 "$work/ink.diff"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "$name-host-test: FAIL ($failures)"
	exit 1
fi
echo "$name-host-test: PASS"
