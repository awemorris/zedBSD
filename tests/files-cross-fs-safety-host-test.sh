#!/bin/sh
# Builds and runs tests/files-cross-fs-safety-host-test.c (the file manager's
# task.c, trash.c, mounts.c and clip.c unchanged) under ASan and UBSan, from
# the top of the tree.  The check needs two file systems: its files are made
# under BUILD_DIR, which must be below build/tmp, and in a new directory on
# SECOND (/dev/shm unless given).  Nothing is removed afterwards.  Last line:
# PASS, FAIL, or SKIPPED when there is no second file system.
#   sh tests/files-cross-fs-safety-host-test.sh [BUILD_DIR [SECOND]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/files-cross-fs}
second=${2:-/dev/shm}
mkdir -p "$out"
if [ ! -d "$second" ] || [ ! -w "$second" ] ||
    [ "$(stat -c %d "$out")" = "$(stat -c %d "$second")" ]; then
	echo "SKIPPED (no second file system at $second)"
	exit 0
fi
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -Iuserland/desktop/files \
    -Wl,--wrap=fsync -Wl,--wrap=fdatasync \
    tests/files-cross-fs-safety-host-test.c \
    userland/desktop/files/task.c \
    userland/desktop/files/trash.c \
    userland/desktop/files/mounts.c \
    userland/desktop/files/clip.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
far=$(mktemp -d "$second/files-cross-fs.XXXXXX") ||
	{ echo "SKIPPED (no directory on $second)"; exit 0; }
echo "second file system: $far"
timeout 60 "$out/test" "$out" "$far"
