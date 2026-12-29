#!/bin/sh
# Builds and runs tests/vm-object-sync-host-test.c.
#
#   sh tests/vm-object-sync-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel source and the test are read from; the mutation script
# points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-sync.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

IO_C=$TREE/src/kern/block/io.c
if [ ! -f "$IO_C" ]; then
	IO_C=$ROOT/src/kern/block/io.c
fi
awk '
/^int$/ { held = $0; next }
held != "" && /^io_error_passes\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$IO_C" > "$WORK/io-error-passes.inc"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vm" \
    "$TREE/tests/vm-object-sync-host-test.c" -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi
timeout 60 "$WORK/test" >"$WORK/run.log" 2>&1
status=$?
tail -n 1 "$WORK/run.log"
if [ "$status" -ne 0 ]; then
	echo "FAIL (see $WORK/run.log)"
	exit 1
fi
exit 0
