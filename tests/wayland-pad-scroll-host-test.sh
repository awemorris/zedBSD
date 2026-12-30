#!/bin/sh
# Checks two fingers' scrolling on a touch pad: the touch pad layer
# (wayland/touchpad.c), its speed's gain (wayland/pointer-accel.c) and the
# carrying out of its actions (wayland/input.c), with the seat faked.
# Last line: wayland-pad-scroll-host-test: PASS or FAIL.
#   sh tests/wayland-pad-scroll-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/wayland-pad-scroll-host-test}
name=wayland-pad-scroll-host-test

mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# The host compiler, and the include paths the compositor's sources are built with.
cc=${CC:-cc}
includes="-I. -Iuserland/desktop/wayland -Iapps/keiland/include"

# input.c is included by the test, so what it does not reach is dropped at the link.
timeout 180 $cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $includes -no-pie \
	-ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-pad-scroll-host-test.c \
	userland/desktop/wayland/touchpad.c \
	userland/desktop/wayland/pointer-accel.c \
	-o "$work/pad-scroll" -lm || { echo "$name: FAIL (build)"; exit 1; }

timeout 60 "$work/pad-scroll" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
