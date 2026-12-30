#!/bin/sh
# Checks the click of a release far from its press: it goes to the nearest element around both, also after a press that
# selected text (the click finds the selection), and none is told twice.  page.want is Chromium's output.
# Last line: browser-click-far-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-click-far-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-click-far-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
steps='down:10,10;move:60,60;up:60,60;down:20,20;move:250,50;up:250,50;down:5,130;move:200,130;up:200,130;down:20,215;move:150,215;up:150,215;down:20,215;move:300,50;up:300,50;down:10,255;move:80,255;up:80,255;down:306,250;move:20,255;up:20,255;click:20,20'
timeout 60 "$browser" --run --steps="$steps" tests/browser-click-far/page.html | sed -n 's/^.*TT /TT /p' > "$out/got"
diff tests/browser-click-far/page.want "$out/got" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
