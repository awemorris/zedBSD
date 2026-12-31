#!/bin/sh
# Builds and runs tests/uefi-disks-host-test.c: the UEFI loader's table of
# the disks, the model of a disk and the reading of a directory, against a
# fake firmware, with a UFS image made by mk/tools/ufs_format.py.
#
#   sh tests/uefi-disks-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  A WORKDIR that already holds a
# tree is refused.  CC (default clang) builds it.  The last line is PASS when
# every check held.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-disks.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -fshort-wchar -fno-builtin -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi"
LOADER=$ROOT/bootloader/uefi
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/uefi-disks-host-test.c" \
    "$LOADER/disks.c" "$LOADER/disk-model.c" "$LOADER/disk-directory.c" \
    "$LOADER/partitions.c" "$LOADER/volume-discovery.c" \
    "$COMMON/ok-device.c" "$COMMON/ufs-read.c" "$COMMON/boot-list.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }

# The tree of the UFS volume the directory is read from.
[ ! -e "$WORK/root" ] || { echo "$WORK/root exists"; exit 1; }
mkdir -p "$WORK/root/etc/sub"
printf '127.0.0.1\n' > "$WORK/root/etc/hosts"
printf 'abc' > "$WORK/root/etc/rc.conf"
printf 'broke' > "$WORK/root/etc/broken"
printf 'in sub\n' > "$WORK/root/etc/sub/deep"
ln -s hosts "$WORK/root/etc/link"
printf 'content' > "$WORK/root/file.txt"
timeout 60 "$PYTHON" -I -B -c 'import sys
sys.path.insert(0, sys.argv[1])
import ufs_format
open(sys.argv[3], "wb").write(ufs_format.create(4 * 1024 * 1024, sys.argv[2]))' "$ROOT/mk/tools" "$WORK/root" "$WORK/image" || { echo "image FAILED"; echo "FAIL"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$WORK/image" || { echo "test FAILED"; echo "FAIL"; exit 1; }
