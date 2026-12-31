#!/bin/sh
# Builds and runs tests/music-order-host-test.c with Music's queue
# (userland/desktop/music/order.c) under ASan and UBSan.
#
#   sh tests/music-order-host-test.sh [OUTDIR [ORDER.c]]
#
# The last line is `music-order-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/music-order-host-test}
ORDER=${2:-$ROOT/userland/desktop/music/order.c}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2

cd "$ROOT" || exit 2
timeout 120 "$CC" -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$OUT/inc" -I. -Iuserland/desktop/music \
	tests/music-order-host-test.c "$ORDER" -o "$OUT/music-order-host-test" || exit 2
timeout 120 "$OUT/music-order-host-test"
