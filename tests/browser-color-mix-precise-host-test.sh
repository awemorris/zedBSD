#!/bin/sh
# Checks that color-mix() mixes rgb(), hsl() and hwb() colors as they are written, not rounded to 8 bits, a missing component taking the other color's.
# page.want is Chromium's output.  Last line: browser-color-mix-precise-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-color-mix-precise-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-color-mix-precise-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-color-mix-precise/page.html "$out/"
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-color-mix-precise/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
