#!/bin/sh
# Builds and runs tests/files-random-safety-host-test.c (the file manager's
# actions.c, undo.c, task.c, trash.c, mounts.c and clip.c unchanged) under
# ASan and UBSan, from the top of the tree.  Random operations between two
# file systems with failures put into the system's calls; no file's content
# may be lost.  Files are made in a new directory under BUILD_DIR, which must
# be below build/tmp, and in a new directory on SECOND (/dev/shm unless
# given).  A run that passes removes both; one that fails or is cut off keeps
# them and tells their paths.  They are removed only below /dev/shm or
# build/tmp, so a SECOND elsewhere ends in FAIL.  FILES_RANDOM_SEED,
# FILES_RANDOM_ROUNDS and FILES_RANDOM_FIRST choose the run
# (FILES_RANDOM_TIMEOUT seconds, 120).
# Last line: PASS, FAIL, or SKIPPED when there is no second file system.
#   sh tests/files-random-safety-host-test.sh [BUILD_DIR [SECOND]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/files-random}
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
    -Wl,--wrap=open -Wl,--wrap=read -Wl,--wrap=write -Wl,--wrap=fsync \
    -Wl,--wrap=fdatasync -Wl,--wrap=close -Wl,--wrap=readdir \
    -Wl,--wrap=rename -Wl,--wrap=renameat2 -Wl,--wrap=unlink \
    -Wl,--wrap=mkdir -Wl,--wrap=rmdir \
    tests/files-random-safety-host-test.c \
    tests/files-run-folder.c \
    userland/desktop/files/undo.c \
    userland/desktop/files/task.c \
    userland/desktop/files/trash.c \
    userland/desktop/files/mounts.c \
    userland/desktop/files/clip.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout "${FILES_RANDOM_TIMEOUT:-120}" "$out/test" "$out" "$second"
status=$?
if [ "$status" = 124 ]; then
	echo "FAIL (timed out)"
fi
exit "$status"
