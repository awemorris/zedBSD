#!/bin/sh
# Builds and runs the host check of the rules of the suspended state (when a
# window is out of sight and for how long before it is told), with ASan and
# UBSan.
#
#   sh tests/wayland-suspended-rules-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-suspended-rules}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I. -Iuserland/desktop/wayland"

mkdir -p "$WORK"
cd "$ROOT"

$CC $FLAGS \
    tests/wayland-suspended-rules-host-test.c \
    userland/desktop/wayland/suspended-rules.c \
    -o "$WORK/suspended-rules"
timeout 20 "$WORK/suspended-rules"
