#!/bin/sh
# Builds and runs the host check of the states of the dialog that confirms
# who the person is and takes their new PIN
# (userland/desktop/wayland/confirm-form.c), under AddressSanitizer and
# UndefinedBehaviorSanitizer.  Last line: PASS or FAIL.
#
#   sh tests/wayland-confirm-form-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
WORK=${1:-$ROOT/build/tmp/wayland-confirm-form}
mkdir -p "$WORK"
cd "$ROOT" || exit 1

$CC -std=gnu99 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    tests/wayland-confirm-form-host-test.c userland/desktop/wayland/confirm-form.c \
    userland/desktop/wayland/pin-words.c -o "$WORK/test" ||
	{ echo "build: FAIL"; echo FAIL; exit 1; }

timeout 120 "$WORK/test" > "$WORK/test.log" 2>&1
status=$?
grep -E "checks|ERROR" "$WORK/test.log"
grep -E "^FAIL" "$WORK/test.log" | head -20

if [ "$status" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
