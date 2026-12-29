#!/bin/sh
# Builds tests/wayland-overlay-clip-host-test.c (the video plane's rules on
# rectangles, userland/desktop/wayland/overlay-state.c) with ASan and UBSan,
# and runs it, from the top of the tree.
# Last line: wayland-overlay-clip-host-test: PASS or FAIL.
#   sh tests/wayland-overlay-clip-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=wayland-overlay-clip-host-test
out=${1:-build/tmp/wayland-overlay-clip}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iuserland/desktop/wayland tests/wayland-overlay-clip-host-test.c -o "$out/test" -lm ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
