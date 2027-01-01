#!/bin/sh
# Builds and runs the host checks that a secret typed to the compositor stays
# out of its log: the marks (secret-log.c) and the input paths that use them.
#
#   sh tests/wayland-secret-log-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/wayland-secret-log}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. -Iuserland/desktop/wayland -Iapps/keiland/include"

mkdir -p "$WORK"
cd "$ROOT"

# The marks alone, under the sanitizers.
$CC $FLAGS -fsanitize=address,undefined \
    tests/wayland-secret-log-host-test.c userland/desktop/wayland/secret-log.c \
    -o "$WORK/secret-log"
"$WORK/secret-log"

# The panel, the keyboard's keys and the lock screen's keypad.  The seat's
# delivery behind the panel is wrapped; what else is not reached is left
# unresolved.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    -Wl,--wrap=kwl_seat_button_shell -Wl,--wrap=kwl_seat_button \
    -Wl,--wrap=kwl_seat_button_deliver -Wl,--wrap=kwl_seat_motion_shell \
    -Wl,--wrap=kwl_seat_motion -Wl,--wrap=kwl_seat_motion_deliver \
    -Wl,--wrap=kwl_seat_pointer_update -Wl,--wrap=kwl_seat_frame \
    tests/wayland-input-secret-host-test.c \
    userland/desktop/wayland/seat.c userland/desktop/wayland/input-secret.c \
    userland/desktop/wayland/secret-log.c userland/desktop/wayland/lock-keypad.c \
    userland/desktop/wayland/edge.c userland/desktop/libkeiland/motion.c \
    userland/desktop/wayland/typed-character.c userland/desktop/wayland/lock-key.c \
    userland/desktop/wayland/lock-swipe.c userland/desktop/wayland/client-units.c \
    -o "$WORK/input-secret" -lm
"$WORK/input-secret"

# The on-screen keyboard in a password field, under a system dialog and in an
# ordinary field.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-osk-secret-host-test.c userland/desktop/wayland/keyboard-layout.c \
    userland/desktop/wayland/input-secret.c userland/desktop/wayland/secret-log.c \
    -o "$WORK/osk-secret" -lm
"$WORK/osk-secret"

# The timing report's windows and the slow pass's line.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-perf-secret-host-test.c \
    userland/desktop/wayland/threads.c userland/desktop/wayland/wire.c \
    userland/desktop/wayland/memory-short.c \
    userland/desktop/wayland/input-secret.c userland/desktop/wayland/secret-log.c \
    -o "$WORK/perf-secret" -pthread
"$WORK/perf-secret"

# The mouse, the pen and the cursor thread.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-pointer-secret-host-test.c \
    userland/desktop/wayland/input-secret.c userland/desktop/wayland/secret-log.c \
    userland/desktop/wayland/client-units.c \
    -o "$WORK/pointer-secret" -pthread -lm
"$WORK/pointer-secret"

# The drawing threads' last lines and the stalled wait's line.
$CC $FLAGS -no-pie -Wl,--unresolved-symbols=ignore-all \
    tests/wayland-exit-lines-secret-host-test.c -o "$WORK/exit-lines" -pthread
"$WORK/exit-lines"
