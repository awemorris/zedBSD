#!/bin/sh
# Builds tests/file-append-chunks-host-test.c and runs its scenarios.
#
#   sh tests/file-append-chunks-host-test.sh [WORKDIR [NAME ...]]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, and FILE_C (default:
# src/kern/vfs/file.c of TREE) the file layer to test.  Each scenario runs in a
# process of its own, even after one failed.
#
# Without names the scenarios the kernel promises to hold run.  append-whole
# and truncate-whole ask that nobody comes between the chunks of one append,
# which is not promised yet; they run only when they are named, and fail.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
FILE_C=${FILE_C:-$TREE/src/kern/vfs/file.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/file-append-chunks.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
TMPDIR=$(cd "$WORK" && pwd)
export TMPDIR
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -c "$ROOT/tests/file-append-chunks-threads.c" -o "$WORK/threads.o" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern" \
    -I"$TREE/src/kern/vfs" -I"$TREE/src/kern/vm" \
    "$FILE_C" "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vm/object-content.c" \
    "$ROOT/tests/file-append-chunks-host-test.c" "$WORK/threads.o" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

names=$*
if [ -z "$names" ]; then
	names=$("$WORK/test")
fi
failed=0
for name in $names; do
	if ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E ' bytes:|FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "file-append-chunks-host-test: FAIL"
	exit 1
fi
echo "file-append-chunks-host-test: PASS"
