#!/bin/sh
# Builds and runs tests/terminal-suspended-host-test.c (the pacing of the
# Terminal's frames while its window is out of sight) with a stand-in window
# system, under ASan and UBSan.
#
#   sh tests/terminal-suspended-host-test.sh [OUTDIR]
#
# The last line is `terminal-suspended-host-test: PASS (N checks)` or FAIL;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/terminal-suspended-host-test}
mkdir -p "$OUT" || exit 2
cd "$ROOT" || exit 2
T=userland/desktop/terminal
timeout 300 "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Iapps/keiland/include -I"$T" tests/terminal-suspended-host-test.c "$T/frame-wayland.c" \
	-o "$OUT/terminal-suspended-host-test" || exit 2
timeout 120 "$OUT/terminal-suspended-host-test"
