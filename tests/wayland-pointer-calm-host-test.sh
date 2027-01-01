#!/bin/sh
# Builds and runs the host check of which moves of the pointer draw a frame
# (userland/desktop/wayland/damage.c and shell.c) with ASan and UBSan.
#
#   sh tests/wayland-pointer-calm-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-pointer-calm}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-pointer-calm-host-test.c \
    userland/desktop/wayland/shell.c \
    userland/desktop/wayland/damage.c \
    userland/desktop/wayland/layout.c \
    userland/desktop/wayland/edge.c \
    userland/desktop/wayland/client-units.c \
    -lm -o "$WORK/pointer-calm"
timeout 60 "$WORK/pointer-calm"
