#!/bin/sh
# Builds and runs the host check of the room of a window's name in its
# title bar (userland/desktop/wayland/titlebar-shell.c).
#
#   sh tests/wayland-titlebar-title-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-titlebar-title-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-titlebar-title-host-test.c -lm -o "$out/titlebar-title"
timeout 60 "$out/titlebar-title"
