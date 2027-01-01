#!/bin/sh
# Builds and runs the host check of a window's units (a fullscreen game's
# window draws in the display's pixels).
#
#   sh tests/wayland-client-units-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-client-units}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-client-units-host-test.c \
    userland/desktop/wayland/surface-outputs.c \
    userland/desktop/wayland/subsurface.c \
    userland/desktop/wayland/viewport.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/client-units" -pthread -lm
timeout 20 "$WORK/client-units"
