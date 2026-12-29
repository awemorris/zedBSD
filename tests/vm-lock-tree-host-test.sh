#!/bin/sh
# Builds and runs tests/vm-lock-tree-host-test.c.
#
#   sh tests/vm-lock-tree-host-test.sh [WORKDIR]
#
# Built with the sanitizers and with the count of the nodes a search looks at.
# TREE (default: the top of this tree) names the tree the kernel source is
# read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-lock-tree.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DVM_LOCK_TREE_COUNT_VISITS \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/vm-lock-tree-host-test.c" \
    "$TREE/src/kern/vm/vm-lock-tree.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

ASAN_OPTIONS=detect_leaks=0 timeout 300 "$WORK/test"
