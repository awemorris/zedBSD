#!/bin/sh
# Builds and runs the host check of a screenshot of a desktop turned for its
# panel (userland/desktop/wayland/screenshot.c) with ASan and
# UBSan.
#
#   sh tests/wayland-screenshot-turned-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-screenshot-turned}
CC=${CC:-cc}

mkdir -p "$WORK"
cd "$ROOT"

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-screenshot-turned-host-test.c \
    userland/desktop/wayland/rotate.c \
    -lm -o "$WORK/screenshot-turned"
timeout 60 "$WORK/screenshot-turned"
