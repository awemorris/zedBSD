#!/bin/sh
# Builds and runs the host check of the Display page of the system indicator's
# popup (userland/desktop/wayland/status-display.c) and of the displays' side
# it asks (displays-shell.c), under the sanitizers.
#
#   sh tests/wayland-status-display-host-test.sh OUTDIR
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
root=$(cd "$(dirname -- "$0")/.." && pwd)
out=${1:?usage: wayland-status-display-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"

# One source, two programs: the page, and the displays' side.
build() {
	name=$1
	shift

	# The parts the check does not reach are dropped, or left without a body.
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-I. -Iuserland/desktop/wayland -Iapps/keiland/include \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-no-pie -ffunction-sections -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all \
		"$@" tests/wayland-status-display-host-test.c -lm -o "$out/$name"
	timeout 60 "$out/$name"
}

build status-display
build status-display-shell -DTEST_SHELL
