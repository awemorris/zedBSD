#!/bin/sh
# Builds and runs tests/notes-zoom-host-test.c (Notes' touch.c with
# libkeiland's scroll and gestures, unchanged) under ASan and UBSan, from the
# top of the tree.  Last line: notes-zoom-host-test: PASS or FAIL.
#   sh tests/notes-zoom-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=notes-zoom-host-test
out=${1:-build/tmp/notes-zoom}
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
d=userland/desktop
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -Wl,--gc-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iapps/keiland/include -I$d/notes -I$d/libkeiland -I$d/libkeiland/ui \
	-I$d/include -I$d -idirafter include/libc \
	tests/notes-zoom-host-test.c $d/notes/touch.c $d/libkeiland/ui/scroll.c \
	$d/libkeiland/scroll.c $d/libkeiland/scroll-pad.c $d/libkeiland/gesture.c $d/libkeiland/motion.c -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
