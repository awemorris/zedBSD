#!/bin/sh
# Builds and runs tests/files-folder-size-host-test.c against Files'
# userland/desktop/files/info.c under ASan and UBSan: the adding up of what
# a folder holds (Get Info).
#
#   sh tests/files-folder-size-host-test.sh [OUTDIR]
#
# The last line is `files-folder-size-host-test: PASS` or `FAIL (N)`; exits
# 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-folder-size-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
cp "$ROOT/include/libc/sha2.h" "$OUT/inc/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
F=userland/desktop/files
if ! timeout 120 "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-Wno-maybe-uninitialized -Wno-format-truncation \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$OUT/inc" -I. -I"$F" -Iuserland/desktop/libkeiland/ui \
	-Iuserland/desktop/libkeiland -Iuserland/desktop/libtruetype \
	"$F/info.c" tests/files-folder-size-host-test.c \
	-o "$OUT/files-folder-size-host-test"; then
	echo "files-folder-size-host-test: FAIL (cannot build)"
	exit 2
fi

work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 120 "$OUT/files-folder-size-host-test" "$work_dir"
