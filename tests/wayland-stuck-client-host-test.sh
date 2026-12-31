#!/bin/sh
# Builds and runs the host check of ending a client that does not respond:
# a press of its window's close button, the ping that goes unanswered, the
# compositor's notification and the click that ends its process.
#
#   sh tests/wayland-stuck-client-host-test.sh [WORKDIR [SOURCEDIR]]
#
# SOURCEDIR holds userland/desktop/wayland/{toplevel,notify-system}.c to
# build instead of the tree's (a copy to show what the check catches).
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-stuck-client}
SOURCES=${2:-.}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left
# unresolved, and kill is taken over so that no process is ever signalled.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all -Wl,--wrap=kill \
    tests/wayland-stuck-client-host-test.c \
    "$SOURCES/userland/desktop/wayland/toplevel.c" \
    "$SOURCES/userland/desktop/wayland/notify-system.c" \
    -o "$WORK/stuck-client"
"$WORK/stuck-client"
