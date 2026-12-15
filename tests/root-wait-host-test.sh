#!/bin/sh
# Builds and runs tests/root-wait-host-test.c.
#
#   sh tests/root-wait-host-test.sh [WORKDIR] [MOUNT-C]
#
# MOUNT-C is the mount.c to cut the two root functions from (default
# src/kern/vfs/mount.c; a mutation passes a changed copy).  Nothing is
# removed: WORKDIR defaults to build/tmp/root-wait-test, and is made when
# absent.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/root-wait-test}
SOURCE=${2:-$ROOT/src/kern/vfs/mount.c}
mkdir -p "$WORK"

# Cuts the wait step's macro, then the two functions: from the comment of
# kern_root_mounted to the end of kern_root_wait.
awk '
/^#define ROOT_WAIT_POLL_MS / { print }
/^ \* Reports whether the root file system is mounted and live\./ { printing = 1; print "/*" }
printing { print }
printing && /^kern_root_wait\(/ { in_wait = 1 }
in_wait && /^}/ { exit }
' "$SOURCE" > "$WORK/root-wait.inc"

RES=$(clang -print-resource-dir)
clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$RES/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections \
    -DROOT_TEST_SOURCE=\"$WORK/root-wait.inc\" \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    "$ROOT/tests/root-wait-host-test.c" -Wl,--gc-sections \
    -o "$WORK/root-wait-host-test"
timeout 60 "$WORK/root-wait-host-test"
