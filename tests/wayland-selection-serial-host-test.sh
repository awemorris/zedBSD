#!/bin/sh
# Builds and runs the host check of wl_data_device.set_selection and
# zwp_primary_selection_device_v1.set_selection focus and serial handling in
# userland/desktop/wayland/data.c and primary.c with ASan and UBSan.
#
#   sh tests/wayland-selection-serial-host-test.sh [WORKDIR]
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
	WORK=$(mktemp -d "$ROOT/build/tmp/wayland-selection-serial.XXXXXX")
fi

cd "$ROOT"

$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-selection-serial-host-test.c \
    userland/desktop/wayland/data.c \
    userland/desktop/wayland/primary.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/selection-serial"
"$WORK/selection-serial"
