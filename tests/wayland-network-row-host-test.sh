#!/bin/sh
# Builds and runs the host check of the network's row in the status
# panel (userland/desktop/wayland/network.c).
#
#   sh tests/wayland-network-row-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-network-row-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-network-row-host-test.c -lm -o "$out/network-row"
timeout 60 "$out/network-row"
