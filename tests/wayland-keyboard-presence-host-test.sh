#!/bin/sh
# Checks which input nodes count as a keyboard the person types with, and what
# the clients are told (wayland/input.c, wayland/seat.c).
# Last line: wayland-keyboard-presence-host-test: PASS or FAIL.
#   sh tests/wayland-keyboard-presence-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/wayland-keyboard-presence-host-test}
name=wayland-keyboard-presence-host-test

mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# The host compiler, and the include paths the compositor's sources are built with.
cc=${CC:-cc}
includes="-I. -Iuserland/desktop/wayland -Iapps/keiland/include"

# input.c is included by the test; the parts of the compositor the checked paths do not reach are left unresolved.
timeout 180 $cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $includes -no-pie \
	-ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-keyboard-presence-host-test.c \
	userland/desktop/wayland/seat.c \
	userland/desktop/wayland/client-units.c \
	-o "$work/keyboard-presence" || { echo "$name: FAIL (build)"; exit 1; }

timeout 60 "$work/keyboard-presence" > "$work/output" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
