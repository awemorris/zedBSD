#!/bin/sh
# Builds and runs tests/uefi-kernel-load-host-test.c: the UEFI loader's
# reading of the kernel against a fake firmware, with UFS root images made
# by mk/tools/ufs_format.py.
#
#   sh tests/uefi-kernel-load-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-kernel-load.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -fshort-wchar -fno-builtin -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi"
LOADER=$ROOT/bootloader/uefi
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/uefi-kernel-load-host-test.c" \
    "$LOADER/elf64.c" "$LOADER/framebuffer.c" "$LOADER/video.c" "$LOADER/logo.c" \
    "$LOADER/boot-keys.c" "$LOADER/memory-map.c" "$LOADER/memory-map-v6.c" \
    "$LOADER/runtime-map.c" "$LOADER/runtime-pages.c" "$LOADER/volume-discovery.c" \
    "$LOADER/zedbsd-config.c" "$LOADER/root-config.c" \
    "$LOADER/boot-settings.c" "$LOADER/root-copy.c" "$LOADER/menu-files.c" "$LOADER/menu-firmware.c" \
    "$LOADER/menu-keys.c" "$LOADER/menu-wait.c" "$LOADER/menu-save.c" \
    "$LOADER/text-view.c" "$LOADER/machine-facts.c" \
    "$COMMON/gallant-font.c" "$COMMON/boot-mark.c" "$COMMON/text-screen.c" \
    "$COMMON/smbios.c" "$COMMON/start-screen.c" "$LOADER/screen.c" "$LOADER/partitions.c" "$LOADER/disks.c" "$LOADER/disk-model.c" "$LOADER/disk-directory.c" \
    "$LOADER/boot-entries.c" "$LOADER/menu-run.c" \
    "$COMMON/boot-menu.c" "$COMMON/boot-menu-cli.c" "$COMMON/boot-menu-env.c" "$COMMON/boot-menu-disks.c" "$COMMON/ok-list.c" "$COMMON/ok-device.c" "$COMMON/ok-forth.c" "$COMMON/ok-forth-run.c" "$COMMON/ok-line.c" "$COMMON/ok-screen.c" "$COMMON/boot-menu-config.c" \
    "$COMMON/boot-menu-draw.c" "$COMMON/boot-menu-edits.c" "$COMMON/boot-menu-options.c" \
    "$COMMON/boot-menu-recovery.c" \
    "$COMMON/canvas.c" "$COMMON/menu-font.c" "$COMMON/menu-font-data.c" \
    "$COMMON/boot-choice.c" "$COMMON/boot-config-edit.c" "$COMMON/boot-list.c" \
    "$COMMON/logo-path.c" "$COMMON/boot-override.c" "$COMMON/memory-map.c" "$COMMON/ufs-read.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }

# The two root images, each with its own kernel at /boot/vmunix.
for seed in 1 2; do
    mkdir -p "$WORK/root$seed/boot"
    "$WORK/test" --write-kernel "$WORK/root$seed/boot/vmunix" "$seed" || { echo "FAIL: kernel"; exit 1; }
    "$PYTHON" -I -c '
import sys
sys.path.insert(0, sys.argv[1])
import ufs_format
open(sys.argv[3], "wb").write(ufs_format.create(16 * 1024 * 1024, sys.argv[2]))
' "$ROOT/mk/tools" "$WORK/root$seed" "$WORK/root$seed.img" || { echo "FAIL: image"; exit 1; }
done
timeout 60 "$WORK/test" "$WORK/root1.img" "$WORK/root2.img"
STATUS=$?
if [ "$STATUS" -ne 0 ]; then
    echo "test FAILED (status $STATUS)"
    exit 1
fi
