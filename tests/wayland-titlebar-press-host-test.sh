#!/bin/sh
# Builds and runs the host check of the first press on a title bar's text
# field (userland/desktop/wayland/titlebar-shell.c, desktop.c, shell.c and
# seat.c) with ASan and UBSan.
#
#   sh tests/wayland-titlebar-press-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-titlebar-press.XXXXXX")
fi

cd "$ROOT"

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-titlebar-press-host-test.c \
    userland/desktop/wayland/shell.c \
    userland/desktop/wayland/display.c \
    userland/desktop/wayland/edge.c \
    userland/desktop/wayland/seat.c \
    userland/desktop/wayland/input-method.c \
    userland/desktop/wayland/text-input.c \
    userland/desktop/wayland/input-secret.c \
    userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/field-text.c \
    userland/desktop/wayland/super-tap.c \
    userland/desktop/wayland/typed-character.c \
    userland/desktop/wayland/game-mode.c \
    userland/desktop/wayland/client-units.c \
    -lm -o "$WORK/titlebar-press"
timeout 120 "$WORK/titlebar-press"
