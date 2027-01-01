#!/bin/sh
# Builds and runs tests/wayland-line-order-host-test.c (the order the
# compositor draws a line with Hebrew or Arabic text in) under ASan and UBSan,
# from the top of the tree.  Last line: wayland-line-order: PASS or FAIL.
#   sh tests/wayland-line-order-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/wayland-line-order}
mkdir -p "$work" || exit 1
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -Wl,--gc-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I$d/libkeiland/ui -I$d/include -I$d -I. -idirafter include/libc \
	tests/wayland-line-order-host-test.c $d/wayland/line-order.c $d/libtruetype/bidi.c $d/libtruetype/arabic.c \
	$d/libkeiland/ui/text.c $d/libkeiland/ui/canvas.c $d/libtruetype/[c-z]*.c -lm -o "$work/test" ||
	{ echo "wayland-line-order: FAIL (build)"; exit 1; }
timeout 60 "$work/test" || { echo "wayland-line-order: FAIL"; exit 1; }
echo "wayland-line-order: PASS"
