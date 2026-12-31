#!/bin/sh
# Builds and runs the host check of the recovery code on the login and lock
# screens (userland/desktop/wayland/greeter.c): the ways offered to an account
# without a password, its field, and the words after a refusal.  Last line:
# PASS or FAIL.
#
#   sh tests/wayland-greeter-recovery-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
WORK=${1:-$ROOT/build/tmp/wayland-greeter-recovery}
FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -g -I. -Iuserland/desktop/wayland -Iapps/keiland/include"
mkdir -p "$WORK"
cd "$ROOT" || exit 1

# The parts of the compositor these cases do not reach are left unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-greeter-recovery-host-test.c userland/desktop/wayland/text-wrap.c userland/desktop/wayland/pin-words.c \
    userland/desktop/wayland/lock-key.c userland/desktop/wayland/lock-keypad.c \
    -o "$WORK/test" -lm ||
	{ echo "build: FAIL"; echo FAIL; exit 1; }

timeout 120 "$WORK/test" > "$WORK/test.log" 2>&1
status=$?
grep -aE "checks|^FAIL " "$WORK/test.log" | head -40

if [ "$status" -ne 0 ]; then
	echo "status $status, see $WORK/test.log"
	echo FAIL
	exit 1
fi
echo PASS
