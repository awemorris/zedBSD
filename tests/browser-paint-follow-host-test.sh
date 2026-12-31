#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-paint-follow-host-test.c against it twice, from the top of
# the tree: with BROWSER_PAINT_FOLLOW=off (the pictures are written) and with
# it on (the pictures are compared).  Last line: PASS or FAIL.
#   sh tests/browser-paint-follow-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-paint-follow}
mkdir -p "$out"
compiler=${CC:-cc}
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j3 CC="$compiler" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-paint-follow-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 200 env BROWSER_PAINT_FOLLOW=off "$out/test" "$out" off || { echo "FAIL"; exit 1; }
timeout 200 env BROWSER_PAINT_FOLLOW=on "$out/test" "$out" on || { echo "FAIL"; exit 1; }
echo PASS
