#!/bin/sh
# Builds and runs the host check of what the system indicator's popup is
# drawn with (userland/desktop/wayland/status-draw.c and icons.c), under the
# sanitizers.
#
#   sh tests/wayland-status-draw-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-status-draw-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-status-draw-host-test.c -lm -o "$out/status-draw"
timeout 60 "$out/status-draw"
