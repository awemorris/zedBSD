#!/bin/sh
# Builds and runs tests/notes-move-strokes-host-test.c (Notes' document.c,
# journal.c and what they ask for) under ASan and UBSan, from the top of the
# tree.  Last line: notes-move-strokes-host-test: PASS or FAIL.
#   sh tests/notes-move-strokes-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux build with libpdf.so and libz.so (default
# build/browser-linux), built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=notes-move-strokes-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
out="${1:-$tree/build/tmp/notes-move-strokes}"
mkdir -p "$out/data" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
d=userland/desktop

${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -Wl,--gc-sections \
	-I$d/notes -I$d/include -I$d -I. -I"$build_root/include" -Iapps/keiland/include -idirafter include/libc \
	tests/notes-move-strokes-host-test.c $d/notes/document.c $d/notes/journal.c $d/notes/encode.c \
	$d/notes/shape.c $d/notes/geometry.c $d/notes/edit.c \
	-L"$build_root/lib" -lpdf -lz -lm \
	-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/data"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
