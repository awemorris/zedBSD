#!/bin/sh
# Builds libbrowser for the Linux host and checks same-process iframe pointer
# capture during an active button press and its lifetime cleanup.
# Last line: PASS or FAIL.
#   sh tests/browser-iframe-pointer-capture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-iframe-pointer-capture}
mkdir -p "$out"
out=$(cd "$out" && pwd)
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile CC="${CC:-clang}" -j"${JOBS:-3}" browser > "$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-Iapps/keiland/include -I. \
	tests/browser-iframe-pointer-capture-host-test.c \
	userland/tests/browser-threads/threads-posix.c -lpthread \
	-L"$lib" -lbrowser \
	-Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$PWD/$lib" \
	-o "$out/test" || { echo "FAIL (build)"; exit 1; }
XDG_DATA_HOME="$out" timeout 60 "$out/test" "$out"
