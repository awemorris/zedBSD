#!/bin/sh
# Builds and runs tests/vm-object-put-host-test.c, with and without the
# checks a test kernel makes.
#
#   sh tests/vm-object-put-host-test.sh [WORKDIR]
#
# TREE (default: the top of this tree) names the tree the kernel source and
# the test are read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-put.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"

# The test reads a kernel source by its path from the top of the tree.
cd "$ROOT" || exit 1

for build in plain checkpoints; do
	set --
	if [ "$build" = checkpoints ]; then
		set -- -DKERN_TEST_CHECKPOINTS
	fi
	if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE "$@" \
	    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vm" \
	    "$TREE/tests/vm-object-put-host-test.c" -o "$WORK/$build" >"$WORK/$build-build.log" 2>&1; then
		echo "BUILD FAILED (see $WORK/$build-build.log)"
		exit 1
	fi
	timeout 60 "$WORK/$build" >"$WORK/$build.log" 2>&1
	status=$?
	echo "$build: $(tail -n 1 "$WORK/$build.log")"
	if [ "$status" -ne 0 ]; then
		echo "FAIL (see $WORK/$build.log)"
		exit 1
	fi
done
exit 0
