#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The host check of the time a touch pad's reports are judged by: the input
# thread and the touch pad layer are the compositor's own, the clock and the
# pad are the test's.
#
# usage: sh tests/wayland-pad-time-host-test.sh [WORKDIR]

set -u
cd "$(dirname "$0")/.." || exit 1
root=$(pwd)
work=${1:-$root/build/tmp/wayland-pad-time-host-test}
name=wayland-pad-time-host-test

mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# The host compiler, and the include paths the compositor's sources are built with.
cc=${CC:-cc}
includes="-I. -Iuserland/desktop/wayland -Iapps/keiland/include"

timeout 180 $cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $includes \
	-fsanitize=address,undefined \
	tests/wayland-pad-time-host-test.c \
	userland/desktop/wayland/input-thread.c \
	userland/desktop/wayland/touchpad.c \
	userland/desktop/wayland/cursor-box.c \
	userland/desktop/wayland/plane.c \
	userland/desktop/wayland/pointer-accel.c \
	-o "$work/pad-time" -pthread -lm || { echo "$name: FAIL (build)"; exit 1; }

ASAN_OPTIONS=detect_leaks=0 timeout 60 "$work/pad-time" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
