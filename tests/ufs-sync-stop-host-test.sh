#!/bin/sh
# Builds tests/ufs-sync-stop-host-test.c and runs its scenarios.
#
#   sh tests/ufs-sync-stop-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, UFS (default: src/kern/fs/ufs.c of
# TREE) the file system to test, and MOUNT (default: src/kern/vfs/mount.c of
# TREE) the mount code, and BUF (default: src/kern/block/buf.c of TREE) the
# buffer cache.  mkfs is built for the host and makes the volumes,
# and fsck reads the ones a scenario leaves in a file.  Every scenario runs
# even after one failed, each in a process of its own.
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
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-sync-stop.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The formatter, and one volume of each kind: with the batched journal's
# room, with the tail journal, and a large one for many inodes.
cat > "$WORK/format.c" <<'EOF'
#include "ufs-format.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int
main(int argc, char **argv)
{
	uint64_t bytes = UINT64_C(33554432);
	int fd, error;

	if (argc != 3)
		return 2;
	if (argv[1][0] == 'l')
		bytes = UINT64_C(402653184);
	fd = open(argv[2], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	if (argv[1][0] == 't')
		error = ufs_format_feature_write(fd, bytes);
	else
		error = ufs_format_write(fd, bytes);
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
"$WORK/format" plain "$WORK/plain.img" || exit 1
"$WORK/format" tail "$WORK/tail.img" || exit 1
"$WORK/format" large "$WORK/large.img" || exit 1

if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/fsck" -I"$TREE/include" -idirafter "$TREE/include" \
    "$TREE"/userland/base/fsck/*.c "$TREE/userland/base/mkfs/ufs-super.c" \
    "$TREE/userland/base/mkfs/ufs-endian.c" -o "$WORK/fsck" >"$WORK/fsck.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/fsck.log)"
	exit 1
fi

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -Wl,--wrap=buf_write_pinned -Wl,--wrap=buf_prefetch \
    -Wl,--wrap=buf_writeback_range -Wl,--wrap=buf_unpin \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
    "$UFS" "$BUF" "$TREE/src/kern/block/disk.c" \
    "$TREE/src/kern/block/io.c" "$MOUNT" \
    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
    "$ROOT/tests/ufs-sync-stop-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in ${SCENARIOS:-$("$WORK/test")}; do
	volume=plain
	if [ "$name" = tail ] || [ "$name" = truncate-tail ]; then
		volume=tail
	fi
	case "$name" in
	*-on-tail)
		volume=tail
		;;
	esac
	if [ "$name" = short-backpressure ] || [ "$name" = short-truncate-total ] || [ "$name" = short-map-loop ]; then
		volume=large
	fi
	if DUMP="$WORK/$name.dump" STACKED="$WORK/plain.img" ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$name" "$WORK/$volume.img" >"$WORK/$name.log" 2>&1; then
		if [ -f "$WORK/$name.dump" ] && ! "$WORK/fsck" -n "$WORK/$name.dump" >"$WORK/$name.fsck" 2>&1; then
			echo "$name: FAIL (fsck, see $WORK/$name.fsck)"
			failed=1
		else
			tail -n 1 "$WORK/$name.log"
		fi
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "ufs-sync-stop-host-test: FAIL"
	exit 1
fi
echo "ufs-sync-stop-host-test: PASS"
