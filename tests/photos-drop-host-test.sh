#!/bin/sh
# Builds and runs tests/photos-drop-host-test.c: Photos' window code (main.c,
# built into the test) with the dropped files' reading (drop-path.c), under
# ASan and UBSan.  Only what the drop reaches is linked (--gc-sections); the
# rest of Photos' sources are not needed.
#
#   sh tests/photos-drop-host-test.sh [OUTDIR]
#
# The last line is `photos-drop-host-test: PASS (N checks)` or FAIL; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/photos-drop-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
# The host's libwayland-client header declares what main.c names of it.
timeout 120 "$CC" -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$OUT/inc" -I. -I$U/photos \
	tests/photos-drop-host-test.c $U/drop-path/drop-path.c \
	-o "$OUT/photos-drop-host-test" -lm || exit 2
timeout 120 "$OUT/photos-drop-host-test"
