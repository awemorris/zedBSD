#!/bin/sh
# Host test: the properties a page may set and read back that change nothing on a desktop screen (resize,
# text-rendering, print-color-adjust, -webkit-font-smoothing, forced-color-adjust, empty-cells, text-size-adjust,
# font-optical-sizing): CSS.supports, the specified value, the computed value and inheritance.  page.want is
# Chromium's output.  Last line: browser-hint-properties-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-hint-properties-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-hint-properties-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-hint-properties/page.html "$out/"
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-hint-properties/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
