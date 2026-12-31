#!/bin/sh
# Host test: a closure or a direct eval in a parameter's default that reads or writes a parameter with no value yet
# throws a ReferenceError; other uses of the parameters are as before.  page.want is Chromium's output.  Run with the
# JIT on and off, and with every function compiled late.
# Last line: browser-parameter-tdz-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-parameter-tdz-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-parameter-tdz-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-parameter-tdz/page.html "$out/"
failed=0
for setting in "BROWSER_JIT=0" "BROWSER_JIT=2 BROWSER_JIT_BASELINE=1 BROWSER_JIT_OPT=1 BROWSER_JIT_EAGER=1" "BROWSER_JS_LAZY=all"; do
	env $setting timeout 60 "$browser" --run --settle-ms=300 "$out/page.html" | sed -n 's/^.*T //p' > "$out/got"
	diff tests/browser-parameter-tdz/page.want "$out/got" || { echo "$setting: differs"; failed=1; }
done
[ "$failed" -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
