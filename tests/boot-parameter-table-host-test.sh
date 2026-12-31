#!/bin/sh
# Builds and runs tests/boot-parameter-table-host-test.c.
#
#   sh tests/boot-parameter-table-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR must be one that
# holds no result of an earlier run.  CC (default clang) builds the test.
#
# The script exits 1 if the build fails or the test does not print its PASS
# line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-parameter-table.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -ffunction-sections -fdata-sections -I$ROOT/include -I$ROOT/src -I$ROOT -DHAL_ARCH_AMD64 -DHAL_BOARD_PCAT -DKERN_USER_ABI_LP64 -DO_EXEC=0x0003 -D_POSIX_C_SOURCE=200809L -include time.h"

for f in "$ROOT/src/kern/boot.c" "$ROOT/src/kern/panic.c" \
    "$ROOT/tests/boot-parameter-table-host-test.c"; do
	if ! $CC $FLAGS -c "$f" -o "$WORK/$(basename "$f" .c).o" >"$WORK/build.log" 2>&1; then
		echo "BUILD FAILED"
		cat "$WORK/build.log"
		exit 1
	fi
done
if ! $CC -fsanitize=address,undefined -Wl,--gc-sections \
    "$WORK/boot.o" "$WORK/panic.o" "$WORK/boot-parameter-table-host-test.o" \
    -o "$WORK/test" >"$WORK/link.log" 2>&1; then
	echo "LINK FAILED"
	cat "$WORK/link.log"
	exit 1
fi
if ! timeout 60 "$WORK/test" | tee "$WORK/run.log"; then
	echo "test FAILED"
	exit 1
fi
if ! tail -n 1 "$WORK/run.log" | grep -q '^boot-parameter-table-host-test: PASS$'; then
	echo "test did not pass"
	exit 1
fi
