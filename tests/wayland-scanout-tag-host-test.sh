#!/bin/sh
# Builds and runs the host check of the tags of lent images.
#
#   sh tests/wayland-scanout-tag-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-scanout-tag}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The compositor's holds and releases of buffers.  The shared header answers
# the image's size itself, so the compositor's own is built under another name.
$CC $FLAGS -Dkwl_buffer_size=objects_buffer_size -c userland/desktop/wayland/objects.c -o "$WORK/objects.o"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-scanout-tag-host-test.c \
    "$WORK/objects.o" \
    userland/desktop/wayland/scanout-rules.c \
    userland/desktop/wayland/viewport.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/scanout-tag" -pthread -lm
timeout 20 "$WORK/scanout-tag"
