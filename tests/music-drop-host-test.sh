#!/bin/sh
# Builds and runs tests/music-drop-host-test.c: Music's window code (main.c,
# built into the test) with its collection (library.c), its queue (order.c)
# and the dropped files' reading (drop-path.c), under ASan and UBSan.  Only
# what the drop reaches is linked (--gc-sections); the rest of Music's
# sources are not needed.  Each run works in a new folder under OUTDIR.
#
#   sh tests/music-drop-host-test.sh [OUTDIR]
#
# The last line is `music-drop-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/music-drop-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
timeout 120 "$CC" -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$OUT/inc" -I. -I$U/music \
	tests/music-drop-host-test.c $U/music/library.c $U/music/order.c \
	$U/drop-path/drop-path.c -o "$OUT/music-drop-host-test" || exit 2
timeout 120 "$OUT/music-drop-host-test" "$work_dir"
