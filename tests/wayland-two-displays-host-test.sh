#!/bin/sh
# Builds and runs the host check of showing two displays at once on a
# machine that lights an external display beside its built-in panel only.
#
#   sh tests/wayland-two-displays-host-test.sh [WORKDIR [SOURCEDIR]]
#
# SOURCEDIR holds userland/desktop/wayland/{heads,output-switch}.c to build
# instead of the tree's (a copy to show what the check catches).
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-two-displays}
SOURCES=${2:-.}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left
# unresolved; the choice's file goes to the work directory.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-two-displays-host-test.c \
    "$SOURCES/userland/desktop/wayland/heads.c" \
    "$SOURCES/userland/desktop/wayland/output-switch.c" \
    userland/desktop/wayland/displays.c \
    userland/desktop/wayland/plane.c \
    userland/desktop/wayland/rotate.c \
    userland/desktop/wayland/scale.c \
    -o "$WORK/two-displays"
HOME=$WORK timeout 20 "$WORK/two-displays"
