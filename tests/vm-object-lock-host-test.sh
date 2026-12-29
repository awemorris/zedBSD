#!/bin/sh
# Builds and runs tests/vm-object-lock-host-test.c.
#
#   sh tests/vm-object-lock-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the mutation script points it at a
# mutated copy.  The test includes object-page.c, found first in TREE.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-lock.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

VM=$TREE/src/kern/vm
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$VM" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/vm-object-lock-host-test.c" \
    "$VM/vm-lock-table.c" "$VM/vm-lock-tree.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

ASAN_OPTIONS=detect_leaks=0 timeout 600 "$WORK/test"
