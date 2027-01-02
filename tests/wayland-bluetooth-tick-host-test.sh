#!/bin/sh
# Builds and runs the host check of what a change of the Bluetooth state draws
# again (userland/desktop/wayland/bluetooth-shell.c and bluetooth-bar.c), under
# the sanitizers.
#
#   sh tests/wayland-bluetooth-tick-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-bluetooth-tick-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-bluetooth-tick-host-test.c \
	userland/desktop/wayland/bluetooth-bar.c \
	-o "$out/bluetooth-tick"
timeout 60 "$out/bluetooth-tick"
