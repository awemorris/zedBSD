#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-selection-autoscroll-host-test.c against it, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/browser-selection-autoscroll-host-test.sh [BUILD_DIR]
# LIB_DIR names another build of libbrowser to test (nothing is built then).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-selection-autoscroll}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
if [ -n "${LIB_DIR:-}" ]; then
    lib=$LIB_DIR
else
    lib=build/browser-linux/lib
    make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
        { echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
case $lib in
/*) ;;
*) lib=$PWD/$lib ;;
esac
cp userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/web.ttf" || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror ${TEST_CFLAGS:-} \
    -Iapps/keiland/include -I. tests/browser-selection-autoscroll-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
    { echo "FAIL (build)"; exit 1; }
timeout 300 "$out/test" "$out"
