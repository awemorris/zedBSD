#!/bin/sh
# Builds and runs tests/vmspace-protect-host-test.c.
#
#   sh tests/vmspace-protect-host-test.sh [WORKDIR]
#
# Built with the sanitizers, every case in a process of its own.  TREE
# (default: the top of this tree) names the tree the kernel sources are read
# from; the mutation script points it at a mutated copy.  CASES names the
# cases to run (default: all of them).
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
CASES=${CASES:-protection-without-store neighbour-nomem write-only-neighbour-small write-only-neighbour-large remove-access-unmap-fails cow-to-write-only-small cow-to-write-only-large revoke-cow revoke-write-only fork-write-only reclaim-clean reclaim-dirty reclaim-swap-fails reclaim-unmap-fails file-first-store usual-protections fork-then-protect failed-fork-then-protect file-tail-parent-unmaps file-tail-parent-stores file-tail-child-stores file-tail-no-access file-tail-swap-fails file-tail-no-swap file-tail-made-writable-small file-tail-made-writable-large file-tail-read-only unmap-wired fixed-over-wired shared-split-protect shared-split-key shared-split-unmap shared-split-fixed shared-split-file file-split-uncached shared-merge-offset shared-sync hole-read-then-store hole-store-first hole-full hole-short-memory hole-made-writable hole-unmap-meanwhile hole-protect-meanwhile hole-busy hole-prot-refused hole-copyout stored-as-before counted-store-first counted-read-then-store counted-again counted-user-waits counted-hole counted-neighbour uncounted-neighbour revoke-stored uncounted-no-access-sync uncounted-no-access-unmap uncounted-no-access-exit uncounted-read-only-unmap uncounted-read-only-exit uncounted-large uncounted-store-kept uncounted-never-storing uncounted-marked-first uncounted-take-fails uncounted-give-fails counted-loses-store}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vmspace-protect.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

VM=$TREE/src/kern/vm
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/vmspace-protect-host-test.c" \
    "$VM/vmspace.c" "$VM/vmspace-map.c" "$VM/vmspace-region.c" \
    "$VM/vmspace-fault.c" "$VM/vmspace-fork.c" "$VM/vmspace-unmap.c" \
    "$VM/vmspace-metadata.c" "$VM/page-track.c" "$VM/private-page.c" \
    "$VM/reclaim.c" "$VM/vm-data-limit.c" \
    "$VM/vmspace-lock.c" "$VM/vm-lock-table.c" "$VM/vmspace-copy.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in $CASES; do
	ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1
	status=$?
	if [ "$status" -ne 0 ]; then
		echo "$name: FAIL (status $status, see $WORK/$name.log)"
		failed=1
	else
		echo "$name: PASS"
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "vmspace-protect-host-test: FAIL"
	exit 1
fi
echo "vmspace-protect-host-test: PASS"
exit 0
