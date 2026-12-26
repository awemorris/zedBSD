#!/bin/sh
# Builds and runs tests/vmspace-brk-host-test.c against src/kern/vm/vmspace-unmap.c.
#
#   sh tests/vmspace-brk-host-test.sh [WORKDIR]
#
# TREE (default: top of this worktree) names the tree kernel sources are read
# from; the mutation script points it at a mutated copy.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
CASES=${CASES:-batched-unmap-and-order holes-empty-and-remainder fault-wait-scoping wait-reread-grow wait-reread-shrink-below wait-reread-shrink-all}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$ROOT/build/tmp/vmspace-brk}
mkdir -p "$WORK"

VM=$TREE/src/kern/vm
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/vmspace-brk-host-test.c" \
    "$VM/vmspace.c" "$VM/vmspace-map.c" "$VM/vmspace-region.c" \
    "$VM/vmspace-fault.c" "$VM/vmspace-fork.c" "$VM/vmspace-unmap.c" \
    "$VM/vmspace-metadata.c" "$VM/page-track.c" "$VM/private-page.c" \
    "$VM/reclaim.c" "$VM/vm-data-limit.c" \
    "$VM/vmspace-lock.c" "$VM/vm-lock-table.c" "$VM/vmspace-copy.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	cat "$WORK/build.log"
	exit 1
fi

failed=0
for name in $CASES; do
	ASAN_OPTIONS=detect_leaks=0 timeout 30 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1
	status=$?
	if [ "$status" -ne 0 ]; then
		echo "$name: FAIL (status $status)"
		cat "$WORK/$name.log"
		failed=1
	else
		echo "$name: PASS"
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "vmspace-brk-host-test: FAIL"
	exit 1
fi
echo "vmspace-brk-host-test: PASS"
exit 0
