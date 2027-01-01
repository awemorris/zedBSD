#!/bin/sh
# Builds and runs the host check of the ground of a title bar's button
# under the pointer (userland/desktop/wayland/shell.c).
#
#   sh tests/wayland-titlebar-hover-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-titlebar-hover-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-titlebar-hover-host-test.c userland/desktop/wayland/client-units.c -lm -o "$out/titlebar-hover"
timeout 60 "$out/titlebar-hover"
