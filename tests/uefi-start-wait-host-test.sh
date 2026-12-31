#!/bin/sh
# Builds and runs tests/uefi-start-wait-host-test.c: the UEFI loader's first
# screen, its wait for a key and the text it keeps back, against a fake
# firmware with a screen, a key queue and a console.
#
#   sh tests/uefi-start-wait-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# The last line is PASS when every check held.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-start-wait.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -fshort-wchar -fno-builtin -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi -I$ROOT/src"
LOADER=$ROOT/bootloader/uefi
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/uefi-start-wait-host-test.c" \
    "$LOADER/elf64.c" "$LOADER/framebuffer.c" "$LOADER/video.c" "$LOADER/logo.c" \
    "$LOADER/boot-keys.c" "$LOADER/memory-map.c" "$LOADER/memory-map-v6.c" \
    "$LOADER/runtime-map.c" "$LOADER/runtime-pages.c" "$LOADER/volume-discovery.c" \
    "$LOADER/zedbsd-config.c" "$LOADER/root-config.c" \
    "$LOADER/boot-settings.c" "$LOADER/root-copy.c" "$LOADER/menu-files.c" "$LOADER/menu-firmware.c" \
    "$LOADER/menu-keys.c" "$LOADER/menu-wait.c" "$LOADER/menu-save.c" \
    "$LOADER/text-view.c" "$LOADER/machine-facts.c" \
    "$ROOT/src/hal/x86_64/bsp-pcat/handoff-validation.c" "$ROOT/src/drivers/generic/text-draw.c" "$ROOT/src/drivers/platform/pcat/graphics/vgafont.c" \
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
timeout 120 "$WORK/test" || { echo "FAIL"; exit 1; }
