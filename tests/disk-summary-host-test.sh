#!/bin/sh
# Builds and runs tests/disk-summary-host-test.c.
#
#   sh tests/disk-summary-host-test.sh [WORKDIR]
#   SUMMARY_C=/path/to/disk-summary.c sh tests/disk-summary-host-test.sh [WORKDIR]
#
# The test runs src/kern/vfs/disk-summary.c, which writes the one line that
# tells what a whole disk is.  SUMMARY_C names another disk-summary.c to build
# instead.  Nothing is removed: WORKDIR defaults to build/tmp/disk-summary.
# The last line is "disk-summary: PASS" or "disk-summary: FAIL (n)".
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/disk-summary}
SUMMARY=${SUMMARY_C:-$ROOT/src/kern/vfs/disk-summary.c}
mkdir -p "$WORK"

RES=$(clang -print-resource-dir)
if ! clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$RES/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vfs" \
    "$ROOT/tests/disk-summary-host-test.c" "$SUMMARY" \
    -o "$WORK/test"; then
	echo "disk-summary: FAIL (did not build)"
	exit 1
fi

exec timeout 60 "$WORK/test"
