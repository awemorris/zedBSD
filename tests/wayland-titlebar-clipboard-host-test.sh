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

FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

# clipboard.c's read, close and free are the test's: it gives a source's text a few bytes at a time, and looks at
# the buffers a text passed through.
$CC $FLAGS -Dread=test_clipboard_read -Dclose=test_clipboard_close -Dfree=test_clipboard_free \
    -c userland/desktop/wayland/clipboard.c -o "$WORK/clipboard.o"

$CC $FLAGS \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-titlebar-clipboard-host-test.c \
    "$WORK/clipboard.o" \
    userland/desktop/wayland/data.c \
    userland/desktop/wayland/field-text.c \
    userland/desktop/wayland/compose-text.c \
    userland/desktop/wayland/edit.c \
    userland/desktop/wayland/primary.c \
    userland/desktop/wayland/client-units.c \
    -lm -o "$WORK/titlebar-clipboard"
timeout 120 "$WORK/titlebar-clipboard" "$WORK/titlebar-clipboard.log"
