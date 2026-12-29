#!/bin/sh
# Builds and runs tests/io-error-passing-host-test.c.
#
#   sh tests/io-error-passing-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from; the mutation script points it at a
# mutated copy.  ONLY, when set, names the scenarios to run.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/io-error-passing.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wl,--wrap=file_io_begin -Wl,--wrap=file_io_end -Wl,--wrap=file_io_transfer \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/vm" \
    "$TREE/src/kern/block/io.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/mount.c" "$TREE/src/kern/vm/object-sync.c" \
    "$ROOT/tests/io-error-passing-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in ${ONLY:-$("$WORK/test")}; do
	if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "io-error-passing-host-test: FAIL"
	exit 1
fi
echo "io-error-passing-host-test: PASS"
exit 0
