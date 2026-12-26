#!/bin/sh
# Builds tests/fat-bad-sector-host-test.c and runs its scenarios.
#
#   sh tests/fat-bad-sector-host-test.sh [WORKDIR [NAME ...]]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, FAT (default: src/kern/fs/fat.c of
# TREE) the driver to test, BUF (default: src/kern/block/buf.c of TREE) the
# buffer cache under it, and DISK (default: src/kern/block/disk.c of TREE) the
# disk layer.  The FAT32 formatter of mkfs is built for the host and makes the
# volume.  Without names every scenario runs, even after one failed, each in a
# process of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
FAT=${FAT:-$TREE/src/kern/fs/fat.c}
BUF=${BUF:-$TREE/src/kern/block/buf.c}
LIMIT_C=${LIMIT_C:-$TREE/src/kern/vfs/shutdown-limit.c}
DISK=${DISK:-$TREE/src/kern/block/disk.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/fat-bad-sector.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# The formatter and the volume: 63 MiB of FAT32, one sector to a cluster.
cat > "$WORK/format.c" <<'EOF'
#include "fat32-format.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int
main(int argc, char **argv)
{
	struct fat32_format_geometry geometry;
	uint64_t bytes = UINT64_C(66060288);
	int fd, error;

	if (argc != 2)
		return 2;
	fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	error = fat32_format_geometry(bytes / 512, 512, 0, 1, &geometry);
	if (error == 0)
		error = fat32_format_write(fd, &geometry);
	if (error != 0)
		printf("format: error %d\n", error);
	else
		printf("cluster %u sectors, data from sector %u\n",
		    geometry.sectors_per_cluster, geometry.data_sector);
	return error != 0;
}
EOF
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/mkfs" -idirafter "$TREE/include" \
    "$WORK/format.c" "$TREE/userland/base/mkfs/fat32-format.c" \
    -o "$WORK/format" >"$WORK/format.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/format.log)"
	exit 1
fi
"$WORK/format" "$WORK/volume.img" || exit 1

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -Wl,--wrap=kern_logf \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
    "$FAT" "$BUF" "$DISK" \
    "$TREE/src/kern/block/io.c" "$TREE/src/kern/vfs/mount.c" \
    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$TREE/src/kern/shutdown.c" "$LIMIT_C" \
    "$ROOT/tests/fat-bad-sector-host-test.c" \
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
	if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$name" "$WORK/volume.img" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "fat-bad-sector-host-test: FAIL"
	exit 1
fi
echo "fat-bad-sector-host-test: PASS"
