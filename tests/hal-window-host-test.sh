#!/bin/sh
# Builds and runs tests/hal-window-host-test.c.
#
#   sh tests/hal-window-host-test.sh [WORKDIR]
#
# The test includes src/kern/dev/hal-window.c with the commit books.  It is
# built for each machine whose windows have a shape (KERN_HAL_WINDOW_ARCH 1
# x86_64, 2 arm64, 3 riscv64) and for one that has none (4), with and
# without CONFIG_VM_COMMIT_VERIFY, and as 64-bit code with the sanitizers.
#
# TREE (default: the top of this tree) names the tree the sources and the test
# are read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/hal-window.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
INC=$(clang -print-resource-dir)/include
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

status=0
for arch in 1 2 3 4; do
	for verify in 0 1; do
		def=
		[ "$verify" = 1 ] && def=-DCONFIG_VM_COMMIT_VERIFY=1
		tag="arch$arch-v$verify"
		# shellcheck disable=SC2086
		if ! clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		    -isystem "$INC" -DKERN_UAPI_NATIVE -DKERN_HAL_WINDOW_ARCH=$arch $def $SAN \
		    -ffunction-sections -fdata-sections \
		    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$TREE/include" -I"$TREE/src" \
		    "$TREE/tests/hal-window-host-test.c" -Wl,--gc-sections -o "$WORK/test-$tag" \
		    >"$WORK/build-$tag.log" 2>&1; then
			echo "$tag: BUILD FAILED (see $WORK/build-$tag.log)"
			status=1
			continue
		fi
		if timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1; then
			echo "$tag: PASS"
		else
			echo "$tag: FAIL (see $WORK/run-$tag.log)"
			status=1
		fi
	done
done
[ $status = 0 ] && echo "hal-window-host-test: PASS"
exit $status
