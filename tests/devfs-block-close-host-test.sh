#!/bin/sh
# Builds tests/devfs-block-close-host-test.c and runs its scenarios.
#
#   sh tests/devfs-block-close-host-test.sh [WORKDIR [NAME ...]]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from, and DEVFS (default:
# src/kern/dev/devfs.c of TREE) the file block_close(), block_reserve() and
# block_write_cached() and block_discard_gone() (if it has them) are cut out of.  Without names every scenario runs,
# even after one failed, each in a process of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
DEVFS=${DEVFS:-$TREE/src/kern/dev/devfs.c}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/devfs-block-close.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the functions out, from the line of the return type to the closing brace.
if ! SRC=$DEVFS OUT=$WORK/block-close.inc /usr/bin/python3 -I -c '
import os, re
source = open(os.environ["SRC"]).read()
cut = ""
for name in ("block_discard_gone", "block_close", "block_write_cached", "block_reserve"):
    found = re.search(r"^static DEVFS_HIGH (?:int|void)\n" + name + r"\(\n.*?^}\n", source, re.S | re.M)
    if found is None and name not in ("block_discard_gone", "block_write_cached"):
        raise SystemExit(name + " not found")
    if found is not None:
        cut += found.group(0) + "\n"
open(os.environ["OUT"], "w").write(cut)
'; then
	echo "devfs-block-close-host-test: FAIL (extract)"
	exit 1
fi

# A disk of 1 MiB of zeros.
head -c 1048576 /dev/zero > "$WORK/disk.img" || exit 1

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=buf_flusher_hook -Wl,--wrap=shutdown_limit_begin \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" -I"$TREE/src/kern/fs" \
    "$TREE/src/kern/block/buf.c" "$TREE/src/kern/block/disk.c" \
    "$TREE/src/kern/block/io.c" "$TREE/src/kern/vfs/mount.c" \
    "$TREE/src/kern/vfs/inode.c" "$TREE/src/kern/vfs/file.c" \
    "$TREE/src/kern/vfs/namecache.c" "$TREE/src/kern/vfs/quota.c" \
    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
    "$ROOT/tests/devfs-block-close-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "devfs-block-close-host-test: FAIL (build, see $WORK/build.log)"
	exit 1
fi

names=$*
if [ -z "$names" ]; then
	names=$("$WORK/test")
fi
failed=0
for name in $names; do
	if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test" "$name" "$WORK/disk.img" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "devfs-block-close-host-test: FAIL"
	exit 1
fi
echo "devfs-block-close-host-test: PASS"
