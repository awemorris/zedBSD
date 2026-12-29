#!/bin/sh
# Builds and runs tests/file-allocation-undo-host-test.c.
#
#   sh tests/file-allocation-undo-host-test.sh [WORKDIR]
#
# FILE_C (default: src/kern/vfs/file.c) names a copy of the source to check
# (the mutation check uses it); it must lie in a tree of its own, since the
# test includes it by the path ../src/kern/vfs/file.c.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
FILE_C=${FILE_C:-$ROOT/src/kern/vfs/file.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/file-allocation-undo.XXXXXX")}
mkdir -p "$WORK/src/kern/vfs" "$WORK/tests"
cp "$ROOT/tests/file-allocation-undo-host-test.c" "$WORK/tests/"
cp "$FILE_C" "$WORK/src/kern/vfs/file.c"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vfs" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections "$WORK/tests/file-allocation-undo-host-test.c" \
    -Wl,--gc-sections -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi
if ! ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" >"$WORK/run.log" 2>&1; then
	echo "file-allocation-undo-host-test: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/run.log"))"
	exit 1
fi
tail -n 1 "$WORK/run.log"
