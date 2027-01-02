#!/bin/sh
# Builds and runs the host check of a menu opened by a touch pad's tap
# (userland/desktop/wayland/touchpad.c, input.c and menu-shell.c) with ASan
# and UBSan.
#
#   sh tests/wayland-menu-tap-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-menu-tap.XXXXXX")
fi

cd "$ROOT"

FLAGS="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

# The status panel's menus as they are, but for what the check fakes of them (their names set aside here).
OBJECTS=
for name in network bluetooth-bar cloud-bar cloud-words volume power-menu text-wrap; do
	$CC $FLAGS -Wno-format-truncation \
	    -Dkwl_volume_panel_state=real_volume_panel_state \
	    -Dkwl_volume_panel_slide=real_volume_panel_slide \
	    -Dkwl_bluetooth_bar_width=real_bluetooth_bar_width \
	    -c "userland/desktop/wayland/$name.c" -o "$WORK/$name.o"
	OBJECTS="$OBJECTS $WORK/$name.o"
done

# The status panel's drawing, rules and top pages, which call the fakes by their own names.
for name in status-frame status-input status-draw status-rules status-top; do
	$CC $FLAGS -c "userland/desktop/wayland/$name.c" -o "$WORK/$name.o"
	OBJECTS="$OBJECTS $WORK/$name.o"
done

# The rest of the compositor that input.c and menu-shell.c call is not reached by the check.
$CC $FLAGS \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-menu-tap-host-test.c \
    userland/desktop/wayland/touchpad.c userland/desktop/wayland/arrange.c \
    $OBJECTS \
    -o "$WORK/menu-tap"
HOME=$WORK timeout 120 "$WORK/menu-tap"
