#!/bin/sh
# Builds and runs tests/system-key-flow-host-test.c, which includes the
# compositor's system extension (userland/desktop/wayland/system.c) with a
# fake daemon watch, store and file I/O thread, from the top of the tree.
# Last line: PASS or FAIL.
#   sh tests/system-key-flow-host-test.sh [BUILD_DIR]
# SYSTEM_INCLUDE names a directory that holds another copy of system.c as
# userland/desktop/wayland/system.c (the mutation check).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/system-key-flow}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wl,--wrap=calloc \
    ${SYSTEM_INCLUDE:+-I"$SYSTEM_INCLUDE"} \
    -I. -Iuserland/desktop/wayland -Iuserland/desktop/include -Iinclude \
    tests/system-key-flow-host-test.c tests/system-key-flow-host-stubs.c \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" >"$out/run.log" 2>&1
status=$?
grep -E "^(FAIL|system-key-flow)" "$out/run.log" | tail -20
if [ "$status" -eq 0 ]; then echo "PASS"; else echo "FAIL (exit $status)"; fi
exit "$status"
