#!/bin/sh
# Builds and runs tests/terminal-corner-host-test.c, with the compositor's own
# corner radius (GLASS_RADIUS of userland/desktop/wayland/glass.h).
# Last line: terminal-corner: PASS or FAIL.
#
#   sh tests/terminal-corner-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-corner}
mkdir -p "$work"
radius=$(sed -n 's/^#define GLASS_RADIUS[[:space:]]*\([0-9.]*f\)$/\1/p' userland/desktop/wayland/glass.h)
[ -n "$radius" ] || { echo "terminal-corner: FAIL (no GLASS_RADIUS)"; exit 1; }

# The page's file is included whole for its layout; what the layout does not use is dropped by the linker.
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-format-truncation -ffunction-sections -fdata-sections \
	-DTEST_WINDOW_RADIUS="$radius" \
	-Iuserland/desktop/terminal -I. -Iapps/keiland/include \
	tests/terminal-corner-host-test.c -Wl,--gc-sections -lm -o "$work/test" ||
	{ echo "terminal-corner: FAIL (build)"; exit 1; }
timeout 60 "$work/test"
