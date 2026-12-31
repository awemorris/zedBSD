#!/bin/sh
# Builds and runs tests/keiland-backend-change-host-test.c: the compositor's
# zedBSD session backend (the lines of a change of the PIN) against a
# socket pair that stands for sessiond, under AddressSanitizer with
# UndefinedBehaviorSanitizer, from the top of the tree.  Last line: PASS or
# FAIL.
#   sh tests/keiland-backend-change-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/keiland-backend-change}
mkdir -p "$out"
backend=userland/desktop/wayland/backend/zedbsd
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wl,--wrap=write \
    -I. \
    tests/keiland-backend-change-host-test.c \
    "$backend/session-zedbsd.c" "$backend/power-outcome.c" \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$out/test" >"$out/run.log" 2>&1
status=$?
grep -E "^(FAIL|keiland-backend-change)|runtime error|ERROR:" "$out/run.log" | head -30
if [ "$status" -eq 0 ]; then echo "PASS"; else echo "FAIL (exit $status)"; fi
exit "$status"
