#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-fullscreen-leave-frame-host-test.c against it, from the top of
# the tree: the frames a view commits when its window leaves a page's full
# screen.  Last line: PASS or FAIL.
#   sh tests/browser-fullscreen-leave-frame-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-fullscreen-leave-frame}
mkdir -p "$out"
compiler=${CC:-cc}
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j3 CC="$compiler" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-fullscreen-leave-frame-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test" "$out"
