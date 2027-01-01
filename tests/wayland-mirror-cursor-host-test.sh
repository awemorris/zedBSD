#!/bin/sh
# Builds and runs the host check of who shows the cursor while a display
# mirrors the desktop.
#
#   sh tests/wayland-mirror-cursor-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-mirror-cursor}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-mirror-cursor-host-test.c \
    userland/desktop/wayland/overlay.c \
    userland/desktop/wayland/overlay-state.c \
    userland/desktop/wayland/bridge.c \
    userland/desktop/wayland/damage.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/mirror-cursor" -pthread -lm
timeout 20 "$WORK/mirror-cursor"
