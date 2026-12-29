#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-editing-ime-context-host-test.c against it, from the top of the tree.
# Last line: browser-editing-ime-context-host-test: PASS or FAIL.
#   sh tests/browser-editing-ime-context-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-editing-ime-context}
mkdir -p "$out/pages"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
build=build/browser-linux
lib=$build/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -I"$build/include" -Iapps/keiland/include tests/browser-editing-ime-context-host-test.c \
    "$build/obj/userland/desktop/browser/shell/threads.o" -lpthread \
    -L"$lib" -lbrowser -lkeiland -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 300 "$out/test" "$out/pages"
