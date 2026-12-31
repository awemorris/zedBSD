#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-vertical-caret-host-test.c against it, from the top of the
# tree.  tests/browser-vertical-caret/page.want is what Chromium draws.
# Last line: browser-vertical-caret-host-test: PASS or FAIL.
#   sh tests/browser-vertical-caret-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-vertical-caret-host-test
out=${1:-build/tmp/browser-vertical-caret}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. "tests/$name.c" \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
cp tests/browser-vertical-caret/page.html "$out/page.html"
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/web.ttf"
cp userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf "$out/kana.ttf"
timeout 300 "$out/test" "$out" tests/browser-vertical-caret/page.want
