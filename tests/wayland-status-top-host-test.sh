#!/bin/sh
# Builds and runs the host check of the three top pages of the system
# indicator's popup (userland/desktop/wayland/status-top.c, with the display's
# parts of status-display.c) and of the two
# names they ask of the network and the sound (network.c, volume.c), under
# the sanitizers.
#
#   sh tests/wayland-status-top-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-status-top-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# One source, three programs: the pages, the network's name and the sound's.
build() {
	name=$1
	shift

	# The parts the check does not reach are dropped, or left without a body.
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
		"$@" tests/wayland-status-top-host-test.c -lm -o "$out/$name"
	timeout 60 "$out/$name"
}

build status-top
build status-top-network -DTEST_NETWORK
build status-top-volume -DTEST_VOLUME
