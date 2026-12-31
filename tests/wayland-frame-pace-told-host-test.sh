#!/bin/sh
# Builds tests/wayland-frame-pace-told-host-test.c (which telling a window's
# commit answers, userland/desktop/wayland/compose.c) with ASan and UBSan,
# and runs it, from the top of the tree.
# Last line: wayland-frame-pace-told-host-test: PASS or FAIL.
#   sh tests/wayland-frame-pace-told-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=wayland-frame-pace-told-host-test
out=${1:-build/tmp/wayland-frame-pace-told}
w=userland/desktop/wayland
mkdir -p "$out"

# compose.c is included by the test; what these paths do not reach stays unresolved.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -no-pie -Wl,--unresolved-symbols=ignore-all -I. -I$w -Iapps/keiland/include \
    tests/wayland-frame-pace-told-host-test.c $w/frame-pace.c $w/draw-list.c $w/output-fault.c \
    -o "$out/test" -lvulkan -lm -pthread ||
	{ echo "$name: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$out/test"
