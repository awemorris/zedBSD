#!/bin/sh
# Checks how deep scripts, sources and data nest in the engine (each program of tests/browser-js-nesting): natives, getters
# and Proxies that call each other, the forms of a source and of a pattern, and JSON.  The nesting is bounded by the C
# stack alone, its end is an error the script catches, and the program goes on.
# Last line: browser-js-nesting-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-nesting}
[ -x "$browser" ] || { echo "browser-js-nesting-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0
for program in tests/browser-js-nesting/*.js; do
	name=$(basename "$program" .js)
	timeout 120 "$browser" --js "$program" > "$work/$name.log" 2>&1
	status=$?
	grep '^FAIL' "$work/$name.log"
	tail -n 1 "$work/$name.log" | cut -c1-200
	if [ "$status" -ne 0 ] || ! grep -q "^$name: PASS\$" "$work/$name.log"; then
		echo "FAIL $name (status $status)"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "browser-js-nesting-host-test: FAIL"
	exit 1
fi
echo "browser-js-nesting-host-test: PASS"
