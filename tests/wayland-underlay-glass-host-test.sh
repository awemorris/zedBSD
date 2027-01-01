#!/bin/sh
# Builds and runs the host check of what the compositor draws over a video
# below the desktop, and of the box given for what is drawn at the pointer.
# VK_ICD_FILENAMES chooses the device; without one, the software one is asked
# for when it is there.
#
#   sh tests/wayland-underlay-glass-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-underlay-glass}
CC=${CC:-cc}
SOFTWARE=/usr/share/vulkan/icd.d/lvp_icd.json

if [ -z "${VK_ICD_FILENAMES:-}" ] && [ -f "$SOFTWARE" ]; then
	VK_ICD_FILENAMES=$SOFTWARE
	export VK_ICD_FILENAMES
fi

mkdir -p "$WORK"
cd "$ROOT"

# The test takes compose.c, glass.c and plain-bar.c in itself; what the
# drawing does not reach is left unresolved, and a call to it stops the run.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-underlay-glass-host-test.c \
    userland/desktop/wayland/shm.c userland/desktop/wayland/compose-bind.c \
    userland/desktop/wayland/draw-list.c userland/desktop/wayland/batch.c \
    userland/desktop/wayland/glass-map.c userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/shell.c userland/desktop/wayland/cursor.c \
    userland/desktop/wayland/viewport.c userland/desktop/wayland/theme.c \
    userland/desktop/wayland/bridge.c userland/desktop/wayland/overlay.c \
    userland/desktop/wayland/overlay-state.c userland/desktop/wayland/objects.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/underlay-glass" -pthread -lvulkan -lm
LP_NUM_THREADS=3 "$WORK/underlay-glass"
