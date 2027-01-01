#!/bin/sh
# Builds and runs the host check of the game mode beside other displays.
#
#   sh tests/wayland-scanout-heads-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-scanout-heads}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-scanout-heads-host-test.c \
    userland/desktop/wayland/scanout-rules.c \
    userland/desktop/wayland/viewport.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/scanout-heads" -pthread -lm
timeout 20 "$WORK/scanout-heads"
