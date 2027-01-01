#!/bin/sh
# Builds and runs the host check of the game mode at each scale of the output.
#
#   sh tests/wayland-scanout-scale-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-scanout-scale}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-scanout-scale-host-test.c \
    userland/desktop/wayland/scanout-rules.c \
    userland/desktop/wayland/viewport.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/scanout-scale" -pthread -lm
timeout 20 "$WORK/scanout-scale"
