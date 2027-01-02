#!/bin/sh
# Builds and runs tests/keiland-linux-menu-host-test.c, the menus' trees, rows and
# shortcuts of the layer for a plain Wayland compositor (menu-model.c,
# menu-rows.c and menu-keys.c of apps/libkeiland/linux/), under ASan+UBSan, from
# the top of the tree.  The test takes calloc and realloc over (--wrap) to run
# out of memory on demand.  Then tests/keiland-linux-menu-input-host-test.c, the
# menus' input (menu-popup.c and menu-input.c) with stand-ins for the surfaces.
# Last line: PASS or FAIL.
#
#   sh tests/keiland-linux-menu-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
name=keiland-linux-menu-host-test

mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK"
else
	WORK=$(mktemp -d "$ROOT/build/tmp/keiland-linux-menu.XXXXXX")
fi

cd "$ROOT"

FLAGS="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I. -Iapps/keiland/include"

# menu-keys.c also has the keys of open popups, which this test does not link:
# their sections are dropped.
if ! $CC $FLAGS -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=calloc -Wl,--wrap=realloc \
    "tests/$name.c" apps/libkeiland/linux/menu-model.c apps/libkeiland/linux/menu-rows.c apps/libkeiland/linux/menu-keys.c \
    -o "$WORK/test"; then
	echo "$name: FAIL (build)"
	exit 1
fi

if ! timeout 120 "$WORK/test"; then
	echo "$name: FAIL"
	exit 1
fi

input=keiland-linux-menu-input-host-test
if ! $CC $FLAGS \
    "tests/$input.c" apps/libkeiland/linux/menu-popup.c apps/libkeiland/linux/menu-input.c \
    apps/libkeiland/linux/menu-model.c apps/libkeiland/linux/menu-rows.c apps/libkeiland/linux/menu-keys.c \
    -lpthread -o "$WORK/input"; then
	echo "$input: FAIL (build)"
	exit 1
fi

if ! timeout 120 "$WORK/input"; then
	echo "$input: FAIL"
	exit 1
fi
