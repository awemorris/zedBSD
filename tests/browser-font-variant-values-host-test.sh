#!/bin/sh
# Host test: the computed values of font-variant, its longhands and font-language-override.
# page.want is Chromium's output.  Last line: browser-font-variant-values-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-variant-values-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-font-variant-values-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-font-variant-values/page.html "$out/"
timeout 60 "$browser" --run "$out/page.html" | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-font-variant-values/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
