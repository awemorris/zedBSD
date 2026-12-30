#!/bin/sh
# Builds mediastorage for the host and tests/photos-albums-host-test.c, and
# runs the checks of Photos' album rename, deletion and removal under ASan
# and UBSan, on a library of their own under OUTDIR.
#
#   sh tests/photos-albums-host-test.sh [OUTDIR]
#
# The last line is `photos-albums-host-test: PASS (N checks)` or FAIL; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/photos-albums-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
HOME_DIR=$(mktemp -d "$OUT/home.XXXXXX") || exit 2

cd "$ROOT" || exit 2
U=userland/desktop
M=$U/mediastorage
P=$U/photos
FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -fsanitize=address,undefined -fno-sanitize-recover=all -I$OUT/inc -I. -I$P"

# The media library's program, its import and notice stood in for.
timeout 120 "$CC" $FLAGS -c -DPHOTOS_ALBUMS_STUBS tests/photos-albums-host-test.c -o "$OUT/stubs.o" || exit 2
timeout 120 "$CC" $FLAGS $M/main.c $M/database.c $M/json.c $P/cache-folders.c $P/library.c $P/snapshot.c "$OUT/stubs.o" \
	-o "$OUT/mediastorage" || exit 2

timeout 120 "$CC" $FLAGS tests/photos-albums-host-test.c $P/library.c $P/snapshot.c \
	-o "$OUT/photos-albums-host-test" || exit 2
timeout 300 "$OUT/photos-albums-host-test" "$OUT/mediastorage" "$HOME_DIR"
