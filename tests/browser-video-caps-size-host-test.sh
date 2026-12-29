#!/bin/sh
# Checks which sizes of video the browser asks a layer for (tests/browser-video-caps-size-host-test.c).
# Last line: PASS or FAIL.
#   sh tests/browser-video-caps-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-video-caps-size}
mkdir -p "$out"
# The board alone is built; what it calls outside the functions under test is let go by the linker.
${CC:-cc} -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all -Wl,--gc-sections \
    -Iuserland/desktop/libbrowser -Iapps/keiland/include -I. \
    tests/browser-video-caps-size-host-test.c userland/desktop/libbrowser/view/video.c \
    userland/desktop/libbrowser/base/thread.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
