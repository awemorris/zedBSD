#!/bin/sh
# Builds and runs the host check of the compositor's screenshots.
#
#   sh tests/wayland-screenshot-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-screenshot}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-screenshot-host-test.c \
    userland/desktop/wayland/lane.c \
    userland/desktop/wayland/threads.c \
    -o "$WORK/screenshot" -pthread
timeout 30 "$WORK/screenshot" "$WORK"
