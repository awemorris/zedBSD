#!/bin/sh
# Builds and runs tests/browser-image-mip-unit-host-test.c under normal,
# ASan+UBSan, and TSan configurations.
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/image-mip-unit.XXXXXX")}
CC=${CC:-clang}
mkdir -p "$WORK"

COMMON_FLAGS="-std=gnu17 -Wall -Wextra -Werror -I$ROOT -I$ROOT/userland/desktop/libbrowser"
SRCS="$ROOT/tests/browser-image-mip-unit-host-test.c $ROOT/userland/desktop/libbrowser/image/decode.c $ROOT/userland/desktop/libbrowser/image/mip.c"

# 1. Normal build.
"$CC" -O2 -g $COMMON_FLAGS $SRCS -lm -lpthread -o "$WORK/unit-normal"
"$WORK/unit-normal"

# 2. ASan + UBSan build.
"$CC" -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $COMMON_FLAGS $SRCS -lm -lpthread -o "$WORK/unit-asan"
"$WORK/unit-asan"

# 3. TSan build (2-thread concurrent downscale publication).
"$CC" -O1 -g -fsanitize=thread -fno-omit-frame-pointer $COMMON_FLAGS $SRCS -lm -lpthread -o "$WORK/unit-tsan"
"$WORK/unit-tsan"

echo "browser-image-mip-unit-host-test: PASS"
