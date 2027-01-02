#!/bin/sh
# Builds and runs tests/notes-double-press-host-test.c (Notes' main.c with its
# other sources, unchanged) under ASan and UBSan, from the top of the tree.
# Last line: notes-double-press-host-test: PASS or FAIL.
#   sh tests/notes-double-press-host-test.sh [WORK_DIR]
# DESKTOP_BUILD is a Linux build with libkeiland.so, libpdf.so and the
# libraries they need (default build/browser-linux), built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=notes-double-press-host-test
build_root="${DESKTOP_BUILD:-$tree/build/browser-linux}"
out="${1:-$tree/build/tmp/notes-double-press}"
mkdir -p "$out/data" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
d=userland/desktop
n=$d/notes

${CC:-clang} -std=gnu11 -D_GNU_SOURCE ${TEST_FLAGS:-} -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I$n -I$d/libkeiland/ui -I$d/include -I$d -I. -I"$build_root/include" -I"$build_root/gen" -Iapps/keiland/include -idirafter include/libc \
	tests/notes-double-press-host-test.c $n/box.c $n/document.c $n/edit.c $n/encode.c $n/fill.c $n/fill-page.c \
	$n/geometry.c $n/journal.c $n/menu.c $n/picture-file.c $n/render.c $n/save.c $n/shape.c $n/tablet.c \
	$n/touch.c $n/ui.c $n/window.c $d/picture/picture.c $d/picture/png-write.c \
	-Wl,--wrap=notes_box_open,--wrap=notes_box_draw,--wrap=notes_window_box,--wrap=notes_window_box_rect \
	-L"$build_root/lib" -lkeiland -lwayland-client -ltruetype -lpdf -lpng -ljpeg -lgif -lz -l:libvulkan.so.1 -lkeiland-compat -lm \
	-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
if XDG_DATA_HOME="$out/data" timeout 60 "$out/test"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
