#!/bin/sh
# Builds tests/wayland-frame-pace-host-test.c (the judging of the windows'
# answers to the frame callbacks, userland/desktop/wayland/frame-pace.c) with
# ASan and UBSan, and runs it, from the top of the tree.
# Last line: wayland-frame-pace-host-test: PASS or FAIL.
#   sh tests/wayland-frame-pace-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=wayland-frame-pace-host-test
out=${1:-build/tmp/wayland-frame-pace}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iuserland/desktop/wayland tests/wayland-frame-pace-host-test.c userland/desktop/wayland/frame-pace.c -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 60 "$out/test"
