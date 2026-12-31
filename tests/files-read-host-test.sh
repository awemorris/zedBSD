#!/bin/sh
# Builds and runs tests/files-read-host-test.c against Files' readings done
# away from the window's thread, under ASan and UBSan.
#
#   sh tests/files-read-host-test.sh [OUTDIR]
#
# The last line is `files-read: PASS` or `FAIL (N)`; exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-read-host-test}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2
WORK=$(mktemp -d "$OUT/folder.XXXXXX") || exit 2
cd "$ROOT" || exit 2
F=userland/desktop/files
L=userland/desktop/libkeiland

timeout 120 "$CC" -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -pthread \
	-fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -Wl,--gc-sections \
	-Iinclude/libc/keiland/.. -I. -I"$F" -I"$L" -I"$L/ui" -idirafter include/libc \
	-Wl,--wrap=lstat,--wrap=stat,--wrap=opendir,--wrap=readdir \
	tests/files-read-host-test.c "$F/dir.c" "$F/mime.c" "$F/work.c" "$F/read.c" "$F/mounts.c" \
	-o "$OUT/test" || exit 2
timeout 120 "$OUT/test" "$WORK"
