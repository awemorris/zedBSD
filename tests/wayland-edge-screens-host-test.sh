#!/bin/sh
# Builds and runs the host check of the swipes from the edges between App
# Home, Wiseview and the desktop, and of what a fullscreen window hears there
# (userland/desktop/wayland/shell.c, home.c, keyboard.c and edge.c) with ASan
# and UBSan.
#
#   sh tests/wayland-edge-screens-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-edge-screens.XXXXXX")
fi

cd "$ROOT"

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-edge-screens-host-test.c \
    userland/desktop/wayland/shell.c \
    userland/desktop/wayland/home.c \
    userland/desktop/wayland/home-grid.c \
    userland/desktop/wayland/edge.c \
    userland/desktop/wayland/game-mode.c \
    userland/desktop/wayland/keyboard.c \
    userland/desktop/wayland/keyboard-layout.c \
    userland/desktop/wayland/layout.c \
    userland/desktop/wayland/client-units.c \
    userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/swipe.c \
    -lm -o "$WORK/edge-screens"
timeout 120 "$WORK/edge-screens"
