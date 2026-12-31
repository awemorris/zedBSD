#!/bin/sh
# Builds and runs tests/boot-list-host-test.c against
# bootloader/common/boot-list.c and bootloader/common/ufs-read.c.
#
#   sh tests/boot-list-host-test.sh [WORKDIR]
#
# The test program writes a directory tree, mk/tools/ufs_format.py turns it
# into a UFS image, and the test program reads that image.  Nothing is
# removed: without a WORKDIR a new directory is made under build/tmp each
# run, and its path is printed.  A WORKDIR that already holds a tree is
# refused.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-list.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"
$CC $FLAGS "$ROOT/bootloader/common/boot-list.c" "$ROOT/bootloader/common/ufs-read.c" \
    "$ROOT/tests/boot-list-host-test.c" -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
[ ! -e "$WORK/root" ] || { echo "$WORK/root exists"; exit 1; }
timeout 60 "$WORK/test" tree "$WORK/root" || { echo "tree FAILED"; exit 1; }
timeout 60 "$PYTHON" -I -B -c 'import sys
sys.path.insert(0, sys.argv[1])
import ufs_format
image = ufs_format.create(16 * 1024 * 1024, sys.argv[2])
open(sys.argv[3], "wb").write(image)' "$ROOT/mk/tools" "$WORK/root" "$WORK/image" || { echo "image FAILED"; exit 1; }
timeout 120 "$WORK/test" check "$WORK/image" || { echo "test FAILED"; exit 1; }
