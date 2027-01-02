#!/bin/sh
# Builds and runs the host check of the keys that open App Home and the
# system indicator's popup (userland/desktop/wayland/seat.c with
# super-tap.c), under the sanitizers.
#
#   sh tests/wayland-super-key-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-super-key.XXXXXX")
fi

cd "$ROOT"

# The parts the check does not reach are dropped, or left without a body.
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-super-key-host-test.c \
    userland/desktop/wayland/super-tap.c \
    userland/desktop/wayland/typed-character.c \
    -o "$WORK/super-key"
timeout 60 "$WORK/super-key"
