#!/bin/sh
# Checks that the rectangles of a range hold the boxes of the outermost elements it holds whole (pictures and controls too), and those of its text.
# page.want is Chromium's output.  Last line: browser-range-element-boxes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-range-element-boxes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-range-element-boxes-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-range-element-boxes/page.html "$out/"
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf $out/web.ttf
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-range-element-boxes/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
