#!/bin/sh
# Builds and runs tests/libkeiland-scroller-host-test.c (libkeiland's
# scroller and the scroll over it) under ASan and UBSan, from the top of the
# tree.  Last line: libkeiland-scroller-host-test: PASS or FAIL.
#   sh tests/libkeiland-scroller-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=libkeiland-scroller-host-test
out=${1:-build/tmp/libkeiland-scroller}
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -Wl,--gc-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-Iapps/keiland/include \
	tests/libkeiland-scroller-host-test.c \
	$d/libkeiland/scroll.c $d/libkeiland/scroll-pad.c $d/libkeiland/ui/scroll.c -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
