#!/bin/sh
# Builds tests/shutdown-lost-media-host-test.c and runs its scenarios.
#
#   sh tests/shutdown-lost-media-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from.  Every scenario runs even after one
# failed, each in a process of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/shutdown-lost-media.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the kernel's test of a medium out of the disk layer.
awk '
/^int$/ { held = $0; next }
held != "" && /^disk_media_status\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$TREE/src/kern/block/disk.c" > "$WORK/disk-media-status.inc"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
    "$TREE/src/kern/shutdown.c" "$TREE/src/kern/vfs/shutdown-limit.c" \
    "$TREE/src/kern/vfs/mount.c" \
    "$TREE/src/kern/block/writeback.c" "$TREE/src/kern/block/io.c" \
    "$ROOT/tests/shutdown-lost-media-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in $("$WORK/test"); do
	if timeout 60 "$WORK/test" "$name" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 FAIL "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "shutdown-lost-media-host-test: FAIL"
	exit 1
fi
echo "shutdown-lost-media-host-test: PASS"
