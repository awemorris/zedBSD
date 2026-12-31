#!/bin/sh
# Checks what stands in the place of var(), env(), attr() and if(), the grammar of attr(), and the pictures an attribute may not name.
# Last line: browser-substitution-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-substitution-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-substitution-text-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-substitution-text.XXXXXX") || exit 1
fi

# The page logs one line a case; Chromium's lines are kept beside it.
timeout 60 "$browser" --run --settle-ms=300 "$root/tests/browser-substitution-text/text.html" > "$work/text.log" 2>&1
grep -o 'TT .*' "$work/text.log" > "$work/text.got"
if ! diff "$root/tests/browser-substitution-text/text.want" "$work/text.got" > "$work/text.diff"; then
	head -n 12 "$work/text.diff"
	echo "browser-substitution-text-host-test: FAIL ($work/text.diff)"
	exit 1
fi
echo "browser-substitution-text-host-test: PASS"
