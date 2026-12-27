#!/bin/sh
# Builds and runs the host check of the clipboard in the title bar's text
# field (userland/desktop/wayland/titlebar-shell.c, clipboard.c, data.c,
# field-text.c and edit.c) with ASan and UBSan.
#
#   sh tests/wayland-titlebar-clipboard-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-titlebar-clipboard.XXXXXX")
fi

cd "$ROOT"

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-titlebar-clipboard-host-test.c \
    userland/desktop/wayland/clipboard.c \
    userland/desktop/wayland/data.c \
    userland/desktop/wayland/field-text.c \
    userland/desktop/wayland/edit.c \
    -lm -o "$WORK/titlebar-clipboard"
timeout 120 "$WORK/titlebar-clipboard" "$WORK/titlebar-clipboard.log"
