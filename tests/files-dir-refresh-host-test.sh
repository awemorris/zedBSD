#!/bin/sh
# Builds and runs tests/files-dir-refresh-host-test.c against Files' listing.
#
#   sh tests/files-dir-refresh-host-test.sh [OUTDIR]
#
# The last line is `files-dir-refresh: PASS` or `FAIL (N)`; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-dir-refresh-host-test}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2
WORK=$(mktemp -d "$OUT/folder.XXXXXX") || exit 2
cd "$ROOT" || exit 2
F=userland/desktop/files
L=userland/desktop/libkeiland

timeout 120 "$CC" -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation \
	-fsanitize=address,undefined -ffunction-sections -Wl,--gc-sections \
	-Iinclude/libc/keiland/.. -I. -I"$F" -I"$L" -I"$L/ui" -idirafter include/libc \
	tests/files-dir-refresh-host-test.c "$F/dir.c" "$F/work.c" "$F/mime.c" -o "$OUT/test" || exit 2
timeout 60 "$OUT/test" "$WORK"
