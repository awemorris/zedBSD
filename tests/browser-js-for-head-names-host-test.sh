#!/bin/sh
# Checks that the object of a for-in or for-of statement finds the names the statement's head declares without a value
# (a ReferenceError), also from its closures and a direct eval, and the names around the statement otherwise.
# page.want is Chromium's output.  Last line: browser-js-for-head-names-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-for-head-names-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-js-for-head-names-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
timeout 60 "$browser" --run tests/browser-js-for-head-names/page.html | sed -n 's/^.*T /T /p' > "$out/got"
diff tests/browser-js-for-head-names/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
