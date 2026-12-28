#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-control-compose-ground-host-test.c against it, from the top of
# the tree.  Last line: browser-control-compose-ground-host-test: PASS or FAIL.
#   sh tests/browser-control-compose-ground-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-control-compose-ground}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-control-compose-ground-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test" "$out"
