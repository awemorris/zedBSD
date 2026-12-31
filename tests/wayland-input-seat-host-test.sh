#!/bin/sh
# Builds and runs, from the top of the tree, the host test of the input
# devices asked from the session manager: tests/wayland-input-seat-host-test.c
# with the zedBSD backend's real input-zedbsd.c.
#
#   sh tests/wayland-input-seat-host-test.sh [BUILD_DIR]
#
# SEAT_BACKEND_DIR names another copy of userland/desktop/wayland/backend/zedbsd.
# Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/wayland-input-seat}
backend=${SEAT_BACKEND_DIR:-userland/desktop/wayland/backend/zedbsd}

mkdir -p "$out" || exit 1
TMPDIR=$(cd "$out" && pwd) || exit 1
export TMPDIR

# Sections and their collection leave out what of the backend the test does not reach.
flags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -I."
${CC:-cc} $flags -Wl,--gc-sections -DSEAT_INPUT_C="\"$backend/input-zedbsd.c\"" tests/wayland-input-seat-host-test.c -o "$out/test" -lpthread ||
	{ echo "FAIL (build)"; exit 1; }
if ! timeout 60 "$out/test"; then
	echo "FAIL"
	exit 1
fi

echo "PASS"
