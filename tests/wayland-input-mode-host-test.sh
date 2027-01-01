#!/bin/sh
# Builds and runs the host checks of the input mode the applications are
# told (userland/desktop/wayland/input-mode.c, input-method.c, text-input.c
# and objects.c) and of the input method's answer to a select
# (userland/desktop/ime/method.c) with ASan and UBSan.
#
#   sh tests/wayland-input-mode-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-input-mode.XXXXXX")
fi

cd "$ROOT"

FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

$CC $FLAGS \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-input-mode-host-test.c \
    userland/desktop/wayland/input-mode.c \
    userland/desktop/wayland/text-input.c \
    userland/desktop/wayland/objects.c \
    userland/desktop/wayland/input-secret.c \
    userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/client-units.c \
    -lm -o "$WORK/input-mode"
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/input-mode" > "$WORK/input-mode.log"

# The input method program answers each select with one language.
mkdir -p "$WORK/inc"
ln -sfn "$ROOT/include/libc/wayland" "$WORK/inc/wayland"
ln -sfn "$ROOT/include/libc/keiland" "$WORK/inc/keiland"
ln -sfn "$ROOT/include/libc/truetype" "$WORK/inc/truetype"
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -I"$WORK/inc" -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/keiland-ime-select-host-test.c -o "$WORK/ime-select"
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/ime-select" > "$WORK/ime-select.log"
