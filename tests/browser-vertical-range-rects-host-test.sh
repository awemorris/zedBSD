#!/bin/sh
# Checks the rectangles of a range over a part of the text of vertical lines, in each vertical writing mode.
# page.want is Chromium's output.  Last line: browser-vertical-range-rects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-vertical-range-rects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-vertical-range-rects-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-vertical-range-rects/page.html "$out/"
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf $out/web.ttf
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-vertical-range-rects/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
