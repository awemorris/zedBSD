#!/bin/sh
# Builds and runs the host check of the look the command line chooses
# (userland/desktop/wayland/main.c, role.c).  Last line: wayland-look: PASS.
#
#   sh tests/wayland-look-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-look-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-look-host-test.c userland/desktop/wayland/role.c -pthread -o "$out/look"
timeout 60 "$out/look"
