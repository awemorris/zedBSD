#!/bin/sh
# Builds and runs tests/files-task-safety-host-test.c (the file manager's
# task.c, trash.c, mounts.c and clip.c unchanged) under ASan and UBSan, from
# the top of the tree.  Every file the check makes is under a new directory in
# BUILD_DIR, which must be below build/tmp.  Last line: PASS or FAIL.
#   sh tests/files-task-safety-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/files-task-safety}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include -Iuserland/desktop/files \
    tests/files-task-safety-host-test.c \
    userland/desktop/files/task.c \
    userland/desktop/files/trash.c \
    userland/desktop/files/mounts.c \
    userland/desktop/files/clip.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" "$out"
