#!/bin/sh
# Builds and runs the host check of the Wi-Fi page of the system
# indicator's popup (userland/desktop/wayland/network.c), with the popup's
# real frame around it (status-panel.c and its other parts), under the
# sanitizers.
#
#   sh tests/wayland-network-page-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-network-page-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# The parts the check does not reach are dropped, or left without a body.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
	tests/wayland-network-page-host-test.c \
	userland/desktop/wayland/status-panel.c \
	userland/desktop/wayland/status-frame.c \
	userland/desktop/wayland/status-input.c \
	userland/desktop/wayland/status-rules.c \
	userland/desktop/wayland/status-draw.c \
	userland/desktop/wayland/status-top.c \
	userland/desktop/wayland/plane.c \
	userland/desktop/wayland/text-wrap.c \
	userland/desktop/wayland/network-info.c \
	-lm -o "$out/network-page"
timeout 60 "$out/network-page" "$out/network-page.log"
