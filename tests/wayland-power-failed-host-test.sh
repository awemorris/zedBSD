#!/bin/sh
# Builds and runs the host check of a Power Off or Restart that does not
# happen: the login screen, the lock screen, the desktop and the Power Off
# dialog come back and say so.
#
#   sh tests/wayland-power-failed-host-test.sh [WORKDIR [SOURCEDIR]]
#
# SOURCEDIR holds userland/desktop/wayland/{greeter,handoff,power-dialog}.c
# to build instead of the tree's (a copy to show what the check catches).
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-power-failed}
SOURCES=${2:-.}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    "-DGREETER_SOURCE=\"$SOURCES/userland/desktop/wayland/greeter.c\"" \
    tests/wayland-power-failed-host-test.c \
    "$SOURCES/userland/desktop/wayland/handoff.c" \
    "$SOURCES/userland/desktop/wayland/power-dialog.c" \
    userland/desktop/wayland/power-layout.c userland/desktop/wayland/lock-key.c \
    userland/desktop/wayland/lock-keypad.c userland/desktop/wayland/lock-swipe.c \
    userland/desktop/wayland/input-secret.c userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/typed-character.c userland/desktop/wayland/text-wrap.c \
    userland/desktop/wayland/pin-words.c \
    -o "$WORK/power-failed" -lm
"$WORK/power-failed"
