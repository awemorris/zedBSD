#!/bin/sh
# Builds tests/loop-detach-host-test.c and runs its scenarios.
#
#   sh tests/loop-detach-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  LOOP (default: src/kern/block/loop.c of this
# tree) names the loop driver to test; the mutation script points it at a
# mutated copy.  Every scenario runs even after one failed, each in a process
# of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
LOOP=${LOOP:-$ROOT/src/kern/block/loop.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/loop-detach.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    "$LOOP" "$ROOT/src/kern/block/buf.c" "$ROOT/src/kern/block/disk.c" \
    "$ROOT/src/kern/block/io.c" "$ROOT/tests/loop-detach-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in $("$WORK/test"); do
	if timeout 60 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "loop-detach-host-test: FAIL"
	exit 1
fi
echo "loop-detach-host-test: PASS"
