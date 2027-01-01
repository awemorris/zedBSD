#!/bin/sh
# Builds tests/wayland-frame-order-host-test.c (when the compositor draws its
# next frame, userland/desktop/wayland/display.c and compose.c) with UBSan, and
# runs it, from the top of the tree.
# Last line: wayland-frame-order-host-test: PASS or FAIL.
#   sh tests/wayland-frame-order-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=wayland-frame-order-host-test
out=${1:-build/tmp/wayland-frame-order}
w=userland/desktop/wayland
mkdir -p "$out"

# compose.c is included by the test.  What these paths do not reach stays
# unresolved, at address 0: a call of one that they come to reach ends the test.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all \
    -no-pie -Wl,--unresolved-symbols=ignore-all -I. -I$w -Iapps/keiland/include \
    tests/wayland-frame-order-host-test.c $w/display.c $w/frame-pace.c $w/draw-list.c $w/output-fault.c $w/subsurface.c $w/viewport.c $w/client-units.c \
    -o "$out/test" -lvulkan -lm -pthread ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test" || { echo "$name: FAIL"; exit 1; }
