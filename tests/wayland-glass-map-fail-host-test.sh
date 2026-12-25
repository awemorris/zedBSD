#!/bin/sh
# Builds and runs the host check of a glass map that cannot be made
# (userland/desktop/wayland/glass-map.c).  The Vulkan calls are the test's
# own: no device is needed.
#
#   sh tests/wayland-glass-map-fail-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-glass-map-fail}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The maps and the display list; the commands no map's drawing writes are
# left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-glass-map-fail-host-test.c \
    userland/desktop/wayland/glass-map.c \
    userland/desktop/wayland/draw-list.c \
    -o "$WORK/glass-map-fail" -lm
"$WORK/glass-map-fail" >"$WORK/glass-map-fail.log"
