#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-view-iframe-motion-host-test.c against it, from the top of the
# tree: the movements in an iframe's document are drawn by the view, which
# asks for those drawings itself and stops asking when they end.  Last line:
# PASS or FAIL.
#   sh tests/browser-view-iframe-motion-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-view-iframe-motion}
mkdir -p "$out"
compiler=${CC:-cc}
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j4 CC="$compiler" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-view-iframe-motion-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 300 "$out/test" "$out"
