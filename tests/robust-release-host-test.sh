#!/bin/sh
# Builds and runs tests/robust-release-host-test.c with the kernel's
# src/kern/proc/robust-logic.c.
#
#   sh tests/robust-release-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/robust-release.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -DROBUST_RELEASE_TEST_SOURCE="\"$TREE/src/kern/proc/robust.c\"" \
    "$ROOT/tests/robust-release-host-test.c" "$TREE/src/kern/proc/robust-logic.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi
ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" >"$WORK/run.log" 2>&1
status=$?
tail -n 1 "$WORK/run.log"
if [ "$status" -ne 0 ]; then
	echo "FAIL (see $WORK/run.log)"
	exit 1
fi
exit 0
