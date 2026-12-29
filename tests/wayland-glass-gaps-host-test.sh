#!/bin/sh
# Builds and runs the host check of what shows between the glass cards of a
# window (panels.c, glass.c), on the host's Vulkan device.
# VK_ICD_FILENAMES chooses the device; without one, the software one is asked
# for when it is there.
#
#   sh tests/wayland-glass-gaps-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-glass-gaps}
CC=${CC:-cc}
SOFTWARE=/usr/share/vulkan/icd.d/lvp_icd.json

if [ -z "${VK_ICD_FILENAMES:-}" ] && [ -f "$SOFTWARE" ]; then
	VK_ICD_FILENAMES=$SOFTWARE
	export VK_ICD_FILENAMES
fi

mkdir -p "$WORK"
cd "$ROOT"

# The compositor's drawing of shapes, its cutting, its clipping and its display
# list; what the shapes do not reach is left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-glass-gaps-host-test.c \
    userland/desktop/wayland/glass.c userland/desktop/wayland/damage.c \
    userland/desktop/wayland/compose-bind.c userland/desktop/wayland/draw-list.c userland/desktop/wayland/panels.c \
    -o "$WORK/glass-gaps" -pthread -lvulkan -lm
LP_NUM_THREADS=3 "$WORK/glass-gaps"
