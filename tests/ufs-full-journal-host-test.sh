#!/bin/sh
# Builds tests/ufs-full-journal-host-test.c and runs its scenarios.
#
#   sh tests/ufs-full-journal-host-test.sh [WORKDIR [NAME ...]]
#
# Built with the sanitizers.  TREE names the tree the kernel sources are read
# from and UFS the file system to test; both default to this tree.
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
UFS=${UFS:-$TREE/src/kern/fs/ufs.c}
MOUNT=${MOUNT:-$TREE/src/kern/vfs/mount.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-full-journal.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# Host formatter creating native UFS volumes with or without the mkfs journal record.
cat > "$WORK/format.c" <<'EOF'
#include "ufs-format.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SBLOCK_OFFSET	65536U
#define REQUEST_OFFSET	1248U

int
main(int argc, char **argv)
{
	uint64_t mib;
	uint64_t bytes;
	int64_t req_mib;
	int clear_request;
	uint8_t zero[16];
	int fd;
	int error;

	if (argc != 4)
		return 2;
	mib = (uint64_t)strtoull(argv[1], NULL, 10);
	bytes = mib << 20;
	clear_request = 0;
	req_mib = -1;
	if (strcmp(argv[2], "none") == 0)
		clear_request = 1;
	else
		req_mib = (int64_t)strtoll(argv[2], NULL, 10);

	ufs_format_set_journal_mib(req_mib);
	fd = open(argv[3], O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0)
		return 1;
	error = ufs_format_native_write(fd, bytes, 512U);
	if (error != 0) {
		printf("format: error %d\n", error);
		close(fd);
		return 1;
	}
	if (clear_request) {
		memset(zero, 0, sizeof(zero));
		if (pwrite(fd, zero, sizeof(zero), (off_t)(SBLOCK_OFFSET + REQUEST_OFFSET)) != (ssize_t)sizeof(zero)) {
			close(fd);
			return 1;
		}
	}
	close(fd);
	return 0;
}
EOF
if ! cc -std=gnu11 -O1 -w -I"$TREE" -I"$TREE/userland/base/mkfs" -I"$TREE/include" -idirafter "$TREE/include" \
    "$WORK/format.c" "$TREE/userland/base/mkfs/ufs-format.c" \
    "$TREE/userland/base/mkfs/ufs-super.c" "$TREE/userland/base/mkfs/ufs-endian.c" \
    -o "$WORK/format" >"$WORK/format.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/format.log)"
	exit 1
fi

INCDIR=$("$CC" -print-file-name=include)
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$INCDIR" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
    "$UFS" "$TREE/src/kern/block/buf.c" "$TREE/src/kern/block/disk.c" \
    "$TREE/src/kern/block/io.c" "$MOUNT" \
    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
    "$ROOT/tests/ufs-full-journal-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	cat "$WORK/build.log"
	exit 1
fi

names=$*
if [ -z "$names" ]; then
	names=$("$WORK/test")
fi

failed=0
for name in $names; do
	case $name in
	small-4m)  vol_mib=48;   req=none ;;
	large-16m) vol_mib=160;  req=none ;;
	mkfs-4m)   vol_mib=48;   req=4 ;;
	mkfs-16m)  vol_mib=160;  req=16 ;;
	grow)      vol_mib=160;  req=none ;;
	file-cut | says-why) vol_mib=48; req=none ;;
	mkfs-none) vol_mib=48;   req=0 ;;
	*)
		echo "unknown scenario: $name"
		failed=1
		continue
		;;
	esac
	img="$WORK/$name.img"
	if [ ! -f "$img" ]; then
		if ! "$WORK/format" "$vol_mib" "$req" "$img"; then
			echo "$name: FORMAT FAILED"
			failed=1
			continue
		fi
	fi
	if ASAN_OPTIONS=detect_leaks=0 timeout 240 "$WORK/test" "$name" "$img" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "ufs-full-journal-host-test: FAIL"
	exit 1
fi
echo "ufs-full-journal-host-test: PASS"
