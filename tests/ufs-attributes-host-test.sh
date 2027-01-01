#!/bin/sh
# Builds tests/ufs-attributes-host-test.c and runs its scenarios.
#
#   sh tests/ufs-attributes-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, UFS (default: src/kern/fs/ufs.c of
# TREE) the file system to test, MOUNT (default: src/kern/vfs/mount.c of
# TREE) the mount code, and BUF (default: src/kern/block/buf.c of TREE) the
# buffer cache, and INODE (default: src/kern/vfs/inode.c of TREE) the inode
# code.  mkfs is built for the host and makes the volume.  SCENARIOS
# names the scenarios to run (default: all).  Every one runs even after one
# failed, each in a process of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
UFS=${UFS:-$TREE/src/kern/fs/ufs.c}
MOUNT=${MOUNT:-$TREE/src/kern/vfs/mount.c}
BUF=${BUF:-$TREE/src/kern/block/buf.c}
INODE=${INODE:-$TREE/src/kern/vfs/inode.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-attributes.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The formatter, a volume with the batched journal's room, and one with a snapshot's.
cat > "$WORK/format.c" <<'FORMAT'
#include "ufs-format.h"
#include <fcntl.h>
#include <unistd.h>
int
main(int argc, char **argv)
{
	uint64_t bytes = UINT64_C(33554432);
	int fd;

	if (argc != 2 && argc != 3)
		return 2;
	fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	if (argc == 3)
		return ufs_format_feature_write(fd, bytes) != 0;
	return ufs_format_write(fd, bytes) != 0;
}
FORMAT
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/mkfs" -I"$TREE/include" -idirafter "$TREE/include" \
    "$WORK/format.c" "$TREE/userland/base/mkfs/ufs-format.c" \
    "$TREE/userland/base/mkfs/ufs-super.c" "$TREE/userland/base/mkfs/ufs-endian.c" \
    -o "$WORK/format" >"$WORK/format.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/format.log)"
	exit 1
fi
"$WORK/format" "$WORK/volume.img" || exit 1
"$WORK/format" "$WORK/snapshot.img" snapshot || exit 1

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
    "$UFS" "$BUF" "$TREE/src/kern/block/disk.c" \
    "$TREE/src/kern/block/io.c" "$MOUNT" \
    "$INODE" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
    "$ROOT/tests/ufs-attributes-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in ${SCENARIOS:-$("$WORK/test")}; do
	volume=volume.img
	case $name in
	snapshot-*) volume=snapshot.img ;;
	esac
	if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$name" "$WORK/$volume" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "ufs-attributes-host-test: FAIL"
	exit 1
fi
echo "ufs-attributes-host-test: PASS"
