#!/bin/sh
# Builds libbrowser for the Linux host (apps/mikuscape-linux/Makefile) and runs
# tests/browser-view-scroll-pending-host-test.c against it, from the top of
# the tree.  Last line: PASS or FAIL.
#   sh tests/browser-view-scroll-pending-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-view-scroll-pending}
mkdir -p "$out"
lib=build/mikuscape-linux/lib
make -f apps/mikuscape-linux/Makefile -j4 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iuserland/desktop/include -I. tests/browser-view-scroll-pending-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test" "$out"
