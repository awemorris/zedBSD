#!/bin/sh
# Builds and runs tests/keiland-volume-stopped-host-test.c: the compositor's
# backend hears from /dev/system that a mounted volume stopped taking writes.
# A pipe stands for /dev/system.  From the top of the tree, under the
# sanitizers.  Last line: keiland-volume-stopped: PASS or FAIL.
#
#   sh tests/keiland-volume-stopped-host-test.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/keiland-volume-stopped}
mkdir -p "$work"
B=userland/desktop/wayland/backend
${CC:-cc} -std=gnu89 -Wall -Wextra -Werror -D_GNU_SOURCE -I. -Iinclude -fsanitize=address,undefined -g \
	$B/backend.c apps/keiland/linux/backend/session/session-none.c \
	$B/unsupported/seat-unsupported.c $B/unsupported/notify-unsupported.c \
	$B/zedbsd/events-zedbsd.c $B/zedbsd/input-zedbsd.c \
	tests/keiland-volume-stopped-host-test.c -o "$work/test" ||
	{ echo "keiland-volume-stopped: FAIL (build)"; exit 1; }
timeout 30 "$work/test" || { echo "keiland-volume-stopped: FAIL"; exit 1; }
echo "keiland-volume-stopped: PASS"
