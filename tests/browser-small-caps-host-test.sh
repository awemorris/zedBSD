#!/bin/sh
# Host test: font-variant-caps draws the letters it asks for as smaller capitals, and the lines take their room.
# page.want is Chromium's output.  Last line: browser-small-caps-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-small-caps-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-small-caps-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-small-caps/page.html "$out/"
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf $out/web.ttf
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-small-caps/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
