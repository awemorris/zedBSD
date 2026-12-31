#!/bin/sh
# Builds and runs tests/uefi-menu-run-host-test.c: the UEFI loader's boot
# menu from the first screen to the kernel, against a fake firmware, with
# UFS root images made by mk/tools/ufs_format.py, some holding a copy of the
# settings; the loader's search for it is counted on its way through.
#
#   sh tests/uefi-menu-run-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
PYTHON=${PYTHON:-/usr/bin/python3}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-menu-run.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -fshort-wchar -fno-builtin -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi -I$ROOT/src"
LOADER=$ROOT/bootloader/uefi
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/uefi-menu-run-host-test.c" \
    "$LOADER/elf64.c" "$LOADER/framebuffer.c" "$LOADER/video.c" "$LOADER/logo.c" \
    "$LOADER/boot-keys.c" "$LOADER/memory-map.c" "$LOADER/memory-map-v6.c" \
    "$LOADER/runtime-map.c" "$LOADER/runtime-pages.c" "$LOADER/volume-discovery.c" \
    "$LOADER/zedbsd-config.c" "$LOADER/root-config.c" \
    "$LOADER/boot-settings.c" "$LOADER/root-copy.c" "$LOADER/menu-files.c" "$LOADER/menu-firmware.c" \
    "$LOADER/menu-keys.c" "$LOADER/menu-wait.c" "$LOADER/menu-save.c" \
    "$LOADER/text-view.c" "$LOADER/machine-facts.c" \
    "$ROOT/src/hal/x86_64/bsp-pcat/handoff-validation.c" "$ROOT/src/drivers/generic/text-draw.c" "$ROOT/src/drivers/platform/pcat/graphics/vgafont.c" \
    "$COMMON/gallant-font.c" "$COMMON/boot-mark.c" "$COMMON/text-screen.c" \
    "$COMMON/smbios.c" "$COMMON/start-screen.c" "$LOADER/screen.c" \
    "$LOADER/partitions.c" "$LOADER/disks.c" "$LOADER/disk-model.c" "$LOADER/disk-directory.c" \
    "$LOADER/boot-entries.c" "$LOADER/menu-run.c" \
    "$COMMON/canvas.c" "$COMMON/menu-font.c" "$COMMON/menu-font-data.c" \
    "$COMMON/boot-choice.c" "$COMMON/boot-config-edit.c" "$COMMON/boot-list.c" \
    "$COMMON/logo-path.c" "$COMMON/boot-override.c" "$COMMON/memory-map.c" "$COMMON/ufs-read.c" \
    "$COMMON/boot-menu.c" "$COMMON/boot-menu-cli.c" "$COMMON/boot-menu-env.c" "$COMMON/boot-menu-disks.c" "$COMMON/ok-list.c" "$COMMON/ok-device.c" "$COMMON/ok-forth.c" "$COMMON/ok-forth-run.c" "$COMMON/ok-line.c" "$COMMON/ok-screen.c" "$COMMON/boot-menu-config.c" \
    "$COMMON/boot-menu-draw.c" "$COMMON/boot-menu-edits.c" "$COMMON/boot-menu-options.c" \
    "$COMMON/boot-menu-recovery.c" \
    -Wl,--wrap=zbl_uefi_root_copy_find \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }

# Two root images with kernels in /boot, and one without /boot.
image() {
    "$PYTHON" -I -c '
import sys
sys.path.insert(0, sys.argv[1])
import ufs_format
open(sys.argv[3], "wb").write(ufs_format.create(4 * 1024 * 1024, sys.argv[2]))
' "$ROOT/mk/tools" "$1" "$2" || { echo "FAIL: image"; exit 1; }
}
mkdir -p "$WORK/root-a/boot" "$WORK/root-b/boot" "$WORK/root-c/etc"
"$WORK/test" --write-kernel "$WORK/root-a/boot/vmunix" 3 || { echo "FAIL: kernel"; exit 1; }
"$WORK/test" --write-kernel "$WORK/root-a/boot/vmunix.old" 4 || { echo "FAIL: kernel"; exit 1; }
"$WORK/test" --write-kernel "$WORK/root-b/boot/vmunix" 5 || { echo "FAIL: kernel"; exit 1; }
echo "nothing" > "$WORK/root-c/etc/note"
image "$WORK/root-a" "$WORK/root-a.img"
image "$WORK/root-b" "$WORK/root-b.img"
image "$WORK/root-c" "$WORK/root-c.img"
mkdir -p "$WORK/copies"
"$WORK/test" --write-copies "$WORK/copies" || { echo "FAIL: copies"; exit 1; }
for tree in "$WORK"/copies/*/; do
    image "${tree%/}" "${tree%/}.img"
done
ASAN_OPTIONS=handle_segv=0:detect_leaks=0 timeout 300 "$WORK/test" "$WORK/root-a.img" "$WORK/root-b.img" "$WORK/root-c.img" "$WORK/copies"
STATUS=$?
if [ "$STATUS" -ne 0 ]; then
    echo "test FAILED (status $STATUS)"
    exit 1
fi
