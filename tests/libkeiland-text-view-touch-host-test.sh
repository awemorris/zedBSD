#!/bin/sh
# Builds and runs tests/libkeiland-text-view-touch-host-test.c (what a finger
# does with a view of editable text) under ASan and UBSan, from the top of
# the tree.
# Last line: libkeiland-text-view-touch-host-test: PASS or FAIL.
#
#   sh tests/libkeiland-text-view-touch-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
name=libkeiland-text-view-touch-host-test
work=${1:-build/tmp/libkeiland-text-view-touch}
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }
d=userland/desktop
k=$d/libkeiland
# (Symbols of the libraries that are not linked are never reached by the cases.)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iapps/keiland/include -I$k -I$k/ui -I$d/libtruetype -no-pie -Wl,--gc-sections \
	-Wl,--unresolved-symbols=ignore-all \
	"tests/$name.c" $k/ui/ui.c $k/ui/text-touch.c $k/ui/scroll.c $k/scroll.c $k/scroll-pad.c $k/gesture.c $k/motion.c \
	-lm -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/test" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
