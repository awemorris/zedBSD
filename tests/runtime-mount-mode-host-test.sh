#!/bin/sh
# Builds and runs tests/runtime-mount-mode-host-test.c.
#
#   sh tests/runtime-mount-mode-host-test.sh [WORKDIR] [VFS-C]
#
# The test runs the step of kern_vfs_init() that mounts /tmp, /run, /dev and
# /dev/shm, cut out of VFS-C (default src/kern/vfs/vfs.c), together with the
# tmpfs mount of src/kern/tmpfs/tmpfs.c and inode_setattr() of
# src/kern/vfs/inode.c.  Nothing is removed: WORKDIR defaults to
# build/tmp/runtime-mount-mode, and is made when absent.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/runtime-mount-mode}
VFS=${2:-$ROOT/src/kern/vfs/vfs.c}
mkdir -p "$WORK"

# Cuts the mounting step out of kern_vfs_init().
awk '
/^\t\/\* Mounts \/tmp, \/run, and \/dev,/ { printing = 1 }
printing { print }
printing && /vfs: runtime filesystems mounted/ { exit }
' "$VFS" > "$WORK/mount-step.inc"

# Cuts the function that mounts /run, which the step may call.
awk '
/^static int$/ { held = $0; next }
held != "" && /^vfs_mount_run\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$VFS" > "$WORK/mount-run.inc"

# Cuts the types of a tmpfs mount and the mount itself.
awk '
/^struct tmpfs_xattr \{/ { printing = 1 }
printing { print }
/^struct tmpfs_state \{/ { last = 1 }
last && /^};/ { exit }
' "$ROOT/src/kern/tmpfs/tmpfs.c" > "$WORK/tmpfs-types.inc"
awk '
/^static int$/ { held = $0; next }
held != "" && /^tmpfs_mount_impl\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$ROOT/src/kern/tmpfs/tmpfs.c" > "$WORK/tmpfs-mount.inc"

# Cuts the change of an inode's attributes.
awk '
/^int$/ { held = $0; next }
held != "" && /^inode_setattr\($/ { print held; printing = 1 }
{ held = "" }
printing { print }
printing && /^}/ { exit }
' "$ROOT/src/kern/vfs/inode.c" > "$WORK/inode-setattr.inc"

RES=$(clang -print-resource-dir)
clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$RES/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -I"$ROOT/src/kern/tmpfs" \
    "$ROOT/tests/runtime-mount-mode-host-test.c" \
    -o "$WORK/runtime-mount-mode-host-test"
timeout 60 "$WORK/runtime-mount-mode-host-test"
