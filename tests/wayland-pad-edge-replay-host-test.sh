#!/bin/sh
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host test that replays two fingers at a touch pad's
# edges through the kernel's touch state machine and the compositor's touch
# pad layer, with ASan and UBSan.
set -eu
cd "$(dirname "$0")/.."
out=build/host-tests
mkdir -p "$out"
${CC:-cc} -std=gnu11 -g -O1 -Wall -Wextra -Werror -I. -Iinclude -Isrc \
	-Iuserland/desktop/wayland -Iapps/keiland/include \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	tests/wayland-pad-edge-replay-host-test.c \
	src/drivers/generic/hid-touch.c \
	userland/desktop/wayland/touchpad.c \
	userland/desktop/wayland/pointer-accel.c \
	-o "$out/wayland-pad-edge-replay-host-test" -lm
"$out/wayland-pad-edge-replay-host-test"
