#!/bin/sh
# Builds and runs tests/wayland-system-change-host-test.c, which includes the
# compositor's system extension (userland/desktop/wayland/system.c) with a
# fake dialog, backend and notices: a program's change of the PIN, from the
# top of the tree.  Last line: PASS or FAIL.
#   sh tests/wayland-system-change-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/wayland-system-change}
mkdir -p "$out"
# The parts of the compositor the checked paths do not reach are left unresolved.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    -I. -Iuserland/desktop/wayland -Iapps/keiland/include -Iinclude \
    tests/wayland-system-change-host-test.c \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 120 "$out/test" >"$out/run.log" 2>&1
status=$?
grep -E "^(FAIL|wayland-system-change)" "$out/run.log" | head -30
if [ "$status" -eq 0 ]; then echo "PASS"; else echo "FAIL (exit $status)"; fi
exit "$status"
