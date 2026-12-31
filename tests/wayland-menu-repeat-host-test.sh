#!/bin/sh
# Builds and runs the host check of a menu shortcut's repeat
# (userland/desktop/wayland/menu-shell.c) with ASan and UBSan.
#
#   sh tests/wayland-menu-repeat-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-menu-repeat.XXXXXX")
fi

cd "$ROOT"

FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

# The rest of the compositor that menu-shell.c calls is not reached by the check.
$CC $FLAGS \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-menu-repeat-host-test.c \
    -o "$WORK/menu-repeat"
timeout 120 "$WORK/menu-repeat"
