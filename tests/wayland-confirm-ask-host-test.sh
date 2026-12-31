#!/bin/sh
# Builds and runs the host check of the dialog that confirms who the person is
# and takes their new PIN (userland/desktop/wayland/confirm-ask.c): when it
# opens and closes, what it takes of the input, what it sends to the session
# manager and where its parts are.  Last line: PASS or FAIL.
#
#   sh tests/wayland-confirm-ask-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
WORK=${1:-$ROOT/build/tmp/wayland-confirm-ask}
FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -g -I. -Iuserland/desktop/wayland -Iapps/keiland/include"
mkdir -p "$WORK"
cd "$ROOT" || exit 1

# The parts of the compositor the checked paths do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-confirm-ask-host-test.c userland/desktop/wayland/confirm-form.c userland/desktop/wayland/pin-words.c \
    userland/desktop/wayland/lock-keypad.c userland/desktop/wayland/typed-character.c \
    userland/desktop/wayland/text-wrap.c -o "$WORK/test" ||
	{ echo "build: FAIL"; echo FAIL; exit 1; }

timeout 120 "$WORK/test" > "$WORK/test.log" 2>&1
status=$?
grep -E "checks|^FAIL " "$WORK/test.log" | head -40

if [ "$status" -ne 0 ]; then
	echo "status $status, see $WORK/test.log"
	echo FAIL
	exit 1
fi
echo PASS
