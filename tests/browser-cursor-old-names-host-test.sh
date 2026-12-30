#!/bin/sh
# Host test: cursor takes the older names of the grab and zoom pointers (-webkit-grab, -webkit-zoom-in and the others).
# page.want is Chromium's output.  Last line: browser-cursor-old-names-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cursor-old-names-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-cursor-old-names-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-cursor-old-names/page.html "$out/"
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-cursor-old-names/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
