#!/bin/sh
# Builds tests/ufs-bad-sector-host-test.c and runs its scenarios.
#
#   sh tests/ufs-bad-sector-host-test.sh [WORKDIR [NAME ...]]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, SHUTDOWN_C (default:
# src/kern/shutdown.c of TREE) the shutdown, BUF (default: src/kern/block/buf.c of
# TREE) the buffer cache to test, and DISK (default: src/kern/block/disk.c of
# TREE) the disk layer, UFS (default: src/kern/fs/ufs.c of TREE) the file
# system, and OBJECT_IO (default: src/kern/vm/object-io.c of TREE) the page
# cache's disk I/O.  mkfs is built for the host and makes the volume.
# Without names every scenario runs, even after one failed, each in a process
# of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
BUF=${BUF:-$TREE/src/kern/block/buf.c}
LIMIT_C=${LIMIT_C:-$TREE/src/kern/vfs/shutdown-limit.c}
SHUTDOWN_C=${SHUTDOWN_C:-$TREE/src/kern/shutdown.c}
DISK=${DISK:-$TREE/src/kern/block/disk.c}
UFS=${UFS:-$TREE/src/kern/fs/ufs.c}
OBJECT_IO=${OBJECT_IO:-$TREE/src/kern/vm/object-io.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-bad-sector.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# The formatter and the volumes: 63 MiB, with 1 KiB fragments.  The second
# has a tail journal and room for a snapshot.
cat > "$WORK/format.c" <<'EOF'
#include "ufs-format.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int
main(int argc, char **argv)
{
	uint64_t bytes = UINT64_C(66060288);
	int fd, error;

	if (argc != 2 && argc != 3)
		return 2;
	fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	if (argc == 3)
		error = ufs_format_feature_write(fd, bytes);
	else
		error = ufs_format_native_write(fd, bytes, 512);
	if (error != 0)
		printf("format: error %d\n", error);
	return error != 0;
}
EOF
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/mkfs" -I"$TREE/include" -idirafter "$TREE/include" \
    "$WORK/format.c" "$TREE/userland/base/mkfs/ufs-format.c" \
    "$TREE/userland/base/mkfs/ufs-super.c" "$TREE/userland/base/mkfs/ufs-endian.c" \
    -o "$WORK/format" >"$WORK/format.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/format.log)"
	exit 1
fi
"$WORK/format" "$WORK/volume.img" || exit 1
"$WORK/format" "$WORK/journal.img" journal || exit 1

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" -I"$TREE/src/kern/vm" \
    "$UFS" "$BUF" "$DISK" "$OBJECT_IO" \
    "$TREE/src/kern/block/io.c" "$TREE/src/kern/vfs/mount.c" \
    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$SHUTDOWN_C" "$LIMIT_C" \
    "$ROOT/tests/ufs-bad-sector-host-test.c" \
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
	image=$WORK/volume.img
	case $name in
	tail-log | snapshot-record) image=$WORK/journal.img ;;
	esac
	if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$name" "$image" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "ufs-bad-sector-host-test: FAIL"
	exit 1
fi
echo "ufs-bad-sector-host-test: PASS"
